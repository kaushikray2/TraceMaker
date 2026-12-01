// SPDX-License-Identifier: GPL-3.0-or-later
// Issue 68 (Phase 4B): congestion-weighted re-decomposition of multi-pin nets during negotiation
// (RouterOptions::redecomp_every). On a generated breakout with one multi-pin bus net united across
// three connections: with the option on the result stays legal and does not depend on the thread
// count, and with the option off nothing changes. (That re-decomposition fires and re-pairs on real
// boards is bench evidence, not a unit assertion: bench/records/p4b-redecomp. A synthetic board that
// negotiates for many passes with a multi-pin net still open is not stable enough to assert on.)
#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>

#include "app/route_job.hpp"
#include "drc/drc.hpp"
#include "io/kicad/board_reader.hpp"
#include "io/kicad/project_reader.hpp"
#include "io/srj/srj.hpp"
#include "route/router.hpp"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace tmk;

namespace {

// The test_txn ball-grid breakout (many crossings, negotiation has to rip), plus one multi-pin net:
// three pads on the left (bottom) and three on the right (top), united as one net through three
// connections that share a __netConnectionName, in crossing order, so the net spans the whole board
// and its spanning tree is decided again while the breakout traffic congests the middle.
std::string problem() {
  json p;
  p["layerCount"] = 2;
  p["minTraceWidth"] = 0.12;
  p["bounds"] = {{"minX", -10.0}, {"maxX", 10.0}, {"minY", -7.0}, {"maxY", 7.0}};
  json obstacles = json::array(), connections = json::array();
  std::vector<std::pair<double, double>> ring;
  for (int i = 0; i < 8; ++i) ring.push_back({-4.2 + 1.2 * i, 5.2});
  for (int i = 0; i < 8; ++i) ring.push_back({-4.2 + 1.2 * i, -5.2});
  for (int i = 0; i < 4; ++i) ring.push_back({-5.2, -1.8 + 1.2 * i});
  for (int i = 0; i < 4; ++i) ring.push_back({5.2, -1.8 + 1.2 * i});
  int n = 0;
  for (int gy = -2; gy <= 2; ++gy)
    for (int gx = -2; gx <= 2; ++gx) {
      const double x = 0.8 * gx, y = 0.8 * gy;
      const bool ball_in_use = !(gx == 0 && gy == 0);
      const std::string id = "b" + std::to_string(n), tp = "t" + std::to_string(n);
      obstacles.push_back({{"type", "rect"}, {"layers", {"bottom"}}, {"center", {{"x", x}, {"y", y}}}, {"width", 0.36}, {"height", 0.36},
                           {"connectedTo", {id}}, {"obstacleId", "pad_" + id}, {"componentId", "bga"}});
      if (ball_in_use) {
        const auto [tx, ty] = ring[static_cast<std::size_t>((n * 5) % 24)];
        obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", tx}, {"y", ty}}}, {"width", 0.6}, {"height", 0.5},
                             {"connectedTo", {tp}}, {"obstacleId", "pad_" + tp}, {"componentId", "T" + std::to_string(n)}});
        connections.push_back({{"name", "c" + std::to_string(n)},
                               {"pointsToConnect",
                                {{{"x", x}, {"y", y}, {"layer", "bottom"}, {"pointId", id}}, {{"x", tx}, {"y", ty}, {"layer", "top"}, {"pointId", tp}}}},
                               {"rootConnectionName", "c" + std::to_string(n)}});
      }
      ++n;
    }
  const double lys[3] = {-2.0, 0.0, 2.0};
  for (int i = 0; i < 3; ++i) {
    const std::string lid = "bl" + std::to_string(i), rid = "br" + std::to_string(i);
    obstacles.push_back({{"type", "rect"}, {"layers", {"bottom"}}, {"center", {{"x", -8.0}, {"y", lys[i]}}}, {"width", 0.6}, {"height", 0.5},
                         {"connectedTo", {lid}}, {"obstacleId", "pad_" + lid}, {"componentId", "BL"}});
    obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", 8.0}, {"y", lys[2 - i]}}}, {"width", 0.6}, {"height", 0.5},
                         {"connectedTo", {rid}}, {"obstacleId", "pad_" + rid}, {"componentId", "BR"}});
    connections.push_back({{"name", "bus" + std::to_string(i)},
                           {"__netConnectionName", "BUS"},
                           {"pointsToConnect",
                            {{{"x", -8.0}, {"y", lys[i]}, {"layer", "bottom"}, {"pointId", lid}},
                             {{"x", 8.0}, {"y", lys[2 - i]}, {"layer", "top"}, {"pointId", rid}}}}});
  }
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  return p.dump();
}

struct Loaded {
  model::Board board;
  model::DesignRules rules;
};

Loaded load_problem() {
  const auto files = io::srj_to_kicad(io::read_srj(problem()));
  const fs::path dir = fs::temp_directory_path() / ("tm_redecomp_test_" + std::to_string(::getpid()));
  fs::create_directories(dir);
  const fs::path pcb = dir / "b.kicad_pcb";
  std::ofstream(pcb) << files.pcb;
  std::ofstream(dir / "b.kicad_pro") << files.pro;
  if (!files.dru.empty()) std::ofstream(dir / "b.kicad_dru") << files.dru;
  Loaded l{io::read_board_file(pcb.string()).board, io::read_design_rules(pcb.string())};
  fs::remove_all(dir);
  return l;
}

int errors(model::Board b, const model::DesignRules& r, const route::RouteResult& res) {
  for (const auto& t : res.tracks) b.tracks.push_back(t);
  for (const auto& v : res.vias) b.vias.push_back(v);
  int n = 0;
  for (const auto& v : drc::run_drc(b, r).violations)
    if (v.severity == "error" && v.type != "unconnected_items") ++n;
  return n;
}

route::RouterOptions options() {
  route::RouterOptions o;
  o.work_budget = 4000000;
  o.time_limit_s = 3600;  // the work budget decides, also in a slow sanitizer build
  o.gpu_device = -1;
  o.txn = 0;
  return o;
}

}  // namespace

TEST_CASE("re-decomposition: legal result, identical at any thread count", "[route][redecomp]") {
  const auto l = load_problem();
  route::RouterOptions on = options();
  on.redecomp_every = 1;
  const auto one = route::route_portfolio(l.board, l.rules, on, 1, {}, 1);
  const auto four = route::route_portfolio(l.board, l.rules, on, 1, {}, 4);
  CHECK(one.best.routed == four.best.routed);
  CHECK(one.best.tracks.size() == four.best.tracks.size());
  CHECK(one.best.vias.size() == four.best.vias.size());
  CHECK(one.best.expansions == four.best.expansions);
  CHECK(one.best.redecomp_changed == four.best.redecomp_changed);
  CHECK(errors(l.board, l.rules, one.best) == 0);
}

TEST_CASE("re-decomposition: off by default and changes nothing when off", "[route][redecomp]") {
  const auto l = load_problem();
  const auto off = route::route_portfolio(l.board, l.rules, options(), 1, {}, 2);
  route::RouterOptions on = options();
  on.redecomp_every = 1;
  const auto with = route::route_portfolio(l.board, l.rules, on, 1, {}, 2);
  CHECK(off.best.redecomp_rounds == 0);
  CHECK(off.best.redecomp_changed == 0);
  CHECK(errors(l.board, l.rules, off.best) == 0);
  CHECK(with.best.routed >= off.best.routed);  // re-pairing may only help the bus net, never lose routes
}

// ---- Lane 4B-fix regression coverage (issues 71-73) ----
// The board below answers the caveat at the top of this file: the breakout negotiates and builds
// history (the BUS net crosses the BGA field), the VCC net gives re-decomposition a multi-pin net
// whose pairings change, and the BLK connection is sealed inside a closed obstacle ring, so the run
// never completes and restarts keep firing with a full history map -- re-decomposition fires
// repeatedly, deterministically, instead of the first pass finishing before it can.
namespace {

std::string problem2(bool blk = true) {
  json p;
  p["layerCount"] = 2;
  p["minTraceWidth"] = 0.12;
  p["bounds"] = {{"minX", -10.0}, {"maxX", 10.0}, {"minY", -7.0}, {"maxY", 7.0}};
  json obstacles = json::array(), connections = json::array();
  std::vector<std::pair<double, double>> ring;
  for (int i = 0; i < 8; ++i) ring.push_back({-4.2 + 1.2 * i, 5.2});
  for (int i = 0; i < 8; ++i) ring.push_back({-4.2 + 1.2 * i, -5.2});
  for (int i = 0; i < 4; ++i) ring.push_back({-5.2, -1.8 + 1.2 * i});
  for (int i = 0; i < 4; ++i) ring.push_back({5.2, -1.8 + 1.2 * i});
  int n = 0;
  std::vector<std::pair<double, double>> vcc_balls;
  for (int gy = -2; gy <= 2; ++gy)
    for (int gx = -2; gx <= 2; ++gx) {
      const double x = 0.8 * gx, y = 0.8 * gy;
      const bool is_vcc = gy == 2 && gx >= -2 && gx <= 1;
      const std::string id = "b" + std::to_string(n), tp = "t" + std::to_string(n);
      obstacles.push_back({{"type", "rect"}, {"layers", {"bottom"}}, {"center", {{"x", x}, {"y", y}}}, {"width", 0.36}, {"height", 0.36},
                           {"connectedTo", {id}}, {"obstacleId", "pad_" + id}, {"componentId", "bga"}});
      if (is_vcc) vcc_balls.push_back({x, y});
      if (!is_vcc) {
        const auto [tx, ty] = ring[static_cast<std::size_t>((n * 5) % 24)];
        obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", tx}, {"y", ty}}}, {"width", 0.6}, {"height", 0.5},
                             {"connectedTo", {tp}}, {"obstacleId", "pad_" + tp}, {"componentId", "T" + std::to_string(n)}});
        connections.push_back({{"name", "c" + std::to_string(n)},
                               {"pointsToConnect",
                                {{{"x", x}, {"y", y}, {"layer", "bottom"}, {"pointId", id}}, {{"x", tx}, {"y", ty}, {"layer", "top"}, {"pointId", tp}}}},
                               {"rootConnectionName", "c" + std::to_string(n)}});
      }
      ++n;
    }
  json vcc_pts = json::array();
  for (std::size_t i = 0; i < vcc_balls.size(); ++i)
    vcc_pts.push_back({{"x", vcc_balls[i].first}, {"y", vcc_balls[i].second}, {"layer", "bottom"}, {"pointId", "b" + std::to_string(20 + i)}});
  obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", -8.0}, {"y", 6.0}}}, {"width", 0.8}, {"height", 0.8},
                       {"connectedTo", {"cap1"}}, {"obstacleId", "pad_cap1"}, {"componentId", "C1"}});
  obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", 8.0}, {"y", 6.0}}}, {"width", 0.8}, {"height", 0.8},
                       {"connectedTo", {"cap2"}}, {"obstacleId", "pad_cap2"}, {"componentId", "C2"}});
  vcc_pts.push_back({{"x", -8.0}, {"y", 6.0}, {"layer", "top"}, {"pointId", "cap1"}});
  vcc_pts.push_back({{"x", 8.0}, {"y", 6.0}, {"layer", "top"}, {"pointId", "cap2"}});
  connections.push_back({{"name", "VCC"}, {"__netConnectionName", "VCC"}, {"pointsToConnect", vcc_pts}});
  const double lys[3] = {-2.0, 0.0, 2.0};
  for (int i = 0; i < 3; ++i) {
    const std::string lid = "bl" + std::to_string(i), rid = "br" + std::to_string(i);
    obstacles.push_back({{"type", "rect"}, {"layers", {"bottom"}}, {"center", {{"x", -8.0}, {"y", lys[i]}}}, {"width", 0.6}, {"height", 0.5},
                         {"connectedTo", {lid}}, {"obstacleId", "pad_" + lid}, {"componentId", "BL"}});
    obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", 8.0}, {"y", lys[2 - i]}}}, {"width", 0.6}, {"height", 0.5},
                         {"connectedTo", {rid}}, {"obstacleId", "pad_" + rid}, {"componentId", "BR"}});
    connections.push_back({{"name", "bus" + std::to_string(i)},
                           {"__netConnectionName", "BUS"},
                           {"pointsToConnect",
                            {{{"x", -8.0}, {"y", lys[i]}, {"layer", "bottom"}, {"pointId", lid}},
                             {{"x", 8.0}, {"y", lys[2 - i]}, {"layer", "top"}, {"pointId", rid}}}}});
  }
  if (blk) obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", -8.0}, {"y", -5.5}}}, {"width", 1.0}, {"height", 1.0},
                       {"connectedTo", {"blk"}}, {"obstacleId", "pad_blk"}, {"componentId", "J3"}});
  if (blk) obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", 8.0}, {"y", -5.5}}}, {"width", 1.0}, {"height", 1.0},
                       {"connectedTo", {"blk2"}}, {"obstacleId", "pad_blk2"}, {"componentId", "J3"}});
  auto wall = [&](const std::string& id, double x, double y, double w, double h) {
    obstacles.push_back({{"type", "rect"}, {"layers", {"top", "bottom"}}, {"center", {{"x", x}, {"y", y}}}, {"width", w}, {"height", h},
                         {"obstacleId", id}, {"componentId", "WALL"}});
  };
  if (blk) wall("ring1", -9.2, -5.5, 0.5, 2.9);
  if (blk) wall("ring2", -6.8, -5.5, 0.5, 2.9);
  if (blk) wall("ring3", -8.0, -6.7, 2.9, 0.5);
  if (blk) wall("ring4", -8.0, -4.3, 2.9, 0.5);
  if (blk) connections.push_back({{"name", "BLK"},
                         {"pointsToConnect",
                          {{{"x", -8.0}, {"y", -5.5}, {"layer", "top"}, {"pointId", "blk"}}, {{"x", 8.0}, {"y", -5.5}, {"layer", "top"}, {"pointId", "blk2"}}}},
                         {"rootConnectionName", "BLK"}});
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  return p.dump();
}

Loaded load_problem2(bool blk = true) {
  const auto files = io::srj_to_kicad(io::read_srj(problem2(blk)));
  const fs::path dir = fs::temp_directory_path() / ("tm_redecomp2_test_" + std::to_string(::getpid()));
  fs::create_directories(dir);
  const fs::path pcb = dir / "b.kicad_pcb";
  std::ofstream(pcb) << files.pcb;
  std::ofstream(dir / "b.kicad_pro") << files.pro;
  if (!files.dru.empty()) std::ofstream(dir / "b.kicad_dru") << files.dru;
  Loaded l{io::read_board_file(pcb.string()).board, io::read_design_rules(pcb.string())};
  fs::remove_all(dir);
  return l;
}

// Issue 72 (audit 2): problem2 plus a third VCC capacitor, cap3 at (1.0, 3.9), sealed in a wall
// ring like BLK pad, so its connection is open in every snapshot. cap3 two nearest VCC balls
// are 2.31 mm (ball 23) and 2.51 mm (ball 22) away -- inside the history cap of the
// re-decomposition edge price, so which ball the open connection names is decided by congestion,
// not geometry alone. cap2 cheapest tree edge also runs through cap3, so the net has two open
// connections in every best state.
std::string problem5() {
  json p = json::parse(problem2());
  auto wall = [&](const std::string& id, double x, double y, double w, double h) {
    p["obstacles"].push_back({{"type", "rect"}, {"layers", {"top", "bottom"}}, {"center", {{"x", x}, {"y", y}}}, {"width", w}, {"height", h},
                              {"obstacleId", id}, {"componentId", "WALL"}});
  };
  p["obstacles"].push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", 1.0}, {"y", 3.9}}}, {"width", 0.8}, {"height", 0.8},
                            {"connectedTo", {"cap3"}}, {"obstacleId", "pad_cap3"}, {"componentId", "C3"}});
  wall("cring1", 0.25, 3.9, 0.35, 1.9);
  wall("cring2", 1.75, 3.9, 0.35, 1.9);
  wall("cring3", 1.0, 3.15, 1.85, 0.35);
  wall("cring4", 1.0, 4.65, 1.85, 0.35);
  for (auto& c : p["connections"])
    if (c.value("__netConnectionName", "") == "VCC") c["pointsToConnect"].push_back({{"x", 1.0}, {"y", 3.9}, {"layer", "top"}, {"pointId", "cap3"}});
  return p.dump();
}

Loaded load_problem5() {
  const auto files = io::srj_to_kicad(io::read_srj(problem5()));
  const fs::path dir = fs::temp_directory_path() / ("tm_redecomp5_test_" + std::to_string(::getpid()));
  fs::create_directories(dir);
  const fs::path pcb = dir / "b.kicad_pcb";
  std::ofstream(pcb) << files.pcb;
  std::ofstream(dir / "b.kicad_pro") << files.pro;
  if (!files.dru.empty()) std::ofstream(dir / "b.kicad_dru") << files.dru;
  Loaded l{io::read_board_file(pcb.string()).board, io::read_design_rules(pcb.string())};
  fs::remove_all(dir);
  return l;
}

// Issue 72's desync, counted: an emitted route whose stamped pairing is not an endpoint pair of its
// own copper (a search anchors at pad_a, so the copper always touches pad_a; a pairing re-written
// after the snapshot leaves the copper ending at some other pad than the stamped pad_b).
int misbound(const model::Board& b, const route::RouteResult& res) {
  int bad = 0;
  auto touches = [](const route::ConnRoute& cr, geom::Point p) {
    for (const auto& t : cr.tracks)
      if (t.a == p || t.b == p) return true;
    for (const auto& v : cr.vias)
      if (v.pos == p) return true;
    return false;
  };
  for (const auto& cr : res.conn_routes) {
    if (cr.pad_a < 0) continue;
    if (!touches(cr, b.pads[static_cast<std::size_t>(cr.pad_a)].pos)) ++bad;
    else if (cr.pad_b >= 0 && !touches(cr, b.pads[static_cast<std::size_t>(cr.pad_b)].pos)) ++bad;
  }
  return bad;
}

// errors(), except that violations between the BLK ring's own WALL pads do not count: the ring is
// built from overlapping wall rectangles (the SRJ converter also grows obstacles by its margin), so
// wall-to-wall clearances are a fixture artefact, not routing defects. Nothing routes inside the ring.
int errors_no_walls(model::Board b, const model::DesignRules& r, const route::RouteResult& res) {
  for (const auto& t : res.tracks) b.tracks.push_back(t);
  for (const auto& v : res.vias) b.vias.push_back(v);
  int n = 0;
  for (const auto& v : drc::run_drc(b, r).violations) {
    if (v.severity != "error" || v.type == "unconnected_items") continue;
    bool walls = !v.items.empty();
    for (const auto& it : v.items) walls = walls && it.description.find("of WALL") != std::string::npos;
    if (!walls) ++n;
  }
  return n;
}

route::RouterOptions problem2_options() {
  route::RouterOptions o = options();
  o.work_budget = 8000000;
  o.redecomp_every = 1;
  return o;
}

}  // namespace

TEST_CASE("redecompose: emitted pairings stay bound to the snapshot copper", "[redecomp_fix][redecomp]") {
  const auto l = load_problem2();
  const auto o = problem2_options();
  const auto r = route::Router(l.board, l.rules, o).run();
  REQUIRE(r.redecomp_changed > 0);  // re-pairings landed after best-state snapshots were taken
  CHECK(r.routed == 31);            // everything but the sealed BLK connection
  CHECK(misbound(l.board, r) == 0);
  CHECK(errors_no_walls(l.board, l.rules, r) == 0);
  // The polish path lifts the best state and re-routes a slice of it: the same invariant must hold.
  auto op = o;
  op.polish_fraction = 0.25;
  op.endgame_frac = 0.25;
  const auto rp = route::Router(l.board, l.rules, op).run();
  REQUIRE(rp.redecomp_changed > 0);
  CHECK(misbound(l.board, rp) == 0);
  CHECK(errors_no_walls(l.board, l.rules, rp) == 0);
}

TEST_CASE("redecompose: pad_open recount keeps the escape plan on the live pairings", "[redecomp_fix][escape]") {
  const auto l = load_problem2();
  auto o = problem2_options();
  o.escape_plan = true;
  o.escape_length_mm = 12;  // corridors long enough to cross the breakout field, so release timing is load-bearing
  o.escape_persist = true;
  o.fanout_hold = true;
  const auto r = route::Router(l.board, l.rules, o).run();
  REQUIRE(r.redecomp_changed > 0);  // re-pairings changed open degrees mid-run (the VCC capacitor shuffle)
  REQUIRE(r.escape_corridors > 0);  // corridors were reserved against pad_open
  CHECK(r.fanout_holds > 0);        // holds were placed against pad_open
  CHECK(r.escape_reclaimed > 0);    // persist reclaims consulted pad_open after rip-ups
  CHECK(r.routed == 31);
  CHECK(errors_no_walls(l.board, l.rules, r) == 0);
  // The recount is a pure function of the live pairings: the run stays deterministic.
  const auto r2 = route::Router(l.board, l.rules, o).run();
  CHECK(r2.routed == r.routed);
  CHECK(r2.tracks.size() == r.tracks.size());
  CHECK(r2.vias.size() == r.vias.size());
  CHECK(r2.expansions == r.expansions);
}

namespace {

// Routes of one net whose two stamped pads both sit on the "bga" footprint (pin-to-pin chaining).
int pinpin_routes(const model::Board& b, const std::vector<route::ConnRoute>& routes, const std::string& net_name) {
  int fp = -1, net = -1;
  for (std::size_t i = 0; i < b.footprints.size(); ++i)
    if (b.footprints[i].reference == "bga") fp = static_cast<int>(i);
  for (std::size_t i = 0; i < b.nets.size(); ++i)
    if (b.nets[i].name == net_name) net = static_cast<int>(i);
  int n = 0;
  for (const auto& cr : routes) {
    if (cr.pad_a < 0 || cr.pad_b < 0) continue;
    const auto& A = b.pads[static_cast<std::size_t>(cr.pad_a)];
    const auto& B = b.pads[static_cast<std::size_t>(cr.pad_b)];
    if (A.net == net && A.footprint == fp && B.footprint == fp) ++n;
  }
  return n;
}

}  // namespace

TEST_CASE("redecompose: radial supply pairings survive re-decomposition", "[redecomp_fix][radial]") {
  const auto l = load_problem2();
  auto o = problem2_options();
  o.escape_plan = true;
  o.radial_supply = true;
  o.keep_final = true;  // final_routes expose the live end state, not just the best snapshot
  const auto r = route::Router(l.board, l.rules, o).run();
  REQUIRE(r.package_pin_edges == 0);  // the plan itself fanned every VCC ball out to a capacitor
  REQUIRE(r.redecomp_rounds > 0);     // and re-decomposition ran while VCC was open
  CHECK(r.routed == 31);
  CHECK(pinpin_routes(l.board, r.conn_routes, "VCC") == 0);
  CHECK(pinpin_routes(l.board, r.final_routes, "VCC") == 0);  // no re-chained pin-to-pin route in the end state
  CHECK(errors_no_walls(l.board, l.rules, r) == 0);
}

TEST_CASE("route job: redecomp counters are winner-scoped, job totals count every stage", "[redecomp_fix][job]") {
  // run_route_job reads a board from disk: the issue-72 fixture, kept on disk this time.
  const auto files = io::srj_to_kicad(io::read_srj(problem2()));
  const fs::path dir = fs::temp_directory_path() / ("tm_redecomp_job_test_" + std::to_string(::getpid()));
  fs::create_directories(dir);
  const fs::path pcb = dir / "b.kicad_pcb", outp = dir / "out.kicad_pcb";
  std::ofstream(pcb) << files.pcb;
  std::ofstream(dir / "b.kicad_pro") << files.pro;
  if (!files.dru.empty()) std::ofstream(dir / "b.kicad_dru") << files.dru;
  auto run_job = [&](bool rescue, const std::string& mode) {
    app::RouteJob job;
    job.in = pcb.string();
    job.out = outp.string();
    job.opt = problem2_options();
    job.variants = 1;
    job.threads = 1;
    job.rescue = rescue;
    job.rescue_mode = mode;
    return app::run_route_job(job);
  };
  const auto plain = run_job(false, "both");
  const int r1 = plain.summary.value("redecomp_rounds", 0);
  const int c1 = plain.summary.value("redecomp_changed", 0);
  REQUIRE(r1 > 0);  // the first (and here only) stage re-decomposed
  CHECK(plain.result.redecomp_rounds == r1);                 // the summary reports the winning run's own counters
  CHECK(plain.summary.value("job_redecomp_rounds", 0) == r1);  // one stage: the job total is that stage's
  CHECK(plain.summary.value("job_redecomp_changed", 0) == c1);
  // The sealed BLK connection never routes, but a rescue pass still wins the job below: it re-routes
  // the negotiated board under relax and is judged better at the same routed count. The winning pass
  // itself ran no re-decomposition -- its searches start from a board the plain run already
  // negotiated -- so a winner-scoped summary reports no redecomp_rounds for it, while the job total
  // still counts the first stage's rounds. (The pre-fix fold reported this winner as r1 rounds: it
  // banked the discarded first stage into the totals at the adoption and folded them back into the
  // winner -- and symmetrically dropped a discarded stage's counters entirely when no stage won.)
  const auto warm = run_job(true, "warm");
  const auto both = run_job(true, "both");
  CHECK(both.result.routed == 31);
  REQUIRE(both.summary.contains("rescue"));
  CHECK(both.summary["rescue"].value("adopted", false));
  CHECK(both.result.redecomp_rounds == 0);
  CHECK(both.summary.value("redecomp_rounds", 0) == both.result.redecomp_rounds);  // the winner's own, not a fold
  CHECK(warm.summary.value("redecomp_rounds", 0) == warm.result.redecomp_rounds);
  CHECK(both.summary.value("job_redecomp_rounds", 0) == r1);  // the job's rounds all happened in its first stage
  CHECK(warm.summary.value("job_redecomp_rounds", 0) == r1);
  CHECK(both.summary.value("job_redecomp_changed", 0) == c1);
  fs::remove_all(dir);
}

#include <map>
#include <set>

TEST_CASE("redecompose: the end-game restore returns the snapshot connection set whole", "[redecomp_fix][redecomp]") {
  // Issue 72 (audit 2): restore_best() restored a connection snapshot pairing only when it also
  // restored copper for it, so a connection that was OPEN in the best snapshot kept whatever
  // pairing redecompose had last given it. If that pairing names a pair the restored copper
  // already joins, the end-game joined() check counts the connection routed and the pad its
  // snapshot pairing named appears in no connection at all. This drives restore_best itself --
  // through the end-game gate (endgame_frac > 0), NOT polish (polish_fraction stays 0: polish
  // restores pairings unconditionally and masks the defect) -- on problem5, whose best snapshot
  // holds two open multi-pin connections (the sealed cap3 tree), with re-pairings live at
  // restore time (redecomp_changed == 3 on this fixture; the audit-2 lane verified by
  // instrumentation that the restore fires here with the live state away from the best and
  // pairings differing). The assertion is the invariant the fix restores: the emitted
  // connection set is exactly the snapshot -- the same pairs a no-endgame run emits from the
  // same snapshot -- every pad of the net still named, no pair named twice.
  const auto l = load_problem5();
  int vcc = -1;
  for (std::size_t i = 0; i < l.board.nets.size(); ++i)
    if (l.board.nets[i].name == "VCC") vcc = static_cast<int>(i);
  REQUIRE(vcc >= 0);
  auto pairset = [&](const route::RouteResult& r) {
    std::map<std::pair<int, int>, int> pairs;
    auto add = [&](int a, int b) {
      if (a > b) std::swap(a, b);
      pairs[{a, b}]++;
    };
    for (const auto& cr : r.conn_routes)
      if (cr.pad_a >= 0 && l.board.pads[static_cast<std::size_t>(cr.pad_a)].net == vcc) add(cr.pad_a, cr.pad_b);
    for (const auto& u : r.unrouted)
      if (u.pad_a >= 0 && l.board.pads[static_cast<std::size_t>(u.pad_a)].net == vcc) add(u.pad_a, u.pad_b);
    return pairs;
  };
  auto oc = problem2_options();
  oc.endgame_frac = 0;
  const auto rc = route::Router(l.board, l.rules, oc).run();
  auto o = problem2_options();
  o.endgame_frac = 0.25;
  const auto r = route::Router(l.board, l.rules, o).run();
  REQUIRE(r.routed == rc.routed);
  REQUIRE(r.redecomp_changed > 0);  // re-pairings happened, so the restore had pairings to return
  CHECK(pairset(r) == pairset(rc));
  std::set<int> named;
  for (const auto& [pr, n] : pairset(r)) {
    CHECK(n == 1);  // no pair duplicated
    named.insert(pr.first);
    named.insert(pr.second);
  }
  for (std::size_t i = 0; i < l.board.pads.size(); ++i)
    if (l.board.pads[i].net == vcc) CHECK(named.count(static_cast<int>(i)) == 1);  // no pad vanished
}

#include <array>

namespace {

// A sink that keeps the stream in memory (the viewer-events tests replay a recorded file; this
// replays the same bookkeeping over the captured messages).
struct CaptureSink : events::Sink {
  std::vector<std::string> msgs;
  void publish(std::string j) override { msgs.push_back(std::move(j)); }
  bool wants_transient() const override { return false; }
};

struct ReplayScene {
  std::map<long long, std::array<long long, 5>> tracks;  // id -> {ax, ay, bx, by, layer}
  std::map<long long, std::array<long long, 2>> vias;    // id -> {x, y}
};

ReplayScene replay_stream(const std::vector<std::string>& msgs) {
  ReplayScene s;
  for (const auto& m : msgs) {
    const auto j = json::parse(m, nullptr, false);
    if (!j.is_object() || !j.contains("type")) continue;
    const std::string t = j["type"].get<std::string>();
    if (t == "track_add") {
      const auto& tr = j["track"];
      s.tracks[tr["id"].get<long long>()] = {tr["a"][0].get<long long>(), tr["a"][1].get<long long>(), tr["b"][0].get<long long>(), tr["b"][1].get<long long>(), tr["layer"].get<long long>()};
    } else if (t == "via_add") {
      const auto& v = j["via"];
      s.vias[v["id"].get<long long>()] = {v["p"][0].get<long long>(), v["p"][1].get<long long>()};
    } else if (t == "track_remove") {
      s.tracks.erase(j["id"].get<long long>());
    } else if (t == "via_remove") {
      s.vias.erase(j["id"].get<long long>());
    }
  }
  return s;
}

}  // namespace

TEST_CASE("viewer events: a streamed run that ends unrestored still lands scene == result", "[redecomp_fix][viewer_events]") {
  // Issue 82 (audit 2): in the default configuration (no end-game, no polish, no tuning rules)
  // restore_best never runs, so a streamed run that ends away from its best state returned the
  // best copper and ids while the viewer scene held the final restart copper -- every one of
  // the 191 result tracks was absent or mismatched in the scene on this fixture before the fix
  // (186 scene tracks against 191 result tracks, 36 scene vias against 31). The run now puts
  // the best state back on the board before emitting, so the stream re-syncs the scene to the
  // result. The assertions replay the stream through the viewer bookkeeping, as the
  // viewer-events tests do, and require the scene to be exactly the result.
  const auto l = load_problem2();
  auto o = problem2_options();  // default tail: endgame_frac 0, polish_fraction 0, no rules
  CaptureSink sink;
  o.sink = &sink;
  const auto r = route::Router(l.board, l.rules, o).run();
  REQUIRE(r.routed == 31);  // the best state, returned as before
  REQUIRE(r.routed < r.connections);  // the run ends incomplete (BLK never routes)
  REQUIRE(r.track_ids.size() == r.tracks.size());
  REQUIRE(r.via_ids.size() == r.vias.size());
  const auto scene = replay_stream(sink.msgs);
  CHECK(scene.tracks.size() == r.tracks.size());
  CHECK(scene.vias.size() == r.vias.size());
  for (std::size_t i = 0; i < r.tracks.size(); ++i) {
    const auto it = scene.tracks.find(r.track_ids[i]);
    REQUIRE(it != scene.tracks.end());
    const auto& t = r.tracks[i];
    CHECK(it->second == std::array<long long, 5>{t.a.x, t.a.y, t.b.x, t.b.y, t.layer});
  }
  for (std::size_t i = 0; i < r.vias.size(); ++i) {
    const auto it = scene.vias.find(r.via_ids[i]);
    REQUIRE(it != scene.vias.end());
    const auto& v = r.vias[i];
    CHECK(it->second == std::array<long long, 2>{v.pos.x, v.pos.y});
  }
}
