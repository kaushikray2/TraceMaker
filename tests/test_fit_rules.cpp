// SPDX-License-Identifier: GPL-3.0-or-later
// Rule fit (doc 20 §2.8, D194) and the chain measurement (doc 20 §2.9).
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "core/platform.hpp"

#include <filesystem>
#include <fstream>
#include <string>

#include <nlohmann/json.hpp>

#include "app/chains.hpp"
#include "app/route_job.hpp"
#include "drc/fit_rules.hpp"
#include "io/kicad/board_reader.hpp"
#include "io/kicad/project_reader.hpp"
#include "passes/repair.hpp"
#include "route/obstacles.hpp"
#include "route/router.hpp"

using namespace tmk;
namespace fs = std::filesystem;

namespace {

struct TempDir {
  fs::path dir;
  TempDir() : dir(fs::temp_directory_path() / ("tm_fit_" + std::to_string(tmk::platform::current_pid()))) { fs::create_directories(dir); }
  ~TempDir() { fs::remove_all(dir); }
};

// 30 x 20 mm, two layers, KiCad 5 format (no edge clearance in the file: KiCad 10's default of 0.5 mm holds). `fingers` connector pads
// sit 0.1 mm from the top edge, as a card-edge connector's do. With `thin`, five tracks of 0.15 mm join them to inner pads, under the
// file's 0.2 mm minimum and the class's 0.25 mm.
std::string board(int fingers, bool thin) {
  std::string s = R"((kicad_pcb (version 20171130) (host pcbnew 5.1.6)
  (general (thickness 1.6))
  (layers
    (0 F.Cu signal)
    (31 B.Cu signal)
    (44 Edge.Cuts user)
  )
  (setup (trace_min 0.2) (pad_to_mask_clearance 0))
  (net 0 "")
)";
  for (int i = 0; i < 5; ++i) s += "  (net " + std::to_string(i + 1) + " N" + std::to_string(i) + ")\n";
  s += "  (net_class Default \"\" (clearance 0.2) (trace_width 0.25) (via_dia 0.8) (via_drill 0.4)";
  for (int i = 0; i < 5; ++i) s += " (add_net N" + std::to_string(i) + ")";
  s += ")\n  (module T:J (layer F.Cu) (at 5 0.6)\n    (fp_text reference J1 (at 0 0) (layer F.SilkS))";
  for (int i = 0; i < 5; ++i)
    s += "\n    (pad " + std::to_string(i + 1) + " smd rect (at " + std::to_string(i * 2) + " " + (i < fingers ? "0" : "3") +
         ") (size 1 1) (layers F.Cu F.Paste F.Mask) (net " + std::to_string(i + 1) + " N" + std::to_string(i) + "))";
  s += ")\n  (module T:U (layer F.Cu) (at 5 12)\n    (fp_text reference U1 (at 0 0) (layer F.SilkS))";
  for (int i = 0; i < 5; ++i)
    s += "\n    (pad " + std::to_string(i + 1) + " smd rect (at " + std::to_string(i * 2) + " 0) (size 1 1) (layers F.Cu F.Paste F.Mask) (net " + std::to_string(i + 1) + " N" +
         std::to_string(i) + "))";
  s += ")\n";
  if (thin)
    for (int i = 0; i < 5; ++i)
      s += "  (segment (start " + std::to_string(5 + i * 2) + " " + (i < fingers ? "0.6" : "3.6") + ") (end " + std::to_string(5 + i * 2) + " 12) (width 0.15) (layer F.Cu) (net " +
           std::to_string(i + 1) + "))\n";
  s += R"(  (gr_line (start 0 0) (end 30 0) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 30 0) (end 30 20) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 30 20) (end 0 20) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 0 20) (end 0 0) (layer Edge.Cuts) (width 0.1))
)
)";
  return s;
}

const drc::FittedRule* change(const drc::FitReport& r, const std::string& rule) {
  for (const auto& c : r.changes)
    if (c.rule == rule) return &c;
  return nullptr;
}

}  // namespace

TEST_CASE("rule fit: pads inside the edge clearance bring it down to their gap, and only with enough evidence", "[fit]") {
  TempDir d;
  const fs::path p = d.dir / "fingers.kicad_pcb", q = d.dir / "two.kicad_pcb";
  std::ofstream(p) << board(4, false);
  std::ofstream(q) << board(2, false);
  {
    auto rules = io::read_design_rules(p.string());
    REQUIRE(rules.minimums.copper_edge_clearance == 500'000);
    const auto fit = drc::fit_rules(io::read_board_file(p.string()).board, rules);
    const auto* c = change(fit, "copper_edge_clearance");
    REQUIRE(c);
    CHECK(c->from == 500'000);
    CHECK(c->evidence == 4);
    // The pads' edge is 0.1 mm from the edge line's centre; the line is 0.1 mm wide, so its copper side is 0.05 mm nearer.
    CHECK(c->to >= 40'000);
    CHECK(c->to <= 100'000);
    CHECK(rules.minimums.copper_edge_clearance == c->to);
    CHECK(fit.changes.size() == 1);
    // A second fit finds nothing left to relax: the fit only ever lowers, to what the copper has.
    CHECK(drc::fit_rules(io::read_board_file(p.string()).board, rules).changes.empty());
  }
  {
    // Two violations are taken for slips (FitOptions::min_evidence).
    auto rules = io::read_design_rules(q.string());
    const auto fit = drc::fit_rules(io::read_board_file(q.string()).board, rules);
    CHECK(fit.changes.empty());
    CHECK(fit.violations == 2);
    CHECK(rules.minimums.copper_edge_clearance == 500'000);
  }
}

TEST_CASE("rule fit from an earlier layout: its tracks give the minimum and the class width", "[fit]") {
  TempDir d;
  const fs::path bare = d.dir / "bare.kicad_pcb", ref = d.dir / "ref.kicad_pcb";
  std::ofstream(bare) << board(0, false);
  std::ofstream(ref) << board(0, true);
  auto rules = io::read_design_rules(bare.string());
  REQUIRE(rules.minimums.track_width == 200'000);
  REQUIRE(rules.default_class().track_width == 250'000);
  // The board's own pads break nothing.
  CHECK(drc::fit_rules(io::read_board_file(bare.string()).board, rules).changes.empty());
  const auto fit = drc::fit_rules(io::read_board_file(ref.string()).board, rules);
  const auto* m = change(fit, "track_width");
  REQUIRE(m);
  CHECK(m->to == 150'000);
  CHECK(m->evidence == 5);
  const auto* c = change(fit, "class Default track_width");
  REQUIRE(c);
  CHECK(c->from == 250'000);
  CHECK(c->to == 150'000);
  CHECK(rules.default_class().track_width == 150'000);
  for (const auto& x : fit.changes) CHECK(x.to < x.from);
}

// The board of tests/test_causes.cpp: S joins U1.1 and R2.1, and a square of net T on both layers encloses U1.1.
TEST_CASE("chains: a connection closed by lifting one net is depth 1", "[chains]") {
  std::string ring;
  for (const char* layer : {"F.Cu", "B.Cu"})
    for (const char* seg : {"(start 4 9) (end 6 9)", "(start 6 9) (end 6 11)", "(start 6 11) (end 4 11)", "(start 4 11) (end 4 9)"})
      ring += std::string("  (segment ") + seg + " (width 0.25) (layer " + layer + ") (net 2))\n";
  const std::string text = R"((kicad_pcb (version 20171130) (host pcbnew 5.1.6)
  (general (thickness 1.6))
  (layers
    (0 F.Cu signal)
    (31 B.Cu signal)
    (44 Edge.Cuts user)
  )
  (setup (pad_to_mask_clearance 0))
  (net 0 "")
  (net 1 S)
  (net 2 T)
  (module T:U (layer F.Cu) (at 5 10)
    (fp_text reference U1 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Paste F.Mask) (net 1 S)))
  (module T:R (layer F.Cu) (at 25 10)
    (fp_text reference R2 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Paste F.Mask) (net 1 S)))
  (module T:X (layer F.Cu) (at 15 17)
    (fp_text reference X9 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Paste F.Mask) (net 2 T)))
)" + ring + R"(  (gr_line (start 0 0) (end 30 0) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 30 0) (end 30 20) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 30 20) (end 0 20) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 0 20) (end 0 0) (layer Edge.Cuts) (width 0.1))
)
)";
  TempDir d;
  const fs::path p = d.dir / "ring.kicad_pcb";
  std::ofstream(p) << text;
  app::ChainsOptions o;
  o.baseline_work = 300'000;
  o.work = 300'000;
  o.threads = 1;
  const auto j = app::measure_chains(p.string(), o, false);
  INFO(j.dump(1));
  REQUIRE(j["baseline"]["open"] == 1);
  const auto& c = j["connections"][0];
  CHECK(c["net"] == "S");
  CHECK(c["closed"] == true);
  CHECK(c["depth"] == 1);
  CHECK(c["first_blockers"] == 1);
  CHECK(c["first_nets"] == nlohmann::json::array({"T"}));
  CHECK(j["tally"]["closed_joint"] == 1);
  o.threads = 4;
  CHECK(app::measure_chains(p.string(), o, false) == j);

  // Applied (D200): the board is written with the chain on it; routed as it is, nothing is open, and no id repeats.
  o.threads = 1;
  o.apply_out = (d.dir / "applied.kicad_pcb").string();
  const auto ja = app::measure_chains(p.string(), o, false);
  INFO(ja["applied"].dump(1));
  CHECK(ja["applied"]["chains_closed"] == 1);
  CHECK(ja["applied"]["open_before"] == 1);
  CHECK(ja["applied"]["open_after"] == 0);
  REQUIRE(ja["applied"]["written"] == true);
  const auto lb = io::read_board_file(o.apply_out);
  CHECK(passes::open_connections(lb.board, io::read_design_rules(o.apply_out)) == 0);
  o.apply_out.clear();
  const auto after = app::measure_chains((d.dir / "applied.kicad_pcb").string(), o, false);
  CHECK(after["baseline"]["open"] == 0);
}

TEST_CASE("chains --apply: a blocker's own open connection closed by the joint run is reported co_closed", "[chains][co_closed]") {
  // Two walls run edge to edge on both layers: net B's wall at x=8 and net W's wall at x=20. T's pads sit on opposite
  // sides of both walls, so the baseline leaves T open; B's third pad sits east of W's wall, so the baseline leaves
  // that B connection open too. T's chain lifts B and W near its route and the joint run routes all three nets
  // together, so B's re-route also joins its third pad: a real side-effect closure. The apply sweep must mark B's
  // row co_closed (its own chain never runs) and count it in the tally -- the behaviour commit 5c3db9b described as
  // resting on unit evidence when no test exercised co_closed (the T2 item 3 prerequisite).
  std::string walls;
  for (const char* layer : {"F.Cu", "B.Cu"}) {
    walls += std::string("  (segment (start 8 0) (end 8 24) (width 0.25) (layer ") + layer + ") (net 2))\n";
    walls += std::string("  (segment (start 20 0) (end 20 24) (width 0.25) (layer ") + layer + ") (net 3))\n";
  }
  const std::string text = R"((kicad_pcb (version 20171130) (host pcbnew 5.1.6)
  (general (thickness 1.6))
  (layers
    (0 F.Cu signal)
    (31 B.Cu signal)
    (44 Edge.Cuts user)
  )
  (setup (pad_to_mask_clearance 0))
  (net 0 "")
  (net 1 T)
  (net 2 B)
  (net 3 W)
  (module T:P (layer F.Cu) (at 5 6)
    (fp_text reference T1 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Paste F.Mask) (net 1 T)))
  (module T:P (layer F.Cu) (at 35 6)
    (fp_text reference T2 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Paste F.Mask) (net 1 T)))
  (module T:P (layer F.Cu) (at 5 4)
    (fp_text reference B1 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Paste F.Mask) (net 2 B)))
  (module T:P (layer F.Cu) (at 5 20)
    (fp_text reference B2 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Paste F.Mask) (net 2 B)))
  (module T:P (layer F.Cu) (at 35 18)
    (fp_text reference B3 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Paste F.Mask) (net 2 B)))
  (module T:P (layer F.Cu) (at 20 7)
    (fp_text reference W1 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Paste F.Mask) (net 3 W)))
  (module T:P (layer F.Cu) (at 20 17)
    (fp_text reference W2 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Paste F.Mask) (net 3 W)))
  (segment (start 5 4) (end 8 4) (width 0.25) (layer F.Cu) (net 2))
  (segment (start 5 20) (end 8 20) (width 0.25) (layer F.Cu) (net 2))
)" + walls + R"(  (gr_line (start 0 0) (end 40 0) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 40 0) (end 40 24) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 40 24) (end 0 24) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 0 24) (end 0 0) (layer Edge.Cuts) (width 0.1))
)
)";
  TempDir d;
  const fs::path p = d.dir / "walls.kicad_pcb";
  std::ofstream(p) << text;
  app::ChainsOptions o;
  o.baseline_work = 2'000'000;
  o.work = 2'000'000;
  o.threads = 1;
  o.apply_out = (d.dir / "applied.kicad_pcb").string();
  const auto j = app::measure_chains(p.string(), o, false);
  INFO(j.dump(1));
  REQUIRE(j["baseline"]["open"] == 2);
  REQUIRE(j["connections"].size() == 2);
  CHECK(j["tally"]["closed_joint"] == 1);
  CHECK(j["tally"]["co_closed"] == 1);
  for (const auto& c : j["connections"]) {
    if (c["net"] == "T") {
      CHECK(c["closed"] == true);
      CHECK(c["joint"] == true);
      CHECK(!c.contains("co_closed"));
    } else if (c["net"] == "B") {
      CHECK(c["closed"] == true);
      REQUIRE(c.contains("co_closed"));
      CHECK(c["co_closed"] == true);
    } else {
      FAIL_CHECK("unexpected connection row for net " + std::string(c["net"]));
    }
  }
  CHECK(j["applied"]["chains_closed"] == 2);
  CHECK(j["applied"]["open_before"] == 2);
  CHECK(j["applied"]["open_after"] == 0);
  REQUIRE(j["applied"]["written"] == true);
  const auto lb = io::read_board_file(o.apply_out);
  CHECK(passes::open_connections(lb.board, io::read_design_rules(o.apply_out)) == 0);
  o.apply_out.clear();
  const auto after = app::measure_chains((d.dir / "applied.kicad_pcb").string(), o, false);
  CHECK(after["baseline"]["open"] == 0);
}

// A card-edge connector with fingers on both sides, each opening both masks (PCBench fifogfx_c64cart): the back finger of net B lies
// in the front finger's opening and the front finger of net A in the back finger's, so no track of either may leave its own pad.
namespace {
std::string mask_board() {
  const std::string text = R"((kicad_pcb (version 20171130) (host pcbnew 5.1.6)
  (general (thickness 1.6))
  (layers
    (0 F.Cu signal)
    (31 B.Cu signal)
    (44 Edge.Cuts user)
  )
  (setup (pad_to_mask_clearance 0.1))
  (net 0 "")
  (net 1 A)
  (net 2 B)
  (module T:EDGE (layer F.Cu) (at 10 10)
    (fp_text reference P1 (at 0 0) (layer F.SilkS))
    (pad 1 connect rect (at 0 0) (size 1.5 6) (layers *.Mask F.Cu) (net 1 A))
    (pad 2 connect rect (at 0 0) (size 1.5 6) (layers *.Mask B.Cu) (net 2 B)))
  (module T:R (layer F.Cu) (at 22 6)
    (fp_text reference R1 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Paste F.Mask) (net 1 A)))
  (module T:R (layer B.Cu) (at 22 14)
    (fp_text reference R2 (at 0 0) (layer B.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers B.Cu B.Paste B.Mask) (net 2 B)))
  (gr_line (start 0 0) (end 30 0) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 30 0) (end 30 20) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 30 20) (end 0 20) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 0 20) (end 0 0) (layer Edge.Cuts) (width 0.1))
)
)";
  return text;
}
}  // namespace

TEST_CASE("rule fit: a mask opening that already exposes another net's pad does not keep tracks out", "[fit][route]") {
  const std::string text = mask_board();
  TempDir d;
  const fs::path p = d.dir / "edge.kicad_pcb";
  std::ofstream(p) << text;
  auto lb = io::read_board_file(p.string());
  const auto rules = io::read_design_rules(p.string());
  CHECK(route::Obstacles(lb.board, rules).bridged_mask_openings() == 2);
  CHECK(route::Obstacles(lb.board, rules).mask_graphics_over_pads() == 0);
  route::RouterOptions o;
  o.work_budget = 300'000;
  o.gpu_device = -1;
  const auto strict = route::Router(lb.board, rules, o).run();
  CHECK(strict.connections == 2);
  CHECK(strict.routed == 0);
  o.soft_bridged_masks = true;
  const auto fitted = route::Router(lb.board, rules, o).run();
  CHECK(fitted.routed == 2);
}

TEST_CASE("route --finish: the fitted-rules rung routes what the run as given left open, on top of it", "[fit][route][finish]") {
  TempDir d;
  const fs::path p = d.dir / "edge.kicad_pcb", out = d.dir / "out.kicad_pcb";
  std::ofstream(p) << mask_board();
  app::RouteJob job;
  job.in = p.string();
  job.out = out.string();
  job.threads = 2;
  job.variants = 2;
  job.opt.work_budget = 300'000;
  job.opt.gpu_device = -1;
  const auto r = app::run_finish(job, {});
  CHECK(r.result.routed == r.result.connections);
  REQUIRE(r.summary.contains("finish"));
  const auto& f = r.summary["finish"];
  CHECK(f["complete"] == true);
  REQUIRE(f["rungs"].size() == 2);
  CHECK(f["rungs"][0]["open_after"] == 2);
  CHECK(f["rungs"][1]["open_after"] == 0);
  CHECK(f["rungs"][1].contains("fitted_rules"));
  CHECK(fs::exists(out));
  int files = 0;
  for (const auto& e : fs::directory_iterator(d.dir)) files += e.path().string().find(".finish-") != std::string::npos;
  CHECK(files == 0);  // the rungs' boards are gone
  job.out.clear();
  CHECK_THROWS(app::run_finish(job, {}));
}

namespace {
// 30 x 20 mm, two layers. The two GND pads join only through the GND zone's stored fill; an S track
// already on the board crosses the plane, so a refill that keeps its clearance from the track splits
// the fill in two (the geometry of tests/test_refill.cpp's split case, as a board file).
std::string pour_split_board() {
  return R"((kicad_pcb (version 20240108) (generator "pcbnew")
  (general (thickness 1.6))
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user))
  (setup (pad_to_mask_clearance 0))
  (net 0 "") (net 1 "GND") (net 2 "S")
  (footprint "T:P" (layer "F.Cu") (at 5 10) (property "Reference" "R1")
    (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "GND")))
  (footprint "T:P" (layer "F.Cu") (at 25 10) (property "Reference" "R2")
    (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "GND")))
  (gr_rect (start 0 0) (end 30 20) (stroke (width 0.1) (type default)) (fill none) (layer "Edge.Cuts"))
  (zone (net 1) (net_name "GND") (layer "F.Cu") (uuid "a") (hatch edge 0.5) (connect_pads (clearance 0.2))
    (min_thickness 0.25) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))
    (polygon (pts (xy 1 1) (xy 29 1) (xy 29 19) (xy 1 19)))
    (filled_polygon (layer "F.Cu") (pts (xy 1 1) (xy 29 1) (xy 29 19) (xy 1 19))))
  (segment (start 15 0.8) (end 15 19.2) (width 0.3) (layer "F.Cu") (net 2))
))";
}
}  // namespace

TEST_CASE("route --finish guard_walls: a connection that only the refill opens is proved, and the rung is priced by it (issue 99)", "[fit][route][finish][guard]") {
  // With soft zones the run as given counts the GND pair routed through the stored pour; the refill then splits the pour on
  // the S track and the pair is open. The router names no open connection, so the wall proof used to be skipped, and the next
  // keep decision read a price nobody had proved. `ringed`: a closed S track around that pad (R1.1 or R2.1; 0: none) walls it in (no fill
  // fits between them, no via either), so the kept board's price is one walled pin. 3: a wider ring around R1.1 and S copper under it: the
  // refill leaves a piece of the plane inside the ring, which touches the pin and leads nowhere.
  const int ringed = GENERATE(0, 1, 2, 3);
  CAPTURE(ringed);
  TempDir d;
  const fs::path p = d.dir / "pour.kicad_pcb", out = d.dir / "out.kicad_pcb";
  std::string board = pour_split_board();
  if (ringed) {
    const std::string l = ringed == 1 ? "4.1" : ringed == 2 ? "24.1" : "3", r = ringed == 1 ? "5.9" : ringed == 2 ? "25.9" : "7";
    const std::string t = ringed == 3 ? "8" : "9.1", u = ringed == 3 ? "12" : "10.9";
    const std::string seg[4] = {"(start " + l + " " + t + ") (end " + r + " " + t + ")", "(start " + r + " " + t + ") (end " + r + " " + u + ")",
                                "(start " + r + " " + u + ") (end " + l + " " + u + ")", "(start " + l + " " + u + ") (end " + l + " " + t + ")"};
    std::string ring;
    for (const auto& s : seg) ring += "  (segment " + s + " (width 0.3) (layer \"F.Cu\") (net 2))\n";
    if (ringed == 3) ring += "  (segment (start 5 8) (end 5 12) (width 6) (layer \"B.Cu\") (net 2))\n";
    board.insert(board.rfind(')'), ring);
  }
  std::ofstream(p) << board;
  const auto lb = io::read_board_file(p.string());
  REQUIRE(lb.board.zones.size() == 1);
  REQUIRE(lb.board.zones[0].fills.size() == 1);  // the stored fill the rung trusts
  REQUIRE(lb.board.tracks.size() == (ringed == 3 ? 6 : ringed ? 5 : 1));
  auto finish = [&](const fs::path& to, bool guard, std::vector<std::string>* lines) {
    app::RouteJob job;
    job.in = p.string();
    job.out = to.string();
    job.threads = 2;
    job.variants = 1;
    job.opt.work_budget = 300'000;
    job.opt.gpu_device = -1;
    job.opt.soft_zones = true;
    job.refill_repair = false;  // no pass 2: the refill's count stands as the rung's open count
    if (lines) job.log = [lines](const std::string& line) { lines->push_back(line); };
    return app::run_finish(job, {}, false, false, false, guard, /*rip_walls=*/false);
  };
  std::vector<std::string> lines;
  const auto r = finish(out, true, &lines);
  REQUIRE(r.summary.contains("finish"));
  const auto& f = r.summary["finish"];
  INFO(f.dump(1));
  REQUIRE(f["rungs"].size() >= 2);
  CHECK(f["rungs"][0]["open_after"] == (ringed == 3 ? 3 : ringed ? 2 : 1));  // 3: the S copper on the two layers is not joined either
  CHECK(f["rungs"][0]["walled_in"] == (ringed ? 1 : 0));
  REQUIRE(r.summary.contains("why_open"));
  CHECK(r.summary["why_open"]["opened_by_refill"].get<int>() >= 1);  // the pin cut off from the plane
  CHECK(f["guard_unproven"] == 0);  // every price was proved
  REQUIRE(f.contains("walled_in"));
  CHECK(f["walled_in"] == (ringed ? 1 : 0));
  for (const auto& line : lines) CHECK(line.find("guard_unproven") == std::string::npos);
  if (ringed) {
    REQUIRE(r.summary["why_open"]["proved"].size() == 1);
    CHECK(r.summary["why_open"]["proved"][0]["pin"] == (ringed == 2 ? "R2.1" : "R1.1"));
  }
  // Without the guard nothing of this runs, and the board is the same here.
  const fs::path out2 = d.dir / "out2.kicad_pcb";
  const auto r2 = finish(out2, false, nullptr);
  REQUIRE(r2.summary.contains("finish"));
  CHECK(r2.summary["finish"]["open"] == f["open"]);
  CHECK_FALSE(r2.summary["finish"].contains("guard_unproven"));
  std::ifstream a(out, std::ios::binary), b(out2, std::ios::binary);
  CHECK(std::string(std::istreambuf_iterator<char>(a), {}) == std::string(std::istreambuf_iterator<char>(b), {}));
}

TEST_CASE("route --finish guard_walls: a warm start does not hide the connection the refill opened (issue 99)", "[fit][route][finish][guard]") {
  // The list of open connections is a plan, not a route: a warm start that holds the missing route must not take the pair off it.
  TempDir d;
  const fs::path p = d.dir / "pour.kicad_pcb", warm = d.dir / "warm.kicad_pcb";
  std::string board = pour_split_board();
  std::ofstream(p) << board;
  board.insert(board.rfind(')'), R"(  (segment (start 5 10) (end 7 10) (width 0.3) (layer "F.Cu") (net 1))
  (via (at 7 10) (size 0.8) (drill 0.4) (layers "F.Cu" "B.Cu") (net 1))
  (segment (start 7 10) (end 23 10) (width 0.3) (layer "B.Cu") (net 1))
  (via (at 23 10) (size 0.8) (drill 0.4) (layers "F.Cu" "B.Cu") (net 1))
  (segment (start 23 10) (end 25 10) (width 0.3) (layer "F.Cu") (net 1))
)");
  std::ofstream(warm) << board;
  app::RouteJob job;
  job.in = p.string();
  job.out = (d.dir / "out.kicad_pcb").string();
  job.warm_pcb = warm.string();
  job.threads = 1;
  job.variants = 1;
  job.opt.work_budget = 300'000;
  job.opt.gpu_device = -1;
  job.opt.soft_zones = true;
  job.refill_repair = false;
  job.why_open = job.why_open_output = job.why_open_refill = true;
  const auto r = app::run_route_job(job);
  INFO(r.summary.dump(1));
  REQUIRE(r.summary["unconnected_after_refill"].get<int>() > 0);
  REQUIRE(r.summary.contains("why_open"));
  CHECK(r.summary["why_open"]["opened_by_refill"].get<int>() >= 1);
}

// Two long pads of other nets leave a 1 mm gap between them; with the board's 0.4 mm mask expansion their openings leave 0.2 mm of it,
// less than a track. With `through`, a track of net A already runs through the gap (as a designer's layout would have it).
namespace {
std::string mask_gap_board(bool through) {
  std::string text = R"((kicad_pcb (version 20171130) (host pcbnew 5.1.6)
  (general (thickness 1.6))
  (layers
    (0 F.Cu signal)
    (31 B.Cu signal)
    (44 Edge.Cuts user)
  )
  (setup (pad_to_mask_clearance 0.4))
  (net 0 "")
  (net 1 A)
  (net 2 B)
  (net 3 C)
  (module T:P (layer F.Cu) (at 5 10)
    (fp_text reference P1 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net 1 A)))
  (module T:P (layer F.Cu) (at 25 10)
    (fp_text reference P2 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net 1 A)))
  (module T:W (layer F.Cu) (at 15 5)
    (fp_text reference W1 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 9) (layers F.Cu F.Mask) (net 2 B)))
  (module T:W (layer F.Cu) (at 15 15)
    (fp_text reference W2 (at 0 0) (layer F.SilkS))
    (pad 1 smd rect (at 0 0) (size 1 9) (layers F.Cu F.Mask) (net 3 C)))
  (gr_line (start 0 0) (end 30 0) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 30 0) (end 30 20) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 30 20) (end 0 20) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 0 20) (end 0 0) (layer Edge.Cuts) (width 0.1))
)";
  if (through) text += "  (segment (start 5 10) (end 25 10) (width 0.25) (layer F.Cu) (net 1))\n";
  return text + ")\n";
}
}  // namespace

TEST_CASE("rule fit: pad mask openings the reference's tracks run through are counted, and soft they let a track pass", "[fit][route]") {
  TempDir d;
  const fs::path p = d.dir / "gap.kicad_pcb", q = d.dir / "ref.kicad_pcb";
  std::ofstream(p) << mask_gap_board(false);
  std::ofstream(q) << mask_gap_board(true);
  auto lb = io::read_board_file(p.string());
  auto ref = io::read_board_file(q.string());
  const auto rules = io::read_design_rules(p.string());
  CHECK(route::Obstacles(lb.board, rules).mask_openings_over_tracks() == 0);
  CHECK(route::Obstacles(ref.board, rules).mask_openings_over_tracks() == 2);  // the openings of W1 and W2
  route::RouterOptions o;
  o.work_budget = 300'000;
  o.gpu_device = -1;
  o.allow_vias = false;  // the other layer is no way round
  const auto strict = route::Router(lb.board, rules, o).run();
  REQUIRE(strict.connections == 1);
  CHECK(strict.routed == 0);
  o.soft_pad_masks = true;
  CHECK(route::Router(lb.board, rules, o).run().routed == 1);
}
