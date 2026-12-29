// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
// Closing the last gaps (doc 05 §88): ways with no room to spare are found and drawn legally, a way that misses by a few um is made
// by moving unlocked copper, and nothing is changed otherwise.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <string>

#include <filesystem>
#include <unistd.h>

#include "drc/drc.hpp"
#include "io/kicad/board_reader.hpp"
#include "passes/close_gaps.hpp"

using namespace tmk;

namespace {

// 12 x 10 mm, one or two copper layers of use. Net S: two pads on F.Cu, 8 mm apart. Two tracks of A and B run between them from
// edge to edge except for a corridor along y = 5, `half` mm from the corridor's axis to the centre of each track. `lock` locks them.
std::string corridor(double upper, double lower, bool lock) {
  char b[4096];
  const char* lk = lock ? " (locked yes)" : "";
  std::snprintf(b, sizeof b, R"((kicad_pcb (version 20241229) (generator "pcbnew")
  (general (thickness 1.6))
  (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))
  (setup (pad_to_mask_clearance 0))
  (net 0 "") (net 1 "S") (net 2 "A") (net 3 "B")
  (footprint "T:P" (layer "F.Cu") (at 2 5) (property "Reference" "U1" (at 0 0) (layer "F.SilkS"))
    (pad "1" smd rect (at 0 0) (size 0.5 0.2) (layers "F.Cu") (net 1 "S")))
  (footprint "T:P" (layer "F.Cu") (at 10 5) (property "Reference" "U2" (at 0 0) (layer "F.SilkS"))
    (pad "1" smd rect (at 0 0) (size 0.5 0.2) (layers "F.Cu") (net 1 "S")))
  (footprint "T:P" (layer "F.Cu") (at 4 %.4f) (pad "1" smd rect (at 0 0) (size 0.2 0.2) (layers "F.Cu") (net 2 "A")))
  (footprint "T:P" (layer "F.Cu") (at 4 %.4f) (pad "1" smd rect (at 0 0) (size 0.2 0.2) (layers "F.Cu") (net 3 "B")))
  (segment (start 4 %.4f) (end 8 %.4f)%s (width 0.2) (layer "F.Cu") (net 2) (uuid "00000000-0000-0000-0000-000000000001"))
  (segment (start 4 %.4f) (end 4 %.4f)%s (width 0.2) (layer "F.Cu") (net 2) (uuid "00000000-0000-0000-0000-000000000006"))
  (segment (start 4 %.4f) (end 4 %.4f)%s (width 0.2) (layer "F.Cu") (net 3) (uuid "00000000-0000-0000-0000-000000000007"))
  (segment (start 8 %.4f) (end 8 0.7)%s (width 0.2) (layer "F.Cu") (net 2) (uuid "00000000-0000-0000-0000-000000000002"))
  (segment (start 4 %.4f) (end 8 %.4f)%s (width 0.2) (layer "F.Cu") (net 3) (uuid "00000000-0000-0000-0000-000000000003"))
  (segment (start 8 %.4f) (end 8 9.3)%s (width 0.2) (layer "F.Cu") (net 3) (uuid "00000000-0000-0000-0000-000000000004"))
  (zone (net 0) (net_name "") (layers "B.Cu") (uuid "00000000-0000-0000-0000-000000000005") (hatch edge 0.5)
    (connect_pads (clearance 0)) (min_thickness 0.25)
    (keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour allowed) (footprints allowed))
    (fill (thermal_gap 0.5) (thermal_bridge_width 0.5)) (polygon (pts (xy 0 0) (xy 12 0) (xy 12 10) (xy 0 10))))
  (gr_rect (start 0 0) (end 12 10) (stroke (width 0.05) (type solid)) (fill no) (layer "Edge.Cuts"))
))",
                4 - upper, 6 + lower, 5 - upper, 5 - upper, lk, 4 - upper, 5 - upper, lk, 6 + lower, 5 + lower, lk, 5 - upper, lk, 5 + lower, 5 + lower, lk, 5 + lower, lk);
  return b;
}

struct Case {
  model::Board board;
  model::DesignRules rules;
};
Case load(const std::string& text) {
  const auto p = std::filesystem::temp_directory_path() / ("tm_close_" + std::to_string(::getpid()) + ".kicad_pcb");
  std::ofstream(p) << text;
  Case c;
  c.board = io::read_board_file(p.string()).board;
  std::filesystem::remove(p);
  model::NetClass nc;
  nc.name = "Default";
  nc.clearance = 200'000;
  nc.track_width = 200'000;
  nc.via_diameter = 600'000;
  nc.via_drill = 300'000;
  c.rules.classes = {nc};
  c.rules.minimums.clearance = 0;
  c.rules.minimums.track_width = 200'000;
  c.rules.minimums.copper_edge_clearance = 300'000;
  return c;
}
model::Board apply(const model::Board& b, const passes::CloseGapsResult& r) {
  model::Board o = b;
  for (auto it = r.gone_tracks.rbegin(); it != r.gone_tracks.rend(); ++it) o.tracks.erase(o.tracks.begin() + *it);
  for (auto it = r.gone_vias.rbegin(); it != r.gone_vias.rend(); ++it) o.vias.erase(o.vias.begin() + *it);
  o.tracks.insert(o.tracks.end(), r.tracks.begin(), r.tracks.end());
  o.vias.insert(o.vias.end(), r.vias.begin(), r.vias.end());
  return o;
}
int faults(const model::Board& b, const model::DesignRules& r) {
  drc::DrcOptions o;
  o.dangling = false;
  return static_cast<int>(drc::run_drc(b, r, o).violations.size());
}

}  // namespace

TEST_CASE("close gaps: a corridor with no room to spare is used", "[passes][close-gaps]") {
  const auto c = load(corridor(0.4, 0.4, true));  // 0.8 mm between the tracks' centres: width + 2 clearances + width, exactly
  REQUIRE(faults(c.board, c.rules) == 0);
  const auto r = passes::close_gaps(c.board, c.rules);
  REQUIRE(r.open_before == 1);
  CHECK(r.open_after == 0);
  CHECK(r.gone_tracks.empty());
  CHECK(r.vias.empty());
  CHECK(faults(apply(c.board, r), c.rules) == 0);
  const auto again = passes::close_gaps(c.board, c.rules);  // deterministic
  REQUIRE(again.tracks.size() == r.tracks.size());
  for (std::size_t i = 0; i < r.tracks.size(); ++i) CHECK((r.tracks[i].a == again.tracks[i].a && r.tracks[i].b == again.tracks[i].b));
}

TEST_CASE("close gaps: a way that misses by a few um moves unlocked copper, never locked copper", "[passes][close-gaps]") {
  const auto open = load(corridor(0.395, 0.395, false));  // 10 um short in all
  const auto r = passes::close_gaps(open.board, open.rules);
  CHECK(r.open_after == 0);
  REQUIRE(r.steps.size() == 1);
  CHECK(r.steps[0].nudged);
  CHECK(r.steps[0].max_move_mm < 0.06);
  CHECK(faults(apply(open.board, r), open.rules) == 0);

  passes::CloseGapsOptions legal_only;
  legal_only.slack = 0;
  CHECK_FALSE(passes::close_gaps(open.board, open.rules, legal_only).changed());

  const auto locked = load(corridor(0.395, 0.395, true));
  const auto l = passes::close_gaps(locked.board, locked.rules);
  CHECK(l.open_after == 1);
  CHECK_FALSE(l.changed());
}

TEST_CASE("close gaps: a gap far too narrow and a complete board stay as they are", "[passes][close-gaps]") {
  const auto narrow = load(corridor(0.25, 0.25, false));  // 0.15 mm short on each side
  const auto n = passes::close_gaps(narrow.board, narrow.rules);
  REQUIRE(n.steps.size() == 1);
  CHECK(n.steps[0].why == "no way");
  CHECK_FALSE(n.changed());

  auto done = load(corridor(0.4, 0.4, true));
  const auto r = passes::close_gaps(done.board, done.rules);
  const auto full = apply(done.board, r);
  const auto again = passes::close_gaps(full, done.rules);
  CHECK(again.open_before == 0);
  CHECK_FALSE(again.changed());
}
