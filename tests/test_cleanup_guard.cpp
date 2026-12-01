// SPDX-License-Identifier: GPL-3.0-or-later
// Issue #86: the rules-aware keep guard for the clean-up via passes (optimize_vias, lns_vias,
// tidy_sweep). At the aligned judge price (--judge-via-mm -1) the passes run BEFORE the length/skew
// tuners, and the tuners can only lengthen: an unguarded trade can push a ruled net past a length
// ceiling or ladder a skew group past its limit, and no later stage can undo it (bench record
// phase4a-judge-ruled-arm-2026-11-29: skewrule excess 0.026 -> 50.88 mm). The guard adds one
// necessary keep condition on top of the cost test, measured live: window ceilings may not grow
// (floors never block - below-min is the tuners' normal starting point), and skew groups are
// judged on members clamped at their own window floor, against an anchor snapshotted when the
// clean-up phase starts. Unruled boards short-circuit: the passes are byte-identical.
//
// Fixtures: the judge-align wall chicane (tests/test_judge_align.cpp). Routing at 3 mm/via picks
// the layer dip (8 mm of track + 2 vias, measured 11.160 mm with via heights); the clean-up
// search at 30 mm/via finds the same-layer weave (measured 17.561 mm, 0 vias), which the 2 mm
// judge refuses (9 mm of track for 2 vias) and the aligned judge keeps (9 < 2 x 30). Calibration
// on the two-chicane variant: dips 11.161 mm, weaves 17.576 mm (seeded, measured). The dru
// conditions name the routed nets directly: a class-wide condition would also match the wall
// obstacles' own net (the SRJ converter makes them pads), and the DRC length/skew checks would
// report that copper-less net as a phantom fault - the guard itself only ever sees routed nets.
#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "drc/drc.hpp"
#include "drc/length.hpp"
#include "io/kicad/board_reader.hpp"
#include "io/kicad/project_reader.hpp"
#include "io/srj/srj.hpp"
#include "route/router.hpp"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace tmk;

namespace {

std::string wall_problem() {
  json p;
  p["layerCount"] = 2;
  p["minTraceWidth"] = 0.12;
  p["bounds"] = {{"minX", -6.0}, {"maxX", 6.0}, {"minY", -7.0}, {"maxY", 7.0}};
  json obstacles = json::array(), connections = json::array();
  obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", -4.0}, {"y", 0.0}}}, {"width", 0.6}, {"height", 0.5},
                       {"connectedTo", {"a"}}, {"obstacleId", "pad_a"}, {"componentId", "A"}});
  obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", 4.0}, {"y", 0.0}}}, {"width", 0.6}, {"height", 0.5},
                       {"connectedTo", {"b"}}, {"obstacleId", "pad_b"}, {"componentId", "B"}});
  obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", -1.1}, {"y", 1.5}}}, {"width", 0.8}, {"height", 9.0},
                       {"obstacleId", "wall1"}, {"componentId", "WALL"}});
  obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", 1.1}, {"y", -1.5}}}, {"width", 0.8}, {"height", 9.0},
                       {"obstacleId", "wall2"}, {"componentId", "WALL"}});
  connections.push_back({{"name", "c0"},
                         {"pointsToConnect",
                          {{{"x", -4.0}, {"y", 0.0}, {"layer", "top"}, {"pointId", "a"}}, {{"x", 4.0}, {"y", 0.0}, {"layer", "top"}, {"pointId", "b"}}}}});
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  return p.dump();
}

// Two independent chicanes (see the calibration note in the header): one connection per chicane,
// far enough apart that neither the weaves nor the walls interact.
std::string two_chicane_problem(const char* n0 = "c0", const char* n1 = "c1") {
  json p;
  p["layerCount"] = 2;
  p["minTraceWidth"] = 0.12;
  p["bounds"] = {{"minX", -6.0}, {"maxX", 6.0}, {"minY", -13.5}, {"maxY", 13.5}};
  json obstacles = json::array(), connections = json::array();
  auto pad = [&](const char* id, double x, double y, const char* comp) {
    obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", x}, {"y", y}}}, {"width", 0.6}, {"height", 0.5},
                         {"connectedTo", {id}}, {"obstacleId", std::string("pad_") + id}, {"componentId", comp}});
  };
  auto wall = [&](double x, double y, const char* id) {
    obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", x}, {"y", y}}}, {"width", 0.8}, {"height", 9.0},
                         {"obstacleId", id}, {"componentId", "WALL"}});
  };
  pad("a0", -4.0, -6.5, "A");
  pad("a1", 4.0, -6.5, "A");
  wall(-1.1, -5.0, "wa1");
  wall(1.1, -8.0, "wa2");
  pad("b0", -4.0, 6.5, "B");
  pad("b1", 4.0, 6.5, "B");
  wall(-1.1, 5.0, "wb1");
  wall(1.1, 8.0, "wb2");
  connections.push_back({{"name", n0},
                         {"pointsToConnect",
                          {{{"x", -4.0}, {"y", -6.5}, {"layer", "top"}, {"pointId", "a0"}}, {{"x", 4.0}, {"y", -6.5}, {"layer", "top"}, {"pointId", "a1"}}}}});
  connections.push_back({{"name", n1},
                         {"pointsToConnect",
                          {{{"x", -4.0}, {"y", 6.5}, {"layer", "top"}, {"pointId", "b0"}}, {{"x", 4.0}, {"y", 6.5}, {"layer", "top"}, {"pointId", "b1"}}}}});
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  return p.dump();
}

// Three independent chicanes (the two-chicane geometry, one more row): the within_diff_pairs
// discrimination fixture of issue 87 - a pair plus an unrelated net under one skew rule.
std::string three_chicane_problem(const char* n0, const char* n1, const char* n2) {
  json p;
  p["layerCount"] = 2;
  p["minTraceWidth"] = 0.12;
  p["bounds"] = {{"minX", -6.0}, {"maxX", 6.0}, {"minY", -19.5}, {"maxY", 19.5}};
  json obstacles = json::array(), connections = json::array();
  auto pad = [&](const std::string& id, double x, double y, const char* comp) {
    obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", x}, {"y", y}}}, {"width", 0.6}, {"height", 0.5},
                         {"connectedTo", {id}}, {"obstacleId", "pad_" + id}, {"componentId", comp}});
  };
  auto wall = [&](double x, double y, const std::string& id) {
    obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", x}, {"y", y}}}, {"width", 0.8}, {"height", 9.0},
                         {"obstacleId", id}, {"componentId", "WALL"}});
  };
  const char* names[3] = {n0, n1, n2};
  const char* comps[3] = {"A", "B", "C"};
  for (int i = 0; i < 3; ++i) {
    const double c = -13.0 + 13.0 * i;
    const std::string a = std::string("a") + std::to_string(i), b = std::string("b") + std::to_string(i);
    pad(a, -4.0, c, comps[i]);
    pad(b, 4.0, c, comps[i]);
    wall(-1.1, c + 1.5, "w" + std::to_string(2 * i));
    wall(1.1, c - 1.5, "w" + std::to_string(2 * i + 1));
    connections.push_back({{"name", names[i]},
                           {"pointsToConnect",
                            {{{"x", -4.0}, {"y", c}, {"layer", "top"}, {"pointId", a}}, {{"x", 4.0}, {"y", c}, {"layer", "top"}, {"pointId", b}}}}});
  }
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  return p.dump();
}

// The test_redecomp ball-grid breakout (tests/test_judge_align.cpp): a dense negotiation board
// where tidy_sweep genuinely finds a trade (see the tidy test below).
std::string breakout_problem() {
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
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  return p.dump();
}

// Join dru source lines (SRJ-converted boards carry no length/skew rules of their own, so the
// test writes the .kicad_dru next to the converted board).
std::string dru_of(std::initializer_list<const char*> lines) {
  std::string s = "(version 1)";
  s += static_cast<char>(10);
  for (const char* l : lines) {
    s += l;
    s += static_cast<char>(10);
  }
  return s;
}

struct Loaded {
  model::Board board;
  model::DesignRules rules;
};

Loaded load_ruled(const std::string& problem, const std::string& dru, const char* tag) {
  const auto files = io::srj_to_kicad(io::read_srj(problem));
  const fs::path dir = fs::temp_directory_path() / (std::string("tm_cleanup_guard_test_") + tag + "_" + std::to_string(::getpid()));
  fs::create_directories(dir);
  const fs::path pcb = dir / "b.kicad_pcb";
  std::ofstream(pcb) << files.pcb;
  std::ofstream(dir / "b.kicad_pro") << files.pro;
  if (!dru.empty()) std::ofstream(dir / "b.kicad_dru") << dru;
  Loaded l{io::read_board_file(pcb.string()).board, io::read_design_rules(pcb.string())};
  fs::remove_all(dir);
  return l;
}

route::RouterOptions options() {
  route::RouterOptions o;
  o.work_budget = 4000000;
  o.time_limit_s = 3600;
  o.gpu_device = -1;
  o.txn = 0;
  return o;
}

route::RouterOptions aligned() {
  route::RouterOptions o = options();
  o.judge_via_mm = -1.0;
  return o;
}

// DRC errors that are not length-window faults (the cgf2 case below explains the exception).
int non_length_errors(model::Board b, const model::DesignRules& r, const route::RouteResult& res) {
  for (const auto& t : res.tracks) b.tracks.push_back(t);
  for (const auto& v : res.vias) b.vias.push_back(v);
  int n = 0;
  for (const auto& v : drc::run_drc(b, r).violations)
    if (v.severity == "error" && v.type != "unconnected_items" && v.type != "length_out_of_range") ++n;
  return n;
}

int errors(model::Board b, const model::DesignRules& r, const route::RouteResult& res) {
  for (const auto& t : res.tracks) b.tracks.push_back(t);
  for (const auto& v : res.vias) b.vias.push_back(v);
  int n = 0;
  for (const auto& v : drc::run_drc(b, r).violations)
    if (v.severity == "error" && v.type != "unconnected_items") ++n;
  return n;
}

model::NetId net_id(const model::Board& b, const std::string& name) {
  for (std::size_t i = 0; i < b.nets.size(); ++i)
    if (b.nets[i].name == name) return static_cast<model::NetId>(i);
  return -1;
}

// A net's KiCad-measured length on the finished board (tracks + via heights), in mm.
double net_mm(const Loaded& l, const route::RouteResult& res, const std::string& name) {
  model::Board b = l.board;
  for (const auto& t : res.tracks) b.tracks.push_back(t);
  for (const auto& v : res.vias) b.vias.push_back(v);
  const model::NetId id = net_id(b, name);
  if (id < 0) return -1;
  drc::LengthItems li;
  for (std::size_t i = 0; i < b.pads.size(); ++i)
    if (b.pads[i].net == id && b.pads[i].copper) li.pads.push_back(static_cast<int>(i));
  for (std::size_t i = 0; i < b.tracks.size(); ++i)
    if (b.tracks[i].net == id) li.tracks.push_back(static_cast<int>(i));
  for (std::size_t i = 0; i < b.vias.size(); ++i)
    if (b.vias[i].net == id) li.vias.push_back(static_cast<int>(i));
  const auto vh = drc::via_heights(b, l.rules);
  return drc::net_length(b, l.rules, vh, li, l.rules.profile_of(l.rules.class_for(name))).total() / 1e6;
}

// The issue-90 fixture: a two-net bus whose members may join different component pairs, so no
// bundle forms. BP crosses a wall chicane (routes as a two-via dip: ~7.96 mm of track plus
// 2 x 1.6 mm of via height = 11.161 mm as KiCad measures it); BQ runs straight and unobstructed
// for the same ~11.16 mm of track, with no vias. KiCad-equal; track-only, 3.2 mm apart.
std::string bus_problem(const char* qcomp_a, const char* qcomp_b) {
  json p;
  p["layerCount"] = 2;
  p["minTraceWidth"] = 0.12;
  p["bounds"] = {{"minX", -8.0}, {"maxX", 8.0}, {"minY", -8.0}, {"maxY", 8.0}};
  json obstacles = json::array(), connections = json::array();
  auto pad = [&](const char* id, double x, double y, const char* comp) {
    obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", x}, {"y", y}}}, {"width", 0.6}, {"height", 0.5},
                         {"connectedTo", {id}}, {"obstacleId", std::string("pad_") + id}, {"componentId", comp}});
  };
  auto wall = [&](double x, double y, const char* id) {
    obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", x}, {"y", y}}}, {"width", 0.8}, {"height", 9.0},
                         {"obstacleId", id}, {"componentId", "WALL"}});
  };
  pad("p0", -4.0, 0.0, "U1");
  pad("p1", 4.0, 0.0, "U2");
  wall(-1.1, 1.5, "bw1");
  wall(1.1, -1.5, "bw2");
  pad("q0", -5.58, 7.0, qcomp_a);
  pad("q1", 5.58, 7.0, qcomp_b);
  connections.push_back({{"name", "BP"},
                         {"pointsToConnect",
                          {{{"x", -4.0}, {"y", 0.0}, {"layer", "top"}, {"pointId", "p0"}}, {{"x", 4.0}, {"y", 0.0}, {"layer", "top"}, {"pointId", "p1"}}}}});
  connections.push_back({{"name", "BQ"},
                         {"pointsToConnect",
                          {{{"x", -5.58}, {"y", 7.0}, {"layer", "top"}, {"pointId", "q0"}}, {{"x", 5.58}, {"y", 7.0}, {"layer", "top"}, {"pointId", "q1"}}}}});
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  return p.dump();
}

}  // namespace

TEST_CASE("cleanup guard: a trade past a length ceiling is refused, one inside it is kept", "[cleanup_guard]") {
  // The weave measures 17.561 mm against the dip's 11.160 mm: a 14 mm ceiling sits between them.
  const std::string ceil14 = dru_of({"(rule ceil", "\t(condition \"A.NetName == 'c0'\")", "\t(constraint length (max 14mm))", ")"});
  const std::string ceil20 = dru_of({"(rule ceil", "\t(condition \"A.NetName == 'c0'\")", "\t(constraint length (max 20mm))", ")"});
  {
    const auto l = load_ruled(wall_problem(), ceil14, "cgc1");
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.routed == 1);
    CHECK(r.vias.size() == 2);  // the weave would cross the ceiling: the dip survives clean-up
    CHECK(errors(l.board, l.rules, r) == 0);
  }
  {
    const auto l = load_ruled(wall_problem(), ceil20, "cgc2");
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.vias.size() == 0);  // the weave stays under a 20 mm ceiling: kept
    CHECK(errors(l.board, l.rules, r) == 0);
  }
  {
    const auto l = load_ruled(wall_problem(), "", "cgc3");
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.vias.size() == 0);  // unruled control: the aligned judge keeps the weave
  }
  {
    const auto l = load_ruled(wall_problem(), ceil14, "cgc4");
    route::RouterOptions legacy = options();
    legacy.judge_via_mm = 2.0;  // pinned: this block is the legacy judge, not the flipped default
    const auto r = route::route_portfolio(l.board, l.rules, legacy, 1, {}, 1).best;
    CHECK(r.vias.size() == 2);  // the legacy 2 mm judge refuses the weave on price alone
  }
}

TEST_CASE("cleanup guard: window floors never block a trade", "[cleanup_guard]") {
  // The dip (11.160 mm) sits below a 13 mm floor at clean-up time; the tuners meander up
  // afterwards. A floor must not refuse the trade - only a ceiling may.
  const std::string floor_only =
      dru_of({"(rule flr", "\t(condition \"A.NetName == 'c0'\")", "\t(constraint length (min 13mm))", ")"});
  const std::string floor_and_ceil =
      dru_of({"(rule flr", "\t(condition \"A.NetName == 'c0'\")", "\t(constraint length (min 13mm) (max 14mm))", ")"});
  {
    const auto l = load_ruled(wall_problem(), floor_only, "cgf1");
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.vias.size() == 0);  // below-min before the trade: the weave is kept
    CHECK(errors(l.board, l.rules, r) == 0);
  }
  {
    const auto l = load_ruled(wall_problem(), floor_and_ceil, "cgf2");
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.vias.size() == 2);  // still below the floor, but the weave crosses the 14 mm ceiling
    // The surviving dip is then meandered up by tune_lengths, whose smallest trombone adds
    // +6.000 mm (measured: 11.160 -> 17.160 mm) and overshoots this 1 mm window - a pre-existing
    // tuner granularity, not a guard effect. What is asserted here is the guard's keep decision
    // and that nothing but that length fault remains.
    CHECK(non_length_errors(l.board, l.rules, r) == 0);
  }
}

TEST_CASE("cleanup guard: skew members are clamped at their window floor", "[cleanup_guard]") {
  // The ddr8 shape from the ruled-arm record: every group member carries a length window AND the
  // group a skew limit, and pre-tuning every member sits below its floor. Judged raw, moving one
  // member from its dip (11.161 mm) to its weave (17.576 mm) opens a 6.4 mm spread and the trade
  // dies; judged clamped at the 17 mm floor the same move is a 0.576 mm spread inside a 1 mm
  // limit, and the record's win (fewer vias, members converging on the window) survives.
  const std::string cond = "\t(condition \"A.NetName == 'c0' || A.NetName == 'c1'\")";
  const std::string clamped = dru_of({"(rule win", cond.c_str(), "\t(constraint length (min 17mm) (max 40mm))", ")",
                                      "(rule skw", cond.c_str(), "\t(constraint skew (max 1mm))", ")"});
  const std::string blocked = dru_of({"(rule win", cond.c_str(), "\t(constraint length (min 12mm) (max 40mm))", ")",
                                      "(rule skw", cond.c_str(), "\t(constraint skew (max 0.5mm))", ")"});
  {
    const auto l = load_ruled(two_chicane_problem(), clamped, "cgs1");
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.routed == 2);
    CHECK(r.vias.size() == 0);  // both weaves kept under the clamp
    CHECK(errors(l.board, l.rules, r) == 0);
  }
  {
    // Floor 12 mm, limit 0.5 mm: clamped, the first weave alone spreads the group 17.576 - 12 =
    // 5.576 mm and the anchored budget is max(12, 12.5) = 12.5 mm - both weaves are refused.
    // This is also the ratchet shape: two individually length-legal trades whose joint effect
    // ladders the group past its limit, stopped because the anchor never re-baselines.
    const auto l = load_ruled(two_chicane_problem(), blocked, "cgs2");
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.routed == 2);
    CHECK(r.vias.size() == 4);
    CHECK(errors(l.board, l.rules, r) == 0);
  }
  {
    const auto l = load_ruled(two_chicane_problem(), "", "cgs3");
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.vias.size() == 0);  // unruled control
  }
}

TEST_CASE("cleanup guard: within_diff_pairs skew groups are guarded", "[cleanup_guard]") {
  const std::string cond = "\t(condition \"A.NetName == 'D_P' || A.NetName == 'D_N'\")";
  const std::string pair = dru_of({"(rule win", cond.c_str(), "\t(constraint length (min 12mm) (max 40mm))", ")", "(rule prs",
                                   cond.c_str(), "\t(constraint skew (max 0.5mm)", "\t\t(within_diff_pairs))", ")"});
  {
    const auto l = load_ruled(two_chicane_problem("D_P", "D_N"), pair, "cgp1");
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.routed == 2);
    CHECK(r.vias.size() == 4);  // the pair may not spread: both dips survive
    CHECK(errors(l.board, l.rules, r) == 0);
  }
  {
    const auto l = load_ruled(two_chicane_problem("D_P", "D_N"), "", "cgp2");
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.vias.size() == 0);  // unruled control on the same geometry
  }
}

TEST_CASE("cleanup guard: within_diff_pairs splits a rule group into pairs, not the whole group", "[cleanup_guard]") {
  // Issue 87: with the flag written as KiCad writes it - a bare (within_diff_pairs) list inside
  // the constraint - build_guard() must split the rule's nets into dp_partner pairs. (The
  // (opt "within_diff_pairs") form this fixture originally used parses as a constraint value,
  // leaves the items empty, and the pair-splitting branch never runs; with only the pair's two
  // nets under the rule the whole-group branch gives the same verdict, which is how the defect
  // hid.) A third net under the same rule separates the readings: split into pairs, X1 is in no
  // guarded group and its weave is kept; grouped whole, its weave would be refused with the
  // pair's. Disabling the pair-splitting branch in build_guard() makes this case fail (6 vias,
  // X1 at its dip length) - verified when the case was written.
  const std::string cond3 = "\t(condition \"A.NetName == 'D_P' || A.NetName == 'D_N' || A.NetName == 'X1'\")";
  const std::string cond2 = "\t(condition \"A.NetName == 'D_P' || A.NetName == 'D_N'\")";
  const std::string rules = dru_of({"(rule win", cond2.c_str(), "\t(constraint length (min 12mm) (max 40mm))", ")", "(rule prs",
                                    cond3.c_str(), "\t(constraint skew (max 0.5mm)", "\t\t(within_diff_pairs))", ")"});
  {
    const auto l = load_ruled(three_chicane_problem("D_P", "D_N", "X1"), rules, "cgp3");
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.routed == 3);
    CHECK(r.vias.size() == 4);  // the pair's two dips survive (2 vias each); X1 contributes none
    CHECK(net_mm(l, r, "X1") > 17.0);  // X1's weave (17.576) is kept: no group guards it
    CHECK(non_length_errors(l.board, l.rules, r) == 0);
  }
  {
    const auto l = load_ruled(three_chicane_problem("D_P", "D_N", "X1"), "", "cgp4");
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.vias.size() == 0);  // unruled control on the same geometry: every weave is kept
  }
}

TEST_CASE("cleanup guard: a pre-routed pair half still guards the routed half", "[cleanup_guard]") {
  // Issue 88: build_guard() formed its groups from routed_conns_by_net() alone, so a net whose
  // copper is entirely pre-existing on the input board never joined its group - a locked pair
  // half beside a routed one left the routed half unguarded (the one-member candidate set is
  // dropped by add_group()). Stage 1 routes the pair unruled at the legacy judge, so both dips
  // survive; stage 2 loads the same board with D_P's copper already on it - D_P's connection is
  // implicit there, exactly as a pre-routed board presents it - under the pair's rules, and
  // routes at the aligned judge. On the unfixed code D_N's weave is kept (0 vias).
  const std::string cond = "\t(condition \"A.NetName == 'D_P' || A.NetName == 'D_N'\")";
  const std::string rules = dru_of({"(rule win", cond.c_str(), "\t(constraint length (min 12mm) (max 40mm))", ")", "(rule prs",
                                    cond.c_str(), "\t(constraint skew (max 0.5mm)", "\t\t(within_diff_pairs))", ")"});
  const auto l1 = load_ruled(two_chicane_problem("D_P", "D_N"), "", "cgq1");
  route::RouterOptions legacy = options();
  legacy.judge_via_mm = 2.0;  // the dips survive stage 1: D_P's pre-routed copper is a dip
  const auto first = route::route_portfolio(l1.board, l1.rules, legacy, 1, {}, 1).best;
  REQUIRE(first.routed == 2);
  REQUIRE(first.vias.size() == 4);
  const model::NetId dp = net_id(l1.board, "D_P");
  REQUIRE(dp >= 0);
  auto l2 = load_ruled(two_chicane_problem("D_P", "D_N"), rules, "cgq2");
  for (const auto& t : first.tracks)
    if (t.net == dp) l2.board.tracks.push_back(t);
  for (const auto& v : first.vias)
    if (v.net == dp) l2.board.vias.push_back(v);
  const auto r = route::route_portfolio(l2.board, l2.rules, aligned(), 1, {}, 1).best;
  CHECK(r.routed == 1);      // routed counts the search-routed connections: D_N alone;
                             // D_P was already joined by its pre-existing copper (implicit)
  CHECK(r.vias.size() == 2);  // D_N's dip survives: its weave would spread the pair against the
                              // locked D_P (clamped at its 12 mm floor) by 5.576 mm, past 0.5
}

TEST_CASE("cleanup guard: option pair-skew groups are guarded", "[cleanup_guard]") {
  // No .kicad_dru at all: the group comes from RouterOptions (the --pair/--pair-skew source that
  // wants_tuning() also sees). The two chicanes are declared a pair with a 0.5 mm skew limit.
  const auto l = load_ruled(two_chicane_problem(), "", "cgo1");
  const model::NetId a = net_id(l.board, "c0");
  const model::NetId b = net_id(l.board, "c1");
  REQUIRE(a >= 0);
  REQUIRE(b >= 0);
  {
    route::RouterOptions o = aligned();
    o.pair_nets = {{a, b}};
    o.pair_net_skew = {500'000};
    const auto r = route::route_portfolio(l.board, l.rules, o, 1, {}, 1).best;
    CHECK(r.routed == 2);
    CHECK(r.vias.size() == 4);  // guarded by the options pair alone
    CHECK(errors(l.board, l.rules, r) == 0);
  }
  {
    route::RouterOptions o = aligned();
    o.pair_nets = {{a, b}};
    o.pair_net_skew = {10'000'000};
    const auto r = route::route_portfolio(l.board, l.rules, o, 1, {}, 1).best;
    CHECK(r.vias.size() == 0);  // a 10 mm limit admits the 6.4 mm spread: kept
  }
  {
    const auto r = route::route_portfolio(l.board, l.rules, aligned(), 1, {}, 1).best;
    CHECK(r.vias.size() == 0);  // no pair declared: unguarded control
  }
}

TEST_CASE("bus via heights: a bundle-less bus still measures via height", "[bus_vh]") {
  // Issue 90: order_buses() returned early when no bundle formed, before the file's only bus_vh
  // assignment - so for a bus whose nets join different component pairs, bus_length() measured
  // every via at zero height for the whole run, and tune_bus_skew tuned against track-only
  // lengths. BP and BQ are KiCad-equal (11.161 mm) but 3.2 mm apart track-only: with bus_vh
  // empty, tune_bus_skew meanders BP up by that phantom shortfall and the pair ends millimetres
  // apart as KiCad measures them; with bus_vh set, nothing is tuned. The legacy judge is pinned
  // so clean-up keeps BP's dip - this case is about the measurement, not the judge. On the
  // unfixed code the first block's spread check fails.
  auto run = [&](const char* ca, const char* cb, const char* tag) {
    const auto l = load_ruled(bus_problem(ca, cb), "", tag);
    route::RouterOptions o = options();
    o.judge_via_mm = 2.0;
    const model::NetId p = net_id(l.board, "BP"), q = net_id(l.board, "BQ");
    REQUIRE(p >= 0);
    REQUIRE(q >= 0);
    o.buses = {{"B", {p, q}, 1'000'000}};  // a 1 mm skew limit
    const auto r = route::route_portfolio(l.board, l.rules, o, 1, {}, 1).best;
    REQUIRE(r.routed == 2);
    return std::pair{l, r};
  };
  {
    const auto [l, r] = run("U3", "U4", "cbv1");  // different pairs: no bundle forms
    CHECK(r.vias.size() == 2);                    // BP's dip; none on BQ
    CHECK(std::abs(net_mm(l, r, "BP") - net_mm(l, r, "BQ")) <= 1.0);  // KiCad-equal, untuned
    CHECK(errors(l.board, l.rules, r) == 0);
  }
  {
    const auto [l, r] = run("U1", "U2", "cbv2");  // same pair: a bundle forms - the path that
    CHECK(r.vias.size() == 2);                    // always set bus_vh, unchanged by the fix
    CHECK(std::abs(net_mm(l, r, "BP") - net_mm(l, r, "BQ")) <= 1.0);
    CHECK(errors(l.board, l.rules, r) == 0);
  }
}

TEST_CASE("cleanup guard: tidy_sweep trades are guarded", "[cleanup_guard]") {
  // On the breakout board tidy_sweep finds exactly one trade (seeded, measured): it shortens c18
  // by 0.008 mm at equal vias. c18 is the shorter member of an options pair with c1, so the
  // shortening GROWS the pair spread by the same 0.008 mm. The test measures the tidy-off spread
  // itself and places the pair limit inside that delta: 0.004 mm above the spread tidy starts
  // from. With the limit there the trade must be refused; with a loose limit it must be kept.
  // (The chicane fixtures cannot exercise tidy: their re-route at the routing via price finds the
  // incumbent again, so tidy never has a candidate there. Calibration: c18 8.237 -> 8.229 mm,
  // c1 unchanged, exactly one tidied connection, vias unchanged at 35 with the pair declared.)
  const auto l = load_ruled(breakout_problem(), "", "cgt0");
  const model::NetId a = net_id(l.board, "c18");
  const model::NetId b = net_id(l.board, "c1");
  REQUIRE(a >= 0);
  REQUIRE(b >= 0);
  auto run = [&](bool tidy_on, Coord skew) {
    route::RouterOptions o = options();
    o.optimize = false;
    o.tidy = tidy_on ? 1 : 0;
    o.pair_nets = {{a, b}};
    o.pair_net_skew = {skew};
    return route::route_portfolio(l.board, l.rules, o, 1, {}, 1).best;
  };
  const auto off = run(false, 0);
  REQUIRE(off.routed == 24);
  const double c18_off = net_mm(l, off, "c18");
  const double spread = net_mm(l, off, "c1") - c18_off;
  REQUIRE(c18_off > 0);
  REQUIRE(spread > 0);
  {
    const auto r = run(true, static_cast<Coord>((spread + 0.004) * 1e6));
    CHECK(r.routed == 24);
    CHECK(r.tidied == 0);  // the spread may not grow past the limit: the tidy trade is refused
    CHECK(std::abs(net_mm(l, r, "c18") - c18_off) < 0.001);
    CHECK(errors(l.board, l.rules, r) == 0);
  }
  {
    const auto r = run(true, static_cast<Coord>((spread + 0.1) * 1e6));
    CHECK(r.tidied >= 1);  // a loose limit admits the trade
    CHECK(net_mm(l, r, "c18") < c18_off - 0.004);
    CHECK(errors(l.board, l.rules, r) == 0);
  }
}
