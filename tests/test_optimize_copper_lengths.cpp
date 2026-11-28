// SPDX-License-Identifier: GPL-3.0-or-later
// Issue 75: the --optimize-copper keep decision must honour the D173 invariant like every
// other after-route pass (repair, refill repair, stitch): a stage's copper is kept only if
// no net is further outside a `length` or `skew` rule with it than without it
// (route_job.cpp's lengths_no_worse). Collapsing a via jog removes the two vias' barrel
// heights from the net's measured length, so on a net tuned against a minimum length the
// collapse alone can push it out of its rule while connectivity is untouched - the
// unconnected-items judge cannot see it.
//
// Construction: a warm start hands the run a finished route whose only connection carries
// a via jog (F.Cu - via - B.Cu - via - F.Cu, all on one straight line). The track length is
// 20 mm either way; the jog measures 23.2 mm with the two via spans (1.6 mm each on this
// 1.6 mm two-layer board), the collapsed route 20.0 mm. A length rule of [21, 40] mm
// therefore separates them: the jog is inside its rule, the collapse is not, and the pass
// must be refused. At [19, 40] mm the collapse stays inside and must still be kept (the
// control: the guard refuses only what the rule refuses). The router's own clean-up is
// switched off (RouterOptions::optimize) so the jog reaches the after-route pass intact -
// what is under test is optimize_copper's keep decision in run_job, nothing else.
#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "app/route_job.hpp"
#include "drc/drc.hpp"
#include "io/kicad/board_reader.hpp"
#include "io/kicad/project_reader.hpp"

using namespace tmk;
namespace fs = std::filesystem;

namespace {

// 30 x 20 mm, two copper layers. Nets: 1 GND, 2 P (2 x 2 mm pads at (5, 10) and (25, 10)
// on F.Cu), 3 S - the board dialect of tests/test_passes.cpp.
std::string board_text(const std::string& extra) {
  return R"((kicad_pcb (version 20240108) (generator "pcbnew")
  (general (thickness 1.6))
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user))
  (setup (pad_to_mask_clearance 0))
  (net 0 "") (net 1 "GND") (net 2 "P") (net 3 "S")
  (footprint "T:P" (layer "F.Cu") (at 5 10) (property "Reference" "R1")
    (pad "1" smd rect (at 0 0) (size 2 2) (layers "F.Cu") (net 2 "P")))
  (footprint "T:P" (layer "F.Cu") (at 25 10) (property "Reference" "R2")
    (pad "1" smd rect (at 0 0) (size 2 2) (layers "F.Cu") (net 2 "P")))
  (gr_rect (start 0 0) (end 30 20) (stroke (width 0.1) (type default)) (fill none) (layer "Edge.Cuts"))
)" + extra + ")\n";
}

// The jog, as a routed board's copper: F.Cu into a via at (12, 10), B.Cu to (15, 10),
// a via back up, F.Cu to the far pad.
const char* kJog = R"(  (segment (start 5 10) (end 12 10) (width 0.25) (layer "F.Cu") (net 2))
  (via (at 12 10) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 2))
  (segment (start 12 10) (end 15 10) (width 0.25) (layer "B.Cu") (net 2))
  (via (at 15 10) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 2))
  (segment (start 15 10) (end 25 10) (width 0.25) (layer "F.Cu") (net 2))
)";

std::string project() {
  return R"({
  "board": {"design_settings": {"rules": {"min_track_width": 0.1, "min_clearance": 0.15}}},
  "net_settings": {"classes": [{"name": "Default", "track_width": 0.25, "clearance": 0.2, "via_diameter": 0.6, "via_drill": 0.3},
                               {"name": "TUNED", "priority": 0}],
                   "netclass_patterns": [{"pattern": "P", "netclass": "TUNED"}]}
})";
}

// Net P must measure at least min_mm (and at most 40 mm): the rule the D173 guard reads.
std::string dru(int min_mm) {
  return "(version 1)\n\n(rule TUNED\n   (condition \"A.hasNetclass('TUNED')\")\n   (constraint length (min " + std::to_string(min_mm) +
         "mm) (max 40mm))\n)\n";
}

struct Dir {
  fs::path dir;
  explicit Dir(const std::string& name) : dir(fs::temp_directory_path() / ("tmk_optlen_" + name + "_" + std::to_string(::getpid()))) {
    fs::remove_all(dir);
    fs::create_directories(dir);
  }
  ~Dir() { fs::remove_all(dir); }
};

struct Fixture {
  Dir d;
  fs::path pcb, warm, out;
  explicit Fixture(const std::string& tag, int min_mm) : d(tag), pcb(d.dir / "b.kicad_pcb"), warm(d.dir / "warm.kicad_pcb"), out(d.dir / "out.kicad_pcb") {
    std::ofstream(pcb) << board_text("");
    std::ofstream(d.dir / "b.kicad_pro") << project();
    std::ofstream(d.dir / "b.kicad_dru") << dru(min_mm);
    std::ofstream(warm) << board_text(kJog);
  }
  app::RouteJobResult run() {
    app::RouteJob job;
    job.in = pcb.string();
    job.out = out.string();
    job.warm_pcb = warm.string();
    job.optimize_copper = true;
    job.variants = 1;
    job.threads = 1;
    job.opt.optimize = false;  // the router's own clean-up would take the jog itself; the pass under test is the after-route one
    job.opt.work_budget = 1'000'000;
    return app::run_route_job(job);
  }
};

}  // namespace

TEST_CASE("optimize-copper: a collapse that pushes a length-ruled net below its minimum is refused", "[optimize][lengths][route]") {
  Fixture f("refused", 21);
  // The construction separates the two outcomes on the length rule alone: as warmed, net P
  // measures 23.2 mm (20 mm of track + 2 x 1.6 mm of via span) and is inside [21, 40];
  // collapsed it measures 20.0 mm and is outside. Connectivity is identical either way, so
  // only the lengths_no_worse half of the keep decision can refuse the pass.
  const auto rules = io::read_design_rules(f.pcb.string());
  const auto warm_board = io::read_board_file(f.warm.string()).board;
  CHECK(drc::length_faults(warm_board, rules).empty());
  model::Board collapsed = warm_board;
  collapsed.vias.clear();
  collapsed.tracks = {model::Track{{5'000'000, 10'000'000}, {25'000'000, 10'000'000}, 250'000, 0, 2, false, sexpr::kNoNode}};
  const auto faults = drc::length_faults(collapsed, rules);
  REQUIRE(faults.size() == 1);
  CHECK(faults.begin()->first == "length_out_of_range P");

  const auto r = f.run();
  INFO(r.summary.dump(1));
  REQUIRE(r.result.routed == 1);
  REQUIRE(r.summary.contains("optimize_copper"));
  CHECK(r.summary["optimize_copper"]["jogs"] == 1);     // the pass found the jog and collapsed it ...
  CHECK(r.summary["optimize_copper"]["kept"] == false);  // ... and the keep decision refused it on the length rule
  CHECK(r.summary["optimize_copper"]["collapsed"] == 0);
  CHECK(r.result.vias.size() == 2);  // the jog is still on the board as written
}

TEST_CASE("optimize-copper: a collapse that stays inside the length rule is still kept", "[optimize][lengths][route]") {
  Fixture f("kept", 19);
  const auto rules = io::read_design_rules(f.pcb.string());
  const auto warm_board = io::read_board_file(f.warm.string()).board;
  CHECK(drc::length_faults(warm_board, rules).empty());
  const auto r = f.run();
  INFO(r.summary.dump(1));
  REQUIRE(r.result.routed == 1);
  REQUIRE(r.summary.contains("optimize_copper"));
  CHECK(r.summary["optimize_copper"]["jogs"] == 1);
  CHECK(r.summary["optimize_copper"]["kept"] == true);
  CHECK(r.summary["optimize_copper"]["collapsed"] == 1);
  CHECK(r.result.vias.empty());
  REQUIRE(r.result.tracks.size() == 1);  // collapse + collinear merge: one straight track
  CHECK(r.result.tracks[0].layer == 0);
}
