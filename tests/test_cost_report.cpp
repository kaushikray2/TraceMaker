// SPDX-License-Identifier: GPL-3.0-or-later
// Issue 26 (reporting half): the route summary's per-layer and per-variant cost reporting.
// vias_by_layer_pair counts each via once, under the pair of its outer copper layers however
// many layers it spans; length_by_layer sums track length under each track's own layer; a
// portfolio run's variants rows carry each variant's routed / vias / length_mm with the winner
// marked, the winner's row carries its clean-up accounting, and the rows reconcile with the
// summary's headline numbers.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/route_job.hpp"
#include "model/board.hpp"

namespace fs = std::filesystem;
using namespace tmk;
using Catch::Matchers::WithinAbs;

namespace {

// A board in name only: the four copper layers the reporting helpers read names from.
model::Board four_layer_board() {
  model::Board b;
  b.layers = {{0, "F.Cu", "F.Cu", "signal", "", 0}, {4, "In1.Cu", "In1.Cu", "signal", "", 1},
              {6, "In2.Cu", "In2.Cu", "signal", "", 2}, {31, "B.Cu", "B.Cu", "signal", "", 3}};
  b.copper = {0, 1, 2, 3};
  return b;
}

// 30 x 20 mm, two layers. Net A joins an F.Cu pad to a B.Cu pad, so any route of it changes
// layer at least once; net B joins two F.Cu pads on an empty board.
const std::string kBoard = R"((kicad_pcb (version 20241229) (generator "pcbnew")
	(general (thickness 1.6))
	(layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))
	(setup (pad_to_mask_clearance 0))
	(net 0 "")
	(net 1 "A")
	(net 2 "B")
	(footprint "T:J" (layer "F.Cu") (at 5 10)
		(pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "A")))
	(footprint "T:J" (layer "B.Cu") (at 25 10)
		(pad "1" smd rect (at 0 0) (size 1 1) (layers "B.Cu") (net 1 "A")))
	(footprint "T:J" (layer "F.Cu") (at 5 15)
		(pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 2 "B"))
		(pad "2" smd rect (at 20 0) (size 1 1) (layers "F.Cu") (net 2 "B")))
	(gr_rect (start 0 0) (end 30 20) (stroke (width 0.1) (type default)) (fill none) (layer "Edge.Cuts"))
)
)";

struct JobDir {
  fs::path dir, pcb, out;
  explicit JobDir(const std::string& name)
      : dir(fs::temp_directory_path() / ("tmk_cost_report_" + name + "_" + std::to_string(::getpid()))),
        pcb(dir / "b.kicad_pcb"),
        out(dir / "out.kicad_pcb") {
    fs::remove_all(dir);
    fs::create_directories(dir);
    std::ofstream(pcb) << kBoard;
    std::ofstream(dir / "b.kicad_pro") << "{}";
  }
  ~JobDir() { fs::remove_all(dir); }
  app::RouteJobResult run(int variants) {
    app::RouteJob job;
    job.in = pcb.string();
    job.out = out.string();
    job.variants = variants;
    job.threads = 1;
    job.opt.seed = 1;
    job.opt.work_budget = 4'000'000;
    return app::run_route_job(job);
  }
};

long via_sum(const nlohmann::json& j) {
  long sum = 0;
  for (const auto& [k, v] : j.items()) sum += v.get<long>();
  return sum;
}

double length_sum(const nlohmann::json& j) {
  double sum = 0;
  for (const auto& [k, v] : j.items()) sum += v.get<double>();
  return sum;
}

}  // namespace

TEST_CASE("cost report: a via is counted once under its outer layer pair", "[cost_report]") {
  const auto b = four_layer_board();
  std::vector<model::Via> vias(4);
  vias[0].layer_top = 0; vias[0].layer_bottom = 3;  // through, spans all four layers
  vias[1].layer_top = 0; vias[1].layer_bottom = 3;
  vias[2].layer_top = 0; vias[2].layer_bottom = 1;  // blind, F.Cu-In1.Cu
  vias[3].layer_top = 2; vias[3].layer_bottom = 3;  // blind, In2.Cu-B.Cu
  const auto j = app::vias_by_layer_pair_json(b, vias);
  REQUIRE(j.size() == 3);
  CHECK(j["F.Cu-B.Cu"].get<long>() == 2);  // the two four-layer vias count here, not per layer crossed
  CHECK(j["F.Cu-In1.Cu"].get<long>() == 1);
  CHECK(j["In2.Cu-B.Cu"].get<long>() == 1);
  CHECK(via_sum(j) == 4);  // reconciles with the via count
  CHECK(app::vias_by_layer_pair_json(b, {}).empty());
  // A span given bottom first is the same pair; one outside the board's copper is counted, not looked up (issue 93).
  vias[0].layer_top = 3; vias[0].layer_bottom = 0;
  vias[2].layer_top = -1; vias[2].layer_bottom = 1;
  vias[3].layer_top = 2; vias[3].layer_bottom = 4;
  const auto odd = app::vias_by_layer_pair_json(b, vias);
  CHECK(odd["F.Cu-B.Cu"].get<long>() == 2);
  CHECK(odd["unknown"].get<long>() == 2);
  CHECK(via_sum(odd) == 4);
}

TEST_CASE("cost report: track length is summed under each track's own layer", "[cost_report]") {
  const auto b = four_layer_board();
  std::vector<model::Track> tracks(3);
  tracks[0].layer = 0; tracks[0].a = {0, 0}; tracks[0].b = {3'000'000, 4'000'000};  // 5 mm on F.Cu
  tracks[1].layer = 0; tracks[1].a = {0, 0}; tracks[1].b = {0, 2'000'000};          // 2 mm more on F.Cu
  tracks[2].layer = 3; tracks[2].a = {0, 0}; tracks[2].b = {6'000'000, 8'000'000};  // 10 mm on B.Cu
  const auto j = app::length_by_layer_json(b, tracks);
  REQUIRE(j.size() == 2);
  CHECK_THAT(j["F.Cu"].get<double>(), WithinAbs(7.0, 1e-9));
  CHECK_THAT(j["B.Cu"].get<double>(), WithinAbs(10.0, 1e-9));
  CHECK_THAT(length_sum(j), WithinAbs(17.0, 1e-9));  // reconciles with the total track length
  CHECK(app::length_by_layer_json(b, {}).empty());
  // A track on a layer outside the board's copper is counted, not looked up.
  tracks[1].layer = -1;
  tracks[2].layer = 4;
  const auto odd = app::length_by_layer_json(b, tracks);
  CHECK_THAT(odd["F.Cu"].get<double>(), WithinAbs(5.0, 1e-9));
  CHECK_THAT(odd["unknown"].get<double>(), WithinAbs(12.0, 1e-9));
  CHECK_THAT(length_sum(odd), WithinAbs(17.0, 1e-9));
}

TEST_CASE("cost report: a portfolio summary's variant rows reconcile with its headline", "[cost_report][route]") {
  JobDir d("portfolio");
  const auto r = d.run(2);
  INFO(r.summary.dump(1));
  REQUIRE(r.result.routed == 2);
  const auto& s = r.summary;
  REQUIRE(s.contains("vias_by_layer_pair"));
  REQUIRE(s.contains("length_by_layer"));
  REQUIRE(s.contains("length_mm"));
  REQUIRE(s.contains("variants"));
  // The layer breakdown reconciles with the headline counts.
  CHECK(via_sum(s["vias_by_layer_pair"]) == s["vias"].get<long>());
  CHECK(s["vias"].get<long>() == static_cast<long>(r.result.vias.size()));
  CHECK(s["vias_by_layer_pair"]["F.Cu-B.Cu"].get<long>() >= 1);  // net A cannot route without a layer change
  CHECK_THAT(length_sum(s["length_by_layer"]), WithinAbs(s["length_mm"].get<double>(), 1e-6));
  // One row per variant run, in run order; exactly one winner, and its numbers are the headline's.
  const auto& rows = s["variants"];
  REQUIRE(rows.size() == 2);
  int winners = 0;
  for (const auto& row : rows) {
    CHECK(row.contains("vias"));
    CHECK(row.contains("length_mm"));
    if (!row["best"].get<bool>()) {
      CHECK(!row.contains("optimized"));  // the clean-up accounting rides on the winner's row only
      continue;
    }
    ++winners;
    CHECK(row["routed"].get<int>() == s["routed"].get<int>());
    CHECK(row["vias"].get<long>() == s["vias"].get<long>());
    CHECK_THAT(row["length_mm"].get<double>(), WithinAbs(s["length_mm"].get<double>(), 1e-6));
    CHECK(row.contains("optimized"));
    CHECK(row.contains("tidied"));
    CHECK(row["optimized"].get<int>() == r.result.optimized);
    CHECK(row["tidied"].get<int>() == r.result.tidied);
  }
  CHECK(winners == 1);
}

TEST_CASE("cost report: a single-variant summary carries the layer breakdown and no variants", "[cost_report][route]") {
  JobDir d("single");
  const auto r = d.run(1);
  INFO(r.summary.dump(1));
  REQUIRE(r.result.routed == 2);
  const auto& s = r.summary;
  CHECK(!s.contains("variants"));
  REQUIRE(s.contains("vias_by_layer_pair"));
  REQUIRE(s.contains("length_by_layer"));
  CHECK(via_sum(s["vias_by_layer_pair"]) == s["vias"].get<long>());
  CHECK_THAT(length_sum(s["length_by_layer"]), WithinAbs(s["length_mm"].get<double>(), 1e-6));
}
