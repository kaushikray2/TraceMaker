// SPDX-License-Identifier: GPL-3.0-or-later
// Issue 67 (Phase 4A slice 3): clean-up judge alignment (RouterOptions::judge_via_mm).
// The post-routing clean-up (optimize_vias, lns_vias, tidy sweep) searches re-routes at a dear
// via price (30 mm in optimize_vias/lns_vias at the defaults) but historically judged whether to
// keep one at a hardcoded length + 2 mm per via, refusing most of the via removals its own
// searches found. judge_via_mm carries that judge price: 2.0 was the price it was (slice 3's
// default), -1 aligns the judge with the price the producing search paid; -1 is the
// default since the issue 67 flip (owner ruling 2026-11-29). The keep rule itself is a
// transaction - a candidate is kept only if every lifted connection was re-routed and the judged
// cost fell, else the exact old copper comes back - so no judge price may cost a connection.
#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "drc/drc.hpp"
#include "io/kicad/board_reader.hpp"
#include "io/kicad/project_reader.hpp"
#include "io/srj/srj.hpp"
#include "route/router.hpp"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace tmk;

namespace {

// The test_redecomp ball-grid breakout (many crossings, negotiation has to rip): a proven,
// stable routing problem for the inertness, safety and thread-invariance checks.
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

// The slice-2 wall chicane: one connection between two top-layer pads, split by two offset
// top-layer keep-out walls. The straight line is 8 mm; dipping under the walls costs the track
// plus two vias, weaving around the wall ends on layer costs about 17 mm of track and no vias.
// At the routing via price (3 mm) the dip wins (8 + 2*3 = 14 < 17), so the routed board carries
// the dip; the clean-up search (30 mm per via) finds the weave, a -2-via / +9 mm trade that the
// 2 mm judge refuses (9 > 2*2) and the aligned 30 mm judge accepts (9 < 2*30).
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

struct Loaded {
  model::Board board;
  model::DesignRules rules;
};

Loaded load_problem(const std::string& problem, const char* tag) {
  const auto files = io::srj_to_kicad(io::read_srj(problem));
  const fs::path dir = fs::temp_directory_path() / (std::string("tm_judge_align_test_") + tag + "_" + std::to_string(::getpid()));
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
  return o;  // optimize stays on (its default): the clean-up under test runs
}

}  // namespace

TEST_CASE("clean-up judge: the price defaults to -1 (aligned) and is inert at -1", "[route][judge_align]") {
  CHECK(route::RouterOptions{}.judge_via_mm == -1.0);
  const auto l = load_problem(breakout_problem(), "inert");
  const auto base = route::route_portfolio(l.board, l.rules, options(), 1, {}, 2);
  route::RouterOptions explicit_aligned = options();
  explicit_aligned.judge_via_mm = -1.0;
  const auto same = route::route_portfolio(l.board, l.rules, explicit_aligned, 1, {}, 2);
  CHECK(base.best.routed == same.best.routed);
  CHECK(base.best.tracks.size() == same.best.tracks.size());
  CHECK(base.best.vias.size() == same.best.vias.size());
  CHECK(base.best.expansions == same.best.expansions);
  CHECK(errors(l.board, l.rules, base.best) == 0);
}

TEST_CASE("clean-up judge: the aligned judge accepts the via trade the 2 mm judge refuses", "[route][judge_align]") {
  const auto l = load_problem(wall_problem(), "wall");
  route::RouterOptions legacy = options();
  legacy.judge_via_mm = 2.0;  // pinned: the refusal side of this case is the legacy (pre-flip) judge
  const auto refused = route::route_portfolio(l.board, l.rules, legacy, 1, {}, 1);
  CHECK(refused.best.routed == 1);
  CHECK(refused.best.vias.size() >= 2);  // the dip survives: +9 mm for -2 vias fails the 2 mm judge
  CHECK(errors(l.board, l.rules, refused.best) == 0);
  route::RouterOptions aligned = options();
  aligned.judge_via_mm = -1.0;  // the price the clean-up search paid: 30 mm per via at the defaults
  const auto accepted = route::route_portfolio(l.board, l.rules, aligned, 1, {}, 1);
  CHECK(accepted.best.routed == 1);
  CHECK(accepted.best.vias.empty());  // the weave is kept: the same trade passes the aligned judge
  CHECK(accepted.best.optimized > refused.best.optimized);
  CHECK(errors(l.board, l.rules, accepted.best) == 0);
}

TEST_CASE("clean-up judge: starved re-routes never cost a connection, at any judge price", "[route][judge_align]") {
  const auto l = load_problem(breakout_problem(), "starved");
  route::RouterOptions off = options();
  off.optimize = false;
  const auto base = route::route_portfolio(l.board, l.rules, off, 1, {}, 2);
  // A re-route that cannot complete is rejected by the keep rule's completeness gate before the
  // price is consulted. Failure here is a budget phenomenon (the lifted state is strictly freer
  // than the state the connection routed in, so its old path is always in the search space):
  // starve the work budget to the routing consumption + 5k so the clean-up's searches are cut
  // off, and check that completion is untouched while the clean-up's gains shrink - at the
  // aligned price and at an extreme price alike.
  for (const double price : {-1.0, 1000.0}) {
    route::RouterOptions full = options();
    full.judge_via_mm = price;
    const auto unstarved = route::route_portfolio(l.board, l.rules, full, 1, {}, 2);
    CHECK(unstarved.best.routed == base.best.routed);
    route::RouterOptions starved = options();
    starved.work_budget = base.best.expansions + 5000;
    starved.judge_via_mm = price;
    const auto res = route::route_portfolio(l.board, l.rules, starved, 1, {}, 2);
    CHECK(res.best.routed == base.best.routed);  // no connection was lost
    CHECK(res.best.optimized < unstarved.best.optimized);  // the starved clean-up kept less
    CHECK(res.best.vias.size() >= unstarved.best.vias.size());  // and removed no more vias
    CHECK(errors(l.board, l.rules, res.best) == 0);
  }
}

TEST_CASE("clean-up judge: completion is invariant at an extreme judge price", "[route][judge_align]") {
  const auto l = load_problem(breakout_problem(), "extreme");
  route::RouterOptions off = options();
  off.optimize = false;
  const auto no_cleanup = route::route_portfolio(l.board, l.rules, off, 1, {}, 2);
  const auto at_default = route::route_portfolio(l.board, l.rules, options(), 1, {}, 2);
  route::RouterOptions extreme = options();
  extreme.judge_via_mm = 1000.0;  // would accept almost any length for one via fewer
  const auto at_extreme = route::route_portfolio(l.board, l.rules, extreme, 1, {}, 2);
  CHECK(at_default.best.routed == no_cleanup.best.routed);
  CHECK(at_extreme.best.routed == no_cleanup.best.routed);
  CHECK(at_extreme.best.vias.size() <= at_default.best.vias.size());
  CHECK(errors(l.board, l.rules, at_extreme.best) == 0);
}

TEST_CASE("clean-up judge: identical at any thread count with the aligned judge", "[route][judge_align]") {
  const auto l = load_problem(breakout_problem(), "threads");
  route::RouterOptions on = options();
  on.judge_via_mm = -1.0;
  const auto one = route::route_portfolio(l.board, l.rules, on, 1, {}, 1);
  const auto four = route::route_portfolio(l.board, l.rules, on, 1, {}, 4);
  CHECK(one.best.routed == four.best.routed);
  CHECK(one.best.tracks.size() == four.best.tracks.size());
  CHECK(one.best.vias.size() == four.best.vias.size());
  CHECK(one.best.expansions == four.best.expansions);
  CHECK(errors(l.board, l.rules, one.best) == 0);
}
