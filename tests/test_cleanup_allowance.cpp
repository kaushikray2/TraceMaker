// SPDX-License-Identifier: GPL-3.0-or-later
// Issue #81 (Trap A): the via clean-up's own work allowance (RouterOptions::cleanup_work,
// --cleanup-work). The Cleanup phase gated the optimize_vias rounds and lns_vias on
// !out_of_budget(), so a run that spends its whole work budget routing - every --work run at
// the cap, and 6 of the 7 boards of the Phase 4A slice-3 judge A/B - ran ZERO via clean-up:
// there was nothing for the clean-up judge to judge. The pair re-coupling in the same phase
// has had its own allowance since D175 (--recouple-work); cleanup_work is the same mechanism
// for the via passes: budget_scale is raised to leave cleanup_work more work units while they
// run, then restored. 0 (the default) = no allowance: the passes run only on budget left over,
// exactly as before.
#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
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

// The test_judge_align ball-grid breakout (many crossings, negotiation has to rip): a proven,
// stable routing problem whose clean-up has real via trades to judge.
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
                             {"connectedTo", {tp}}, {"obstacleId", "T" + std::to_string(n)}});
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

// The test_judge_align wall chicane: one connection, routed as a two-via dip under the walls.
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
  const fs::path dir = fs::temp_directory_path() / (std::string("tm_cleanup_allowance_test_") + tag + "_" + std::to_string(::getpid()));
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

const route::WorkCounts& cleanup_of(const route::RouteResult& r) {
  return r.work.phase[static_cast<std::size_t>(route::WorkPhase::Cleanup)];
}

}  // namespace

TEST_CASE("clean-up allowance: zero is the default, and an allowance changes nothing while budget remains", "[route][cleanup_allowance]") {
  CHECK(route::RouterOptions{}.cleanup_work == 0);
  const auto l = load_problem(wall_problem(), "inert");
  const auto base = route::route_portfolio(l.board, l.rules, options(), 1, {}, 1);
  route::RouterOptions explicit_zero = options();
  explicit_zero.cleanup_work = 0;
  const auto same = route::route_portfolio(l.board, l.rules, explicit_zero, 1, {}, 1);
  route::RouterOptions allowed = options();
  allowed.cleanup_work = 2'000'000;  // the wall spends a few thousand expansions: the budget never binds,
                                     // so raising the cap for the clean-up cannot change anything
  const auto with = route::route_portfolio(l.board, l.rules, allowed, 1, {}, 1);
  for (const auto* r : {&same.best, &with.best}) {
    CHECK(r->routed == base.best.routed);
    CHECK(r->tracks.size() == base.best.tracks.size());
    CHECK(r->vias.size() == base.best.vias.size());
    CHECK(r->expansions == base.best.expansions);
    CHECK(cleanup_of(*r).searches == cleanup_of(base.best).searches);
  }
  CHECK(errors(l.board, l.rules, base.best) == 0);
}

TEST_CASE("clean-up allowance: a budget-starved run cleans up only with an allowance, bounded by it", "[route][cleanup_allowance]") {
  const auto l = load_problem(breakout_problem(), "starved");
  route::RouterOptions off = options();
  off.optimize = false;
  const auto base = route::route_portfolio(l.board, l.rules, off, 1, {}, 1);
  const long spent = base.best.expansions;  // what routing this board costs, clean-up excluded
  CHECK(base.best.routed > 0);
  CHECK(cleanup_of(base.best).searches == 0);

  // The Trap A construction: the work budget is exactly the routing consumption, so the run
  // reaches the Cleanup phase out of budget. Without an allowance the via passes run zero
  // searches - the slice-3 A/B's six inert boards in miniature.
  route::RouterOptions starved = options();
  starved.work_budget = spent;
  const auto dry = route::route_portfolio(l.board, l.rules, starved, 1, {}, 1);
  CHECK(dry.best.routed == base.best.routed);
  CHECK(cleanup_of(dry.best).searches == 0);
  CHECK(cleanup_of(dry.best).expansions == 0);
  CHECK(cleanup_of(dry.best).commits == 0);
  CHECK(dry.best.vias.size() == base.best.vias.size());
  CHECK(errors(l.board, l.rules, dry.best) == 0);

  // An allowance of a single work unit admits exactly the first clean-up search: the budget is
  // consulted between searches, never inside one. the allowance mechanism, not leftover budget, is what admits it.
  route::RouterOptions one = options();
  one.work_budget = spent;
  one.cleanup_work = 1;
  const auto first = route::route_portfolio(l.board, l.rules, one, 1, {}, 1);
  CHECK(first.best.routed == base.best.routed);
  CHECK(cleanup_of(first.best).searches >= 1);
  const long one_search = cleanup_of(first.best).expansions;
  CHECK(one_search > 0);

  // With a real allowance the clean-up runs - and the allowance is what stops it. Measured on
  // this fixture: 250k of allowance admits 7 searches / 384k expansions (the budget is
  // consulted between searches, so the search in flight when the cap is crossed completes and
  // overshoots), while an allowance large enough for the whole clean-up admits 109 searches /
  // 4.37M expansions. The spend at 250k is a small fraction of the unconstrained spend.
  const long allowance = 250'000;
  route::RouterOptions allowed = options();
  allowed.work_budget = spent;
  allowed.cleanup_work = allowance;
  const auto res = route::route_portfolio(l.board, l.rules, allowed, 1, {}, 1);
  CHECK(res.best.routed == base.best.routed);  // the allowance never costs a connection
  CHECK(cleanup_of(res.best).searches > 1);
  CHECK(cleanup_of(res.best).expansions > allowance);  // the cap, not convergence, stopped it
  CHECK(res.best.vias.size() < dry.best.vias.size());  // and it removed vias the starved run could not
  CHECK(errors(l.board, l.rules, res.best) == 0);

  route::RouterOptions full = options();
  full.work_budget = spent;
  full.cleanup_work = 4'000'000;  // more than this board's whole clean-up costs
  const auto unbound = route::route_portfolio(l.board, l.rules, full, 1, {}, 1);
  CHECK(unbound.best.routed == base.best.routed);
  CHECK(cleanup_of(res.best).searches < cleanup_of(unbound.best).searches);
  CHECK(cleanup_of(res.best).expansions * 4 < cleanup_of(unbound.best).expansions);
  CHECK(errors(l.board, l.rules, unbound.best) == 0);
}

TEST_CASE("clean-up allowance: an incomplete board is untouched by the allowance (issue 94)", "[route][cleanup_allowance]") {
  // Issue 84 (Trap A-prime) made restore_best() fire when an allowance is present, so an
  // unruled run whose search ended away from its best state still reached the clean-up block:
  // without the restore the block - allowance included - was skipped whole. Issue 94 re-scopes
  // that restore (and the allowance raise in the block) to a COMPLETE best state. On an
  // incomplete board the restore and the funded trades reshape the state the later rounds and
  // the route_job rescue inherit, and on congested boards that cost completion: under the
  // Phase 4 gate protocol Hardware_Playground_E3_Pcb_rev0.3 routed 315 with the allowance off
  // and 310 with it spent in every round, and the 92-board comparison against phase-3-end (no
  // allowance exists there) lost connections on 12 boards. An incomplete board now behaves
  // exactly as if cleanup_work were 0 - the passes run only on budget left over - and the
  // funded clean-up belongs to the finished board, where a trade can no longer starve a
  // connection that is still open. This is the away-from-best construction of issue 84 (the
  // breakout board at 1.3M, best 22 of 24, the run ends away from its best state): before the
  // issue-94 fix the allowance admitted clean-up searches here (the old assertions of this
  // case); now it must change nothing at all.
  const auto l = load_problem(breakout_problem(), "incomplete");
  route::RouterOptions zero = options();
  zero.work_budget = 1'300'000;
  const auto dry = route::route_portfolio(l.board, l.rules, zero, 1, {}, 1);
  CHECK(dry.best.routed == 22);
  CHECK(dry.best.connections == 24);
  CHECK(cleanup_of(dry.best).searches == 0);
  CHECK(dry.best.optimized == 0);  // the block never ran: not even the budget-free smoothing
  CHECK(dry.best.vias.size() == 31);
  CHECK(errors(l.board, l.rules, dry.best) == 0);

  route::RouterOptions allowed = zero;
  allowed.cleanup_work = 4'000'000;
  const auto res = route::route_portfolio(l.board, l.rules, allowed, 1, {}, 1);
  CHECK(res.best.routed == dry.best.routed);
  CHECK(cleanup_of(res.best).searches == 0);  // the allowance buys nothing on an incomplete board
  CHECK(cleanup_of(res.best).expansions == 0);
  CHECK(cleanup_of(res.best).commits == 0);
  CHECK(res.best.optimized == dry.best.optimized);
  CHECK(res.best.vias.size() == dry.best.vias.size());
  CHECK(res.best.tracks.size() == dry.best.tracks.size());
  CHECK(errors(l.board, l.rules, res.best) == 0);
}

TEST_CASE("clean-up allowance: a time-stopped incomplete run is untouched by the allowance (issue 94)", "[route][cleanup_allowance]") {
  // Issue 89 priced the allowance on both budget axes (allowance_scale takes the max of the
  // work and time axes) so a time-stopped run's clean-up is not choked by the work-axis scale.
  // That pricing stands, and still governs the clean-up of complete boards. But a run that
  // stops INCOMPLETE is inert ground for the allowance after issue 94, on either axis: the
  // searches the original issue-89 construction admitted here are exactly the funded
  // clean-up the gate now reserves for finished boards.
  //
  // The time stop is constructed by self-calibration (owner ruling 2026-11-30). The original
  // construction used a fixed 1 s limit on the breakout board, which is machine-speed
  // dependent: on a fast core the board completes inside the second and the case failed on a
  // correct engine (GitHub CI, 2026-11-30; reproduced locally at a 2.9 s limit: routed 24/24,
  // clean-up searches 68/81, the wet run summary identical to the CI failure's). So the case
  // first routes the fixture untimed and measures the completion time t on this machine,
  // then re-runs with the limit at t/10. The timed run follows the same deterministic
  // trajectory until the clock cuts it, so it must land incomplete; asserting
  // 0 < routed < connections makes a vacuous pass (a stop before any routing, or a board
  // that completed anyway) fail instead of passing. If t is too small to split reliably the
  // case skips: the work-budget sibling case (issue 84) covers the same invariant
  // deterministically on every machine.
  const auto l = load_problem(breakout_problem(), "timestop94");
  route::RouterOptions dry = options();
  dry.work_budget = 60'000'000;
  dry.time_limit_s = 3600;  // calibration run: the work budget and completion decide, not the clock
  const auto t0 = std::chrono::steady_clock::now();
  const auto untimed = route::route_portfolio(l.board, l.rules, dry, 1, {}, 1);
  const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::cout << "timestop94: untimed run t = " << t << " s (routed " << untimed.best.routed << '/'
            << untimed.best.connections << ")\n";
  if (t < 0.2) SKIP("fixture completes too fast to split a time stop reliably (t = " + std::to_string(t) + " s)");
  dry.time_limit_s = t / 10;  // the wall clock, not the work budget, ends the search
  const auto stopped = route::route_portfolio(l.board, l.rules, dry, 1, {}, 1);
  CHECK(stopped.best.time_limited);               // the construction really is a time stop
  CHECK(stopped.best.routed > 0);                 // and not a vacuous one
  CHECK(stopped.best.routed < stopped.best.connections);  // and the board is incomplete at the stop
  CHECK(cleanup_of(stopped.best).searches == 0);  // without an allowance nothing cleans up
  route::RouterOptions wet = dry;
  wet.cleanup_work = 2'000'000;
  const auto res = route::route_portfolio(l.board, l.rules, wet, 1, {}, 1);
  CHECK(res.best.time_limited);
  CHECK(cleanup_of(res.best).searches == 0);  // the allowance is inert on an incomplete board (issue 94)
  CHECK(cleanup_of(res.best).expansions == 0);
  CHECK(errors(l.board, l.rules, res.best) == 0);
}
