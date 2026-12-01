// SPDX-License-Identifier: GPL-3.0-or-later
// Issue 80 (Phase 4): route-batch manifests carry the Phase 4 route options, and the batch
// summary aggregates the jobs' banked redecomp counters (issue 74) across all jobs.
//
// The fixtures are the sibling tests' boards, reused because their behaviour is pinned:
// the issue-72 SRJ problem from test_redecomp.cpp (BGA breakout + VCC multi-pin net + a
// sealed BLK connection that never routes, so the relax rescue runs and supersedes the
// first stage - the winner ran no re-decomposition itself, the job total kept the rounds),
// and the pre-routed pair board from test_passes.cpp's issue-79 test, its halves renamed
// SIG_P/SIG_N so named_pairs detects them inside the job (a manifest cannot name pairs:
// pair nets are net ids the job resolves from the loaded board).
#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "app/batch.hpp"
#include "io/srj/srj.hpp"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace tmk;

namespace {

std::string problem2() {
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
  obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", -8.0}, {"y", -5.5}}}, {"width", 1.0}, {"height", 1.0},
                       {"connectedTo", {"blk"}}, {"obstacleId", "pad_blk"}, {"componentId", "J3"}});
  obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", 8.0}, {"y", -5.5}}}, {"width", 1.0}, {"height", 1.0},
                       {"connectedTo", {"blk2"}}, {"obstacleId", "pad_blk2"}, {"componentId", "J3"}});
  auto wall = [&](const std::string& id, double x, double y, double w, double h) {
    obstacles.push_back({{"type", "rect"}, {"layers", {"top", "bottom"}}, {"center", {{"x", x}, {"y", y}}}, {"width", w}, {"height", h},
                         {"obstacleId", id}, {"componentId", "WALL"}});
  };
  wall("ring1", -9.2, -5.5, 0.5, 2.9);
  wall("ring2", -6.8, -5.5, 0.5, 2.9);
  wall("ring3", -8.0, -6.7, 2.9, 0.5);
  wall("ring4", -8.0, -4.3, 2.9, 0.5);
  connections.push_back({{"name", "BLK"},
                         {"pointsToConnect",
                          {{{"x", -8.0}, {"y", -5.5}, {"layer", "top"}, {"pointId", "blk"}}, {{"x", 8.0}, {"y", -5.5}, {"layer", "top"}, {"pointId", "blk2"}}}},
                         {"rootConnectionName", "BLK"}});
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  return p.dump();
}

fs::path write_problem2(const fs::path& dir) {
  const auto files = io::srj_to_kicad(io::read_srj(problem2()));
  fs::create_directories(dir);
  const fs::path pcb = dir / "b.kicad_pcb";
  std::ofstream(pcb) << files.pcb;
  std::ofstream(dir / "b.kicad_pro") << files.pro;
  if (!files.dru.empty()) std::ofstream(dir / "b.kicad_dru") << files.dru;
  return pcb;
}

std::string seg(double x0, double y0, double x1, double y1, int net, double w = 0.2, const std::string& layer = "F.Cu") {
  return "  (segment (start " + std::to_string(x0) + " " + std::to_string(y0) + ") (end " + std::to_string(x1) + " " + std::to_string(y1) + ") (width " +
         std::to_string(w) + ") (layer \"" + layer + "\") (net " + std::to_string(net) + "))\n";
}

std::string gnd_zone(const std::string& layer) {
  return "  (zone (net 1) (net_name \"GND\") (layer \"" + layer + "\") (uuid \"z" + layer +
         "\") (hatch edge 0.5) (connect_pads yes (clearance 0.2))\n"
         "    (min_thickness 0.25) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))\n"
         "    (polygon (pts (xy 1 1) (xy 29 1) (xy 29 19) (xy 1 19))))\n";
}

// The issue-79 board: a pre-routed pair, both halves changing layers once, over GND zones
// on both layers. The halves are named SIG_P/SIG_N so the job's named_pairs finds them.
fs::path write_pair_board(const fs::path& dir) {
  const std::string head = R"((kicad_pcb (version 20240108) (generator "pcbnew")
  (general (thickness 1.6))
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user))
  (setup (pad_to_mask_clearance 0))
  (net 0 "") (net 1 "GND") (net 2 "SIG_P") (net 3 "SIG_N")
  (footprint "T:H" (layer "F.Cu") (at 3 17) (property "Reference" "J1")
    (pad "1" thru_hole circle (at 0 0) (size 1.6 1.6) (drill 0.8) (layers "*.Cu") (net 1 "GND")))
  (footprint "T:P" (layer "F.Cu") (at 5 5) (property "Reference" "R1")
    (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 2 "SIG_P")))
  (footprint "T:P" (layer "B.Cu") (at 15 10) (property "Reference" "R2")
    (pad "1" smd rect (at 0 0) (size 1 1) (layers "B.Cu") (net 2 "SIG_P")))
  (footprint "T:P" (layer "F.Cu") (at 5 5.85) (property "Reference" "R3")
    (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 3 "SIG_N")))
  (footprint "T:P" (layer "B.Cu") (at 15 10.85) (property "Reference" "R4")
    (pad "1" smd rect (at 0 0) (size 1 1) (layers "B.Cu") (net 3 "SIG_N")))
  (gr_rect (start 0 0) (end 30 20) (stroke (width 0.1) (type default)) (fill none) (layer "Edge.Cuts"))
)";
  const std::string sig = seg(5, 5, 15, 5, 2) + seg(15, 5, 15, 10, 2, 0.2, "B.Cu") +
                          "  (via (at 15 5) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net 2))\n" +
                          seg(5, 5.85, 15, 5.85, 3) + seg(15, 5.85, 15, 10.85, 3, 0.2, "B.Cu") +
                          "  (via (at 15 5.85) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net 3))\n";
  fs::create_directories(dir);
  const fs::path in = dir / "pair.kicad_pcb";
  std::ofstream(in) << head + gnd_zone("F.Cu") + gnd_zone("B.Cu") + sig + ")\n";
  return in;
}

// The slice-3 wall chicane (test_judge_align.cpp): one connection between two top-layer
// pads, split by two offset top-layer keep-out walls. The straight line is 8 mm; dipping
// under the walls costs the track plus two vias, weaving around the wall ends on layer
// costs about 17 mm of track and no vias. At the routing via price the dip wins, so the
// routed board carries the dip; the clean-up search finds the weave, a -2-via / +9 mm
// trade the 2 mm judge refuses and the aligned judge accepts.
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

fs::path write_wall(const fs::path& dir) {
  const auto files = io::srj_to_kicad(io::read_srj(wall_problem()));
  fs::create_directories(dir);
  const fs::path pcb = dir / "wall.kicad_pcb";
  std::ofstream(pcb) << files.pcb;
  std::ofstream(dir / "wall.kicad_pro") << files.pro;
  if (!files.dru.empty()) std::ofstream(dir / "wall.kicad_dru") << files.dru;
  return pcb;
}

json job(const fs::path& in, const fs::path& dir, const std::string& name, const json& options) {
  return {{"input", in.string()},
          {"output", (dir / (name + "_out.kicad_pcb")).string()},
          {"json", (dir / (name + ".json")).string()},
          {"options", options}};
}

struct BatchRun {
  int rc = -1;
  json summary;
  std::vector<json> job_jsons;
};

BatchRun run_manifest(const fs::path& dir, const json& jobs, const std::vector<std::string>& names) {
  const fs::path mp = dir / "manifest.json";
  std::ofstream(mp) << json{{"threads", 4}, {"jobs", jobs}}.dump();
  const fs::path sum = dir / "batch_summary.json";
  BatchRun r;
  r.rc = app::run_batch(mp.string(), 0, sum.string(), [](const std::string&) {});
  r.summary = json::parse(std::ifstream(sum));
  for (const auto& n : names) r.job_jsons.push_back(json::parse(std::ifstream(dir / (n + ".json"))));
  return r;
}

std::string read_all(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace

TEST_CASE("batch: manifest redecompose drives re-decomposition; batch totals sum every job's banked counters", "[batch_p4]") {
  const fs::path dir = fs::temp_directory_path() / ("tm_batch_p4_redec_" + std::to_string(::getpid()));
  fs::remove_all(dir);
  const fs::path pcb = write_problem2(dir);
  const json opts = {{"variants", 1}, {"work", 8000000}, {"redecompose", 1}};
  const auto r = run_manifest(dir, json::array({job(pcb, dir, "j1", opts), job(pcb, dir, "j2", opts)}), {"j1", "j2"});
  CHECK(r.rc == 3);  // both boards partial (the sealed BLK connection), none failed
  REQUIRE(r.job_jsons.size() == 2);
  long total_rounds = 0, total_changed = 0, winner_rounds = 0;
  for (const auto& j : r.job_jsons) {
    CHECK(j.value("routed", 0) == 31);
    CHECK(j.value("connections", 0) == 32);
    REQUIRE(j.value("job_redecomp_rounds", 0) > 0);  // re-decomposition ran, driven by the manifest key
    // The relax rescue supersedes the first stage, and the winning stage ran no
    // re-decomposition itself: the winner-scoped count is absent, the rounds live
    // only in the job total (issue 74's pattern, reproduced through the batch).
    CHECK(j.value("redecomp_rounds", 0) == 0);
    CHECK(j.value("job_redecomp_changed", 0) > 0);
    total_rounds += j.value("job_redecomp_rounds", 0);
    total_changed += j.value("job_redecomp_changed", 0);
    winner_rounds += j.value("redecomp_rounds", 0);
  }
  // The batch totals sum the jobs' banked counters - strictly more than the
  // winner-scoped sum, which is what makes them the only complete count.
  REQUIRE(r.summary["batch"].value("job_redecomp_rounds", 0L) == total_rounds);
  CHECK(r.summary["batch"].value("job_redecomp_changed", 0L) == total_changed);
  CHECK(total_rounds > winner_rounds);
  REQUIRE(r.summary["jobs"].size() == 2);
  for (std::size_t i = 0; i < 2; ++i) {  // the batch's per-job rows carry what each job reported
    CHECK(r.summary["jobs"][i].value("job_redecomp_rounds", 0) == r.job_jsons[i].value("job_redecomp_rounds", 0));
    CHECK(r.summary["jobs"][i].value("job_redecomp_changed", 0) == r.job_jsons[i].value("job_redecomp_changed", 0));
  }
  fs::remove_all(dir);
}

TEST_CASE("batch: stitch pair transitions and optimize-copper run from a manifest; bad Phase 4 values fail only their board", "[batch_p4]") {
  const fs::path dir = fs::temp_directory_path() / ("tm_batch_p4_stitch_" + std::to_string(::getpid()));
  fs::remove_all(dir);
  const fs::path pcb = write_pair_board(dir);
  const json stitch_base = {{"variants", 1}, {"work", 2000000}, {"stitch_vias", "return"}, {"stitch_returns", {"SIG_P=GND", "SIG_N=GND"}}};
  json stitch_on = stitch_base;
  stitch_on["stitch_pair_transitions"] = true;
  const json optcop = {{"variants", 1}, {"work", 2000000}, {"optimize_copper", true}};
  const json bad_vsm = {{"variants", 1}, {"work", 2000000}, {"via_search_mult", 101}};
  const json bad_judge = {{"variants", 1}, {"work", 2000000}, {"judge_via_mm", -2}};
  const json bad_stitch = {{"variants", 1}, {"work", 2000000}, {"stitch_vias", "bogus"}};
  const auto r = run_manifest(dir,
                              json::array({job(pcb, dir, "pair_on", stitch_on), job(pcb, dir, "pair_off", stitch_base),
                                           job(pcb, dir, "optcop", optcop), job(pcb, dir, "bad_vsm", bad_vsm),
                                           job(pcb, dir, "bad_judge", bad_judge), job(pcb, dir, "bad_stitch", bad_stitch)}),
                              {"pair_on", "pair_off", "optcop", "bad_vsm", "bad_judge", "bad_stitch"});
  CHECK(r.rc == 1);  // the three bad boards failed; the good ones still ran
  REQUIRE(r.job_jsons.size() == 6);
  const auto& on = r.job_jsons[0];
  REQUIRE(on.contains("stitch"));
  CHECK(on["stitch"].value("pair_stitch_vias", 0) == 1);  // one pair via for the pair's one transition
  CHECK(on["stitch"].value("kept", false));
  const auto& off = r.job_jsons[1];
  REQUIRE(off.contains("stitch"));
  CHECK(off["stitch"].value("pair_stitch_vias", 0) == 0);  // same board, option off: served per via instead
  CHECK(r.job_jsons[2].contains("optimize_copper"));       // the pass ran because the manifest asked
  CHECK(r.job_jsons[3].value("error", std::string()).find("via_search_mult") != std::string::npos);
  CHECK(r.job_jsons[4].value("error", std::string()).find("judge_via_mm") != std::string::npos);
  CHECK(r.job_jsons[5].value("error", std::string()).find("stitch_vias") != std::string::npos);
  fs::remove_all(dir);
}

TEST_CASE("batch: via-search-mult and judge-via-mm drive their stages; explicit defaults are inert", "[batch_p4]") {
  const fs::path dir = fs::temp_directory_path() / ("tm_batch_p4_via_" + std::to_string(::getpid()));
  fs::remove_all(dir);
  const fs::path pcb = write_problem2(dir);
  const json base = {{"variants", 1}, {"work", 8000000}};
  json defaults = base;
  defaults["redecompose"] = 0;
  defaults["optimize_copper"] = false;
  defaults["via_search_mult"] = 1.0;
  defaults["judge_via_mm"] = -1.0;  // the default since the issue 67 flip
  defaults["stitch_pair_transitions"] = false;
  json vsm = base;
  vsm["via_search_mult"] = 3.0;
  const auto r = run_manifest(dir,
                              json::array({job(pcb, dir, "plain", base), job(pcb, dir, "defaults", defaults),
                                           job(pcb, dir, "vsm", vsm)}),
                              {"plain", "defaults", "vsm"});
  CHECK(r.rc == 3);
  REQUIRE(r.job_jsons.size() == 3);
  const auto& plain = r.job_jsons[0];
  const auto& def = r.job_jsons[1];
  // A manifest that spells out every Phase 4 default routes exactly as one that omits them.
  for (const char* k : {"routed", "connections", "vias"}) CHECK(def.value(k, 0) == plain.value(k, 0));
  CHECK(read_all(dir / "defaults_out.kicad_pcb") == read_all(dir / "plain_out.kicad_pcb"));
  CHECK(!def.contains("optimize_copper"));
  CHECK(!def.contains("stitch"));
  // No job re-decomposed, so the batch totals stay absent (as the job keys do).
  CHECK(!r.summary["batch"].contains("job_redecomp_rounds"));
  const auto& v = r.job_jsons[2];
  // At three times the via price the detailed searches price their way to a different
  // board: same completion, a different via count, different copper.
  CHECK(v.value("routed", 0) == plain.value("routed", 0));
  CHECK(v.value("vias", 0) != plain.value("vias", 0));
  CHECK(read_all(dir / "vsm_out.kicad_pcb") != read_all(dir / "plain_out.kicad_pcb"));
  fs::remove_all(dir);
}

TEST_CASE("batch: judge-via-mm in a manifest drives the clean-up judge", "[batch_p4]") {
  const fs::path dir = fs::temp_directory_path() / ("tm_batch_p4_judge_" + std::to_string(::getpid()));
  fs::remove_all(dir);
  const fs::path pcb = write_wall(dir);
  const json base = {{"variants", 1}, {"work", 4000000}};
  json legacy = base;
  legacy["judge_via_mm"] = 2.0;  // pinned: the wall_def job below is the legacy (pre-flip) judge
  json aligned = base;
  aligned["judge_via_mm"] = -1.0;
  const auto r = run_manifest(dir, json::array({job(pcb, dir, "wall_def", legacy), job(pcb, dir, "wall_aligned", aligned)}),
                              {"wall_def", "wall_aligned"});
  CHECK(r.rc == 0);  // the chicane's one connection routes in both jobs
  REQUIRE(r.job_jsons.size() == 2);
  const auto& def = r.job_jsons[0];
  const auto& ali = r.job_jsons[1];
  CHECK(def.value("routed", 0) == 1);
  CHECK(ali.value("routed", 0) == 1);
  CHECK(def.value("vias", 0) >= 2);  // the dip survives the 2 mm judge: -2 vias for +9 mm fails it
  CHECK(ali.value("vias", 0) == 0);  // the aligned judge keeps the weave the clean-up search found
  CHECK(read_all(dir / "wall_aligned_out.kicad_pcb") != read_all(dir / "wall_def_out.kicad_pcb"));
  fs::remove_all(dir);
}

TEST_CASE("batch: judge-via-mm rejects fractional negatives (issue 83)", "[batch_p4]") {
  // -0.5 passed the old -1..1000 range on both surfaces and silently selected the aligned
  // judge (judge_via_nm treats any negative as aligned). Both surfaces now validate through
  // judge_via_mm_valid: exactly -1, or a number in [0, 1000]. (-1 and 2 in a manifest are
  // covered by the cases above; the CLI flag checks the same predicate.)
  CHECK(tmk::app::judge_via_mm_valid(-1.0));
  CHECK(tmk::app::judge_via_mm_valid(0.0));
  CHECK(tmk::app::judge_via_mm_valid(2.0));
  CHECK(tmk::app::judge_via_mm_valid(1000.0));
  CHECK(!tmk::app::judge_via_mm_valid(-0.5));
  CHECK(!tmk::app::judge_via_mm_valid(-1.5));
  CHECK(!tmk::app::judge_via_mm_valid(1000.5));
  const fs::path dir = fs::temp_directory_path() / ("tm_batch_p4_judge83_" + std::to_string(::getpid()));
  fs::remove_all(dir);
  const fs::path pcb = write_problem2(dir);
  const json good = {{"variants", 1}, {"work", 2000000}, {"judge_via_mm", 0}};
  const json bad = {{"variants", 1}, {"work", 2000000}, {"judge_via_mm", -0.5}};
  const auto r = run_manifest(dir, json::array({job(pcb, dir, "good", good), job(pcb, dir, "bad", bad)}), {"good", "bad"});
  CHECK(r.rc == 1);  // only the -0.5 job failed; the 0 job still ran
  REQUIRE(r.job_jsons.size() == 2);
  CHECK(!r.job_jsons[0].contains("error"));
  CHECK(r.job_jsons[1].value("error", std::string()).find("judge_via_mm") != std::string::npos);
  fs::remove_all(dir);
}

TEST_CASE("batch: cleanup-work in a manifest drives the clean-up allowance; a negative value fails only its board", "[batch_p4]") {
  // Issue 85: cleanup_work (issue 81) had no batch key - the #80 and #81 branches
  // developed in parallel off the same base, so a manifest naming it failed as an
  // unknown option. The key now mirrors the CLI flag through apply_option.
  const fs::path dir = fs::temp_directory_path() / ("tm_batch_p4_cleanup_" + std::to_string(::getpid()));
  fs::remove_all(dir);
  const fs::path pcb = write_problem2(dir);
  // Calibrated on this fixture (seeded, measured): the board routes 31/32 at every
  // budget up to 20M (one connection is unroutable), and at a 4M work budget the winning
  // stage spends its budget routing, so without an allowance the job's clean-up runs
  // zero searches. Before issue 94, cleanup_work = 4M admitted 69 searches here and the
  // returned board dropped 31 -> 27 vias at the same 31/32 completion; issue 94 spends
  // the allowance only on a completely routed board (funded clean-up on an incomplete
  // board cost completion against phase-3-end - see test_cleanup_allowance), so on this
  // fixture the key now lands but is inert, exactly as the CLI flag is. The funded path
  // on complete boards is covered by the [cleanup_allowance] cases.
  const json base = {{"variants", 1}, {"work", 4000000}};
  json allowed = base;
  allowed["cleanup_work"] = 4000000;
  json explicit_zero = base;
  explicit_zero["cleanup_work"] = 0;
  json bad = base;
  bad["cleanup_work"] = -1;
  const auto r = run_manifest(dir,
                              json::array({job(pcb, dir, "omit", base), job(pcb, dir, "allowed", allowed),
                                           job(pcb, dir, "zero", explicit_zero), job(pcb, dir, "bad", bad)}),
                              {"omit", "allowed", "zero", "bad"});
  CHECK(r.rc == 1);  // only the negative-value job failed; the other three still ran
  REQUIRE(r.job_jsons.size() == 4);
  const auto cleanup_searches = [](const json& j) { return j["work"]["cleanup"].value("searches", 0L); };
  const auto& omit = r.job_jsons[0];
  CHECK(!omit.contains("error"));  // omission parses, as before
  CHECK(omit.value("routed", 0) == 31);
  CHECK(cleanup_searches(omit) == 0);
  const auto& with = r.job_jsons[1];
  CHECK(!with.contains("error"));  // the key is accepted (unknown option before the fix)
  CHECK(with.value("routed", 0) == omit.value("routed", 0));
  CHECK(cleanup_searches(with) == 0);  // it lands, and is inert on this incomplete board (issue 94)
  CHECK(with.value("vias", 0) == omit.value("vias", 0));
  const auto& zero = r.job_jsons[2];
  CHECK(!zero.contains("error"));
  CHECK(cleanup_searches(zero) == 0);
  CHECK(read_all(dir / "zero_out.kicad_pcb") == read_all(dir / "omit_out.kicad_pcb"));  // explicit 0 == omission
  CHECK(r.job_jsons[3].value("error", std::string()).find("cleanup_work") != std::string::npos);
  fs::remove_all(dir);
}

