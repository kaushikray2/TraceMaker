// SPDX-License-Identifier: GPL-3.0-or-later
// Issue 67 (Phase 4A): layer-aware spanning-tree pricing (RouterOptions::layer_aware_mst).
// plan() and redecompose() charge via_cost_mm * 1e6 on top of the geometric weight of a Prim
// edge whose endpoints' copper layer sets are disjoint, so a two-sided multi-pin net's tree
// clusters same-side pads and bridges sides once instead of interleaving F/B/F/B. The
// endpoints are contracted clusters, and a cluster's layer set is the union of its pads'
// Pad::copper masks: a cluster already spanning both sides (pads joined by pre-existing
// copper) is never charged for bridging, and a through-hole pad (copper on every layer)
// is never charged at all. Default off: the layer-blind tree, byte-identical.
//
// The pairing assertions read the result's per-connection pad pairs (RouteResult::conn_routes,
// the best state's stamped pairings): the pairing is the mechanism under test, not the routed
// copper. Fixtures are single-net SRJ boards, so every conn_route belongs to the net.
#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "app/batch.hpp"
#include "drc/drc.hpp"
#include "io/kicad/board_reader.hpp"
#include "io/kicad/project_reader.hpp"
#include "io/srj/srj.hpp"
#include "route/router.hpp"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace tmk;

namespace {

struct Loaded {
  model::Board board;
  model::DesignRules rules;
};

Loaded load(const std::string& srj, const std::string& tag) {
  const auto files = io::srj_to_kicad(io::read_srj(srj));
  const fs::path dir = fs::temp_directory_path() / ("tm_layer_mst_" + tag + "_" + std::to_string(::getpid()));
  fs::create_directories(dir);
  const fs::path pcb = dir / "b.kicad_pcb";
  std::ofstream(pcb) << files.pcb;
  std::ofstream(dir / "b.kicad_pro") << files.pro;
  if (!files.dru.empty()) std::ofstream(dir / "b.kicad_dru") << files.dru;
  Loaded l{io::read_board_file(pcb.string()).board, io::read_design_rules(pcb.string())};
  fs::remove_all(dir);
  return l;
}

route::RouterOptions options() {
  route::RouterOptions o;
  o.work_budget = 4000000;
  o.time_limit_s = 3600;  // the work budget decides, also in a slow sanitizer build
  o.gpu_device = -1;
  o.txn = 0;
  return o;
}

int errors(model::Board b, const model::DesignRules& r, const route::RouteResult& res) {
  for (const auto& t : res.tracks) b.tracks.push_back(t);
  for (const auto& v : res.vias) b.vias.push_back(v);
  int n = 0;
  for (const auto& v : drc::run_drc(b, r).violations)
    if (v.severity == "error" && v.type != "unconnected_items") ++n;
  return n;
}

// The fixture net's pads in board order along x, as ordinals 0..n-1: pair sets are asserted
// in ordinals, so the assertions do not depend on the converter's pad ordering.
std::vector<int> net_pads_by_x(const model::Board& b) {
  std::vector<int> pads;
  for (std::size_t i = 0; i < b.pads.size(); ++i)
    if (b.pads[i].net != 0) pads.push_back(static_cast<int>(i));
  std::sort(pads.begin(), pads.end(), [&](int a, int c) {
    const auto& A = b.pads[static_cast<std::size_t>(a)];
    const auto& C = b.pads[static_cast<std::size_t>(c)];
    if (A.pos.x != C.pos.x) return A.pos.x < C.pos.x;
    return A.pos.y < C.pos.y;
  });
  return pads;
}

struct Pairing {
  std::set<std::pair<int, int>> pairs;  // ordinal pairs, smaller first
  int cross = 0;                        // pairs whose pads share no copper layer
};

Pairing pairing_of(const model::Board& b, const route::RouteResult& res) {
  const std::vector<int> ord = net_pads_by_x(b);
  std::map<int, int> rank;
  for (std::size_t i = 0; i < ord.size(); ++i) rank[ord[i]] = static_cast<int>(i);
  Pairing out;
  for (const auto& cr : res.conn_routes) {
    if (cr.pad_a < 0 || cr.pad_b < 0) continue;
    const auto ia = rank.find(cr.pad_a), ib = rank.find(cr.pad_b);
    if (ia == rank.end() || ib == rank.end()) continue;
    out.pairs.insert({std::min(ia->second, ib->second), std::max(ia->second, ib->second)});
    if ((b.pads[static_cast<std::size_t>(cr.pad_a)].copper & b.pads[static_cast<std::size_t>(cr.pad_b)].copper) == 0) ++out.cross;
  }
  return out;
}

// Six pads along a line, alternating sides (F B F B F B at x = 0..5 mm). The declared SRJ
// pairing chains same-side pads with one bridge (one cross edge); plan() re-plans the net
// from its pads, so the declared pairing is not what gets routed - the layer-blind Prim
// interleaves (every nearest neighbour is across), the layer-aware Prim clusters.
std::string chain_problem() {
  json p;
  p["layerCount"] = 2;
  p["minTraceWidth"] = 0.12;
  p["bounds"] = {{"minX", -2.0}, {"maxX", 7.0}, {"minY", -3.0}, {"maxY", 3.0}};
  json obstacles = json::array(), connections = json::array();
  auto layer_of = [](int i) { return i % 2 == 0 ? "top" : "bottom"; };
  for (int i = 0; i < 6; ++i) {
    const std::string id = "p" + std::to_string(i);
    obstacles.push_back({{"type", "rect"}, {"layers", {layer_of(i)}}, {"center", {{"x", 1.0 * i}, {"y", 0.0}}}, {"width", 0.6}, {"height", 0.5},
                         {"connectedTo", {id}}, {"obstacleId", "pad_" + id}, {"componentId", "P" + std::to_string(i)}});
  }
  auto conn = [&](int a, int b) {
    connections.push_back({{"name", "c" + std::to_string(a) + "_" + std::to_string(b)},
                           {"__netConnectionName", "CHAIN"},
                           {"pointsToConnect",
                            {{{"x", 1.0 * a}, {"y", 0.0}, {"layer", layer_of(a)}, {"pointId", "p" + std::to_string(a)}},
                             {{"x", 1.0 * b}, {"y", 0.0}, {"layer", layer_of(b)}, {"pointId", "p" + std::to_string(b)}}}}});
  };
  conn(0, 2);
  conn(2, 4);
  conn(1, 3);
  conn(3, 5);
  conn(0, 1);
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  return p.dump();
}

// Three through-hole pads (copper on both layers) along a line: no pairing of them is ever
// layer-disjoint, so the option must not change the tree at all.
std::string th_problem() {
  json p;
  p["layerCount"] = 2;
  p["minTraceWidth"] = 0.12;
  p["bounds"] = {{"minX", -2.0}, {"maxX", 5.0}, {"minY", -3.0}, {"maxY", 3.0}};
  json obstacles = json::array(), connections = json::array();
  const double xs[3] = {0.0, 1.1, 2.2};
  for (int i = 0; i < 3; ++i) {
    const std::string id = "t" + std::to_string(i);
    obstacles.push_back({{"type", "rect"}, {"layers", {"top", "bottom"}}, {"center", {{"x", xs[i]}, {"y", 0.0}}}, {"width", 0.6}, {"height", 0.5},
                         {"connectedTo", {id}}, {"obstacleId", "pad_" + id}, {"componentId", "T" + std::to_string(i)}});
  }
  auto conn = [&](int a, int b) {
    connections.push_back({{"name", "c" + std::to_string(a) + "_" + std::to_string(b)},
                           {"__netConnectionName", "THN"},
                           {"pointsToConnect",
                            {{{"x", xs[a]}, {"y", 0.0}, {"layer", "top"}, {"pointId", "t" + std::to_string(a)}},
                             {{"x", xs[b]}, {"y", 0.0}, {"layer", "top"}, {"pointId", "t" + std::to_string(b)}}}}});
  };
  conn(0, 1);
  conn(1, 2);
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  return p.dump();
}

// F1 (top, at (0,0)), B2 (bottom, at (0.2, 1.2)), B1 (bottom, at (3,0)): B2's nearest pad
// is F1 across the board, its nearest same-side pad is B1. B2 sits off the F1-B1 line so
// stage 1's bridge copper (which runs along y=0) cannot touch it and join it early.
// Ordinals by x: F1=0, B2=1, B1=2.
std::string cluster_problem() {
  json p;
  p["layerCount"] = 2;
  p["minTraceWidth"] = 0.12;
  p["bounds"] = {{"minX", -2.0}, {"maxX", 5.0}, {"minY", -3.0}, {"maxY", 4.0}};
  json obstacles = json::array(), connections = json::array();
  auto pad = [&](const char* id, double x, double y, const char* layer, const char* comp) {
    obstacles.push_back({{"type", "rect"}, {"layers", {layer}}, {"center", {{"x", x}, {"y", y}}}, {"width", 0.6}, {"height", 0.5},
                         {"connectedTo", {id}}, {"obstacleId", std::string("pad_") + id}, {"componentId", comp}});
  };
  pad("f1", 0.0, 0.0, "top", "F1");
  pad("b2", 0.2, 1.2, "bottom", "B2");
  pad("b1", 3.0, 0.0, "bottom", "B1");
  auto conn = [&](const char* n, const char* a, double xa, double ya, const char* la, const char* b, double xb, double yb, const char* lb) {
    connections.push_back({{"name", n},
                           {"__netConnectionName", "CLU"},
                           {"pointsToConnect",
                            {{{"x", xa}, {"y", ya}, {"layer", la}, {"pointId", a}}, {{"x", xb}, {"y", yb}, {"layer", lb}, {"pointId", b}}}}});
  };
  conn("c1", "f1", 0.0, 0.0, "top", "b2", 0.2, 1.2, "bottom");
  conn("c2", "b2", 0.2, 1.2, "bottom", "b1", 3.0, 0.0, "bottom");
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  return p.dump();
}

// Just F1 and B1 of the cluster fixture, to route the bridge copper that stage 2 injects.
std::string bridge_problem() {
  json p;
  p["layerCount"] = 2;
  p["minTraceWidth"] = 0.12;
  p["bounds"] = {{"minX", -2.0}, {"maxX", 5.0}, {"minY", -3.0}, {"maxY", 3.0}};
  json obstacles = json::array(), connections = json::array();
  obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", 0.0}, {"y", 0.0}}}, {"width", 0.6}, {"height", 0.5},
                       {"connectedTo", {"f1"}}, {"obstacleId", "pad_f1"}, {"componentId", "F1"}});
  obstacles.push_back({{"type", "rect"}, {"layers", {"bottom"}}, {"center", {{"x", 3.0}, {"y", 0.0}}}, {"width", 0.6}, {"height", 0.5},
                       {"connectedTo", {"b1"}}, {"obstacleId", "pad_b1"}, {"componentId", "B1"}});
  connections.push_back({{"name", "BRG"},
                         {"pointsToConnect",
                          {{{"x", 0.0}, {"y", 0.0}, {"layer", "top"}, {"pointId", "f1"}}, {{"x", 3.0}, {"y", 0.0}, {"layer", "bottom"}, {"pointId", "b1"}}}}});
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  return p.dump();
}

}  // namespace

TEST_CASE("layer-aware MST: a two-sided chain clusters same-side pads and bridges once", "[layer_mst]") {
  const auto l = load(chain_problem(), "chain");
  route::RouterOptions off = options();
  const auto r_off = route::route_portfolio(l.board, l.rules, off, 1, {}, 1).best;
  REQUIRE(r_off.routed == 5);
  CHECK(errors(l.board, l.rules, r_off) == 0);
  const Pairing p_off = pairing_of(l.board, r_off);
  // Layer-blind: every nearest neighbour is on the other side, so Prim chains 0-1-2-3-4-5
  // and every connection pays a via. (This also pins that plan() re-plans the net: the
  // declared SRJ pairing has only one cross edge.)
  CHECK(p_off.pairs == std::set<std::pair<int, int>>{{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 5}});
  CHECK(p_off.cross == 5);
  CHECK(r_off.vias.size() == 5);

  route::RouterOptions on = options();
  on.layer_aware_mst = true;
  const auto r_on = route::route_portfolio(l.board, l.rules, on, 1, {}, 1).best;
  REQUIRE(r_on.routed == 5);
  CHECK(errors(l.board, l.rules, r_on) == 0);
  const Pairing p_on = pairing_of(l.board, r_on);
  // Layer-aware: the two same-side chains (0-2-4 on F, 1-3-5 on B) plus exactly one bridge.
  // Which adjacent pair bridges is a Prim tie (all five cost the same); the count is the claim.
  CHECK(p_on.pairs.count({0, 2}) == 1);
  CHECK(p_on.pairs.count({2, 4}) == 1);
  CHECK(p_on.pairs.count({1, 3}) == 1);
  CHECK(p_on.pairs.count({3, 5}) == 1);
  CHECK(p_on.pairs.size() == 5);
  CHECK(p_on.cross == 1);
  CHECK(r_on.vias.size() == 1);
}

TEST_CASE("layer-aware MST: through-hole pads are never charged", "[layer_mst]") {
  const auto l = load(th_problem(), "th");
  route::RouterOptions off = options();
  const auto r_off = route::route_portfolio(l.board, l.rules, off, 1, {}, 1).best;
  REQUIRE(r_off.routed == 2);
  route::RouterOptions on = options();
  on.layer_aware_mst = true;
  const auto r_on = route::route_portfolio(l.board, l.rules, on, 1, {}, 1).best;
  REQUIRE(r_on.routed == 2);
  const Pairing p_off = pairing_of(l.board, r_off);
  const Pairing p_on = pairing_of(l.board, r_on);
  CHECK(p_off.cross == 0);  // a through-hole pad shares every layer with everything
  CHECK(p_on.pairs == p_off.pairs);
  CHECK(p_on.cross == 0);
  CHECK(r_on.vias.size() == r_off.vias.size());
}

TEST_CASE("layer-aware MST: a cluster spanning both sides is not charged for bridging", "[layer_mst]") {
  route::RouterOptions on = options();
  on.layer_aware_mst = true;
  // Control, no pre-existing copper: B2 (ordinal 1) must attach to its same-side neighbour
  // B1 (ordinal 2) - the F1-B2 edge is nearer but layer-disjoint, so it is charged and only
  // survives as the tree's one bridge.
  const auto lc = load(cluster_problem(), "clu_ctl");
  const auto ctl = route::route_portfolio(lc.board, lc.rules, on, 1, {}, 1).best;
  REQUIRE(ctl.routed == 2);
  const Pairing p_ctl = pairing_of(lc.board, ctl);
  CHECK(p_ctl.pairs == std::set<std::pair<int, int>>{{0, 1}, {1, 2}});
  CHECK(p_ctl.cross == 1);

  // Bridged: stage 1 routes F1-B1 on its own board; stage 2 injects that copper into the
  // cluster board, so F1 and B1 are one contracted cluster whose layer set is {F, B}. The
  // cluster is never charged for bridging, so B2 attaches to the cluster's nearest pad -
  // F1, across the board - where per-pad pricing would have charged the F1-B2 edge and
  // attached B2 to B1 instead (the control's outcome).
  const auto l1 = load(bridge_problem(), "clu_brg");
  const auto first = route::route_portfolio(l1.board, l1.rules, options(), 1, {}, 1).best;
  REQUIRE(first.routed == 1);
  REQUIRE((!first.tracks.empty() || !first.vias.empty()));
  auto l2 = load(cluster_problem(), "clu_inj");
  model::NetId clu = -1;  // the fixture's one net, taken from a pad (the converter's
                          // merged-net name is its own choice, not the SRJ group name)
  for (const auto& p : l2.board.pads)
    if (p.net != 0) { clu = p.net; break; }
  REQUIRE(clu > 0);
  model::NetId brg = -1;
  for (const auto& t : first.tracks) brg = t.net;
  for (const auto& v : first.vias)
    if (brg < 0) brg = v.net;
  REQUIRE(brg > 0);
  for (auto t : first.tracks) {
    t.net = clu;
    l2.board.tracks.push_back(t);
  }
  for (auto v : first.vias) {
    v.net = clu;
    l2.board.vias.push_back(v);
  }
  const auto r = route::route_portfolio(l2.board, l2.rules, on, 1, {}, 1).best;
  REQUIRE(r.routed == 1);  // F1-B1 is already joined by the injected copper (implicit)
  const Pairing p = pairing_of(l2.board, r);
  CHECK(p.pairs == std::set<std::pair<int, int>>{{0, 1}});  // B2 - F1, the cluster's nearest pad
}

TEST_CASE("layer-aware MST: seeded runs with the option on are identical", "[layer_mst]") {
  const auto l = load(chain_problem(), "chain_det");
  route::RouterOptions on = options();
  on.layer_aware_mst = true;
  const auto a = route::route_portfolio(l.board, l.rules, on, 1, {}, 1).best;
  const auto b = route::route_portfolio(l.board, l.rules, on, 1, {}, 1).best;
  REQUIRE(a.routed == b.routed);
  auto track_key = [](const route::RouteResult& r) {
    std::vector<std::tuple<long long, long long, long long, long long, int, int>> v;
    for (const auto& t : r.tracks) v.emplace_back(t.a.x, t.a.y, t.b.x, t.b.y, t.layer, t.width);
    std::sort(v.begin(), v.end());
    return v;
  };
  auto via_key = [](const route::RouteResult& r) {
    std::vector<std::tuple<long long, long long, int, int>> v;
    for (const auto& t : r.vias) v.emplace_back(t.pos.x, t.pos.y, t.layer_top, t.layer_bottom);
    std::sort(v.begin(), v.end());
    return v;
  };
  CHECK(track_key(a) == track_key(b));
  CHECK(via_key(a) == via_key(b));
}

TEST_CASE("batch: layer_aware_mst in a manifest drives the tree pricing; a non-boolean fails only its board", "[layer_mst]") {
  const fs::path dir = fs::temp_directory_path() / ("tm_layer_mst_batch_" + std::to_string(::getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir);
  const auto files = io::srj_to_kicad(io::read_srj(chain_problem()));
  const fs::path pcb = dir / "chain.kicad_pcb";
  std::ofstream(pcb) << files.pcb;
  std::ofstream(dir / "chain.kicad_pro") << files.pro;
  auto job = [&](const std::string& name, const json& options) {
    return json{{"input", pcb.string()},
                {"output", (dir / (name + "_out.kicad_pcb")).string()},
                {"json", (dir / (name + ".json")).string()},
                {"options", options}};
  };
  const json base = {{"variants", 1}, {"seed", 1}};
  json on = base;
  on["layer_aware_mst"] = true;
  json bad = base;
  bad["layer_aware_mst"] = "yes";
  const fs::path mp = dir / "manifest.json";
  std::ofstream(mp) << json{{"threads", 4},
                            {"jobs", json::array({job("omit", base), job("on", on), job("bad", bad)})}}
                           .dump();
  const fs::path sum = dir / "batch_summary.json";
  const int rc = app::run_batch(mp.string(), 0, sum.string(), [](const std::string&) {});
  CHECK(rc == 1);  // only the non-boolean job failed; the other two still ran
  const json omit = json::parse(std::ifstream(dir / "omit.json"));
  const json with = json::parse(std::ifstream(dir / "on.json"));
  const json badj = json::parse(std::ifstream(dir / "bad.json"));
  CHECK(!omit.contains("error"));
  CHECK(omit.value("vias", 0) == 5);  // the layer-blind chain, as in the direct test
  CHECK(!with.contains("error"));     // the key is accepted (unknown option without the wiring)
  CHECK(with.value("vias", 0) == 1);   // and it lands: one bridge via instead of five
  CHECK(badj.value("error", std::string()).find("layer_aware_mst") != std::string::npos);
  fs::remove_all(dir);
}
