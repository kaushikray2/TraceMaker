// Escape proof of an open pin (analysis/escape_proof.hpp, doc 20 §2.4): a 0.36 mm pin in a ring of eight 0.7 mm pads of other
// nets, rules 0.12 mm tracks (board minimum 0.05 mm), 0.1 mm clearance. A track needs a gap of its width + 2 x 0.1 mm between two
// ring pads.
//  - pitch 0.8 mm, 0.4 mm vias: gaps of 0.1 mm, no track gets out, and a via keeps 0.3 mm from the ring only inside the pin's pad;
//  - pitch 1.0 mm, 0.8 mm vias: gaps of 0.3 mm, walled in for the class's 0.12 mm track, but a 0.1 mm track gets out (a neck-down),
//    so not enclosed; with the board minimum at 0.12 mm it is;
//  - pitch 1.1 mm: gaps of 0.4 mm, the pin is not walled in at all.
// Modifications Copyright (C) 2026 SiliconBrane Inc.
// Modified 2026 as part of the SiliconBrane fork of TraceMaker:
// added the wall_items proof tests: a pin enclosed by four routed tracks names exactly those tracks; a pin
// enclosed by routed vias or arcs names them too; and a pin whose via escape is blocked by routed copper on
// another layer names that copper (fixed items never appear).
// The modifications are licensed under GPL-3.0-or-later, the same
// terms as the original work. The original copyright notice above
// remains in force for the original portions of this file.

#include <catch2/catch_test_macros.hpp>
#include "core/platform.hpp"

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>

#include "analysis/escape_proof.hpp"
#include "drc/copper.hpp"
#include "io/kicad/board_reader.hpp"
#include "io/kicad/project_reader.hpp"
#include "io/srj/srj.hpp"

using namespace tmk;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

struct Ring {
  model::Board b;
  model::DesignRules rules;
  int pin = -1;
};

Ring make_ring(double pitch, double via = 0.4) {
  json p;
  p["layerCount"] = 2;
  p["minTraceWidth"] = 0.12;
  p["bounds"] = {{"minX", -4.0}, {"maxX", 8.0}, {"minY", -4.0}, {"maxY", 4.0}};
  json obstacles = json::array(), connections = json::array();
  auto pad = [&](const std::string& id, double x, double y, double size) {
    obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", x}, {"y", y}}}, {"width", size}, {"height", size},
                         {"connectedTo", {id}}, {"obstacleId", "pad_" + id}, {"componentId", "c"}});
  };
  auto conn = [&](const std::string& name, const std::string& a, double ax, double ay, const std::string& b, double bx, double by) {
    connections.push_back({{"name", name},
                           {"pointsToConnect",
                            {{{"x", ax}, {"y", ay}, {"layer", "top"}, {"pointId", a}}, {{"x", bx}, {"y", by}, {"layer", "top"}, {"pointId", b}}}},
                           {"rootConnectionName", name}});
  };
  pad("pin", 0, 0, 0.36);
  pad("far", 6, 0, 0.36);
  conn("c_pin", "pin", 0, 0, "far", 6, 0);
  int k = 0;
  for (int dy = -1; dy <= 1; ++dy)
    for (int dx = -1; dx <= 1; ++dx) {
      if (dx == 0 && dy == 0) continue;
      const std::string id = "r" + std::to_string(k), fid = "f" + std::to_string(k);
      pad(id, dx * pitch, dy * pitch, 0.7);
      pad(fid, 6.5, -3 + 0.6 * k, 0.3);
      conn("c" + std::to_string(k), id, dx * pitch, dy * pitch, fid, 6.5, -3 + 0.6 * k);
      ++k;
    }
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  const auto files = io::srj_to_kicad(io::read_srj(p.dump()));
  const fs::path dir = fs::temp_directory_path() / ("tm_escape_proof_" + std::to_string(tmk::platform::current_pid()));
  fs::create_directories(dir);
  std::ofstream(dir / "b.kicad_pcb") << files.pcb;
  std::ofstream(dir / "b.kicad_pro") << files.pro;
  if (!files.dru.empty()) std::ofstream(dir / "b.kicad_dru") << files.dru;
  Ring r;
  r.b = io::read_board_file((dir / "b.kicad_pcb").string()).board;
  r.rules = io::read_design_rules((dir / "b.kicad_pcb").string());
  fs::remove_all(dir);
  for (auto& cl : r.rules.classes) cl.clearance = mm_to_nm(0.1), cl.track_width = mm_to_nm(0.12), cl.via_diameter = mm_to_nm(via), cl.via_drill = mm_to_nm(0.2);
  r.rules.minimums.clearance = mm_to_nm(0.1);
  r.rules.minimums.track_width = mm_to_nm(0.05);
  r.rules.minimums.via_diameter = mm_to_nm(via);
  for (std::size_t i = 0; i < r.b.pads.size(); ++i)
    if (r.b.pads[i].pos.x == 0 && r.b.pads[i].pos.y == 0) r.pin = static_cast<int>(i);
  REQUIRE(r.pin >= 0);
  return r;
}

}  // namespace

TEST_CASE("escape proof: a pin walled in by a tight ring, a via only in its pad", "[escape_proof]") {
  const Ring r = make_ring(0.8);
  const auto e = analysis::EscapeAnalyser(r.b, r.rules).run(r.pin);
  REQUIRE(e.analysed);
  CHECK(e.enclosed);
  CHECK(e.layers_enclosed == std::vector<int>{0});
  CHECK(e.neck_width == 0);
  CHECK(e.via_in_pad_fits);
  CHECK(e.walls.size() >= 4);  // the four nearest bound the space; the diagonal ones may lie behind their keep-outs
  CHECK(e.text.find("cannot be connected as placed") != std::string::npos);
  // With vias allowed in the pad, it is no longer enclosed.
  analysis::EscapeOptions vip;
  vip.via_in_pad = true;
  CHECK_FALSE(analysis::EscapeAnalyser(r.b, r.rules, vip).run(r.pin).enclosed);
}

TEST_CASE("escape proof: a round or oval pad is a pad too: a via in it needs --via-in-pad", "[escape_proof]") {
  for (const auto shape : {model::PadShape::Circle, model::PadShape::Oval}) {
    Ring r = make_ring(0.8);
    auto& p = r.b.pads[static_cast<std::size_t>(r.pin)];
    p.shape = shape;
    p.size_x = p.size_y = mm_to_nm(0.52);  // covers every place where the via fits
    if (shape == model::PadShape::Oval) p.size_x += mm_to_nm(0.1);
    const auto e = analysis::EscapeAnalyser(r.b, r.rules).run(r.pin);
    CHECK(e.enclosed);
    CHECK(e.via_in_pad_fits);
  }
}

TEST_CASE("escape proof: a piece of fill cut off with the pin is no way out", "[escape_proof]") {
  // What a refill leaves inside a closed ring: a piece of the net's own plane around the pin, joined to nothing else.
  const Ring bare = make_ring(0.8);
  auto with_fill = [&](double half) {
    Ring r = bare;
    model::Zone z;
    z.net = r.b.pads[static_cast<std::size_t>(r.pin)].net;
    z.copper = model::layer_bit(0);
    z.layers = {r.b.copper_name(0)};
    const Coord h = mm_to_nm(half);
    z.outline = {{{-h, -h}, {h, -h}, {h, h}, {-h, h}}};
    z.fills = {{0, z.outline[0]}};
    r.b.zones.push_back(z);
    return r;
  };
  const Ring r = with_fill(0.33);  // 0.12 mm from the ring's pads
  CHECK(analysis::EscapeAnalyser(r.b, r.rules).run(r.pin).enclosed);
  // The same piece joined to other copper of the net: a goal as before.
  Ring tied = r;
  model::Track t;
  t.a = {mm_to_nm(0.3), 0};
  t.b = {mm_to_nm(0.3), mm_to_nm(0.1)};
  t.width = mm_to_nm(0.05);
  t.layer = 0;
  t.net = r.b.zones.back().net;
  tied.b.tracks.push_back(t);
  CHECK_FALSE(analysis::EscapeAnalyser(tied.b, tied.rules).run(tied.pin).enclosed);
  // A plane that leaves the window around the pin is a way out.
  const Ring wide = with_fill(3.0);
  CHECK_FALSE(analysis::EscapeAnalyser(wide.b, wide.rules).run(wide.pin).enclosed);
}

TEST_CASE("escape proof: a neck-down gets out of a ring with 0.3 mm gaps", "[escape_proof]") {
  Ring r = make_ring(1.0, 0.8);
  const auto e = analysis::EscapeAnalyser(r.b, r.rules).run(r.pin);
  CHECK_FALSE(e.enclosed);
  CHECK(e.layers_enclosed == std::vector<int>{0});
  CHECK(e.neck_width >= mm_to_nm(0.095));
  CHECK(e.neck_width <= mm_to_nm(0.115));  // 0.1 mm exactly, plus the grid's slack
  CHECK(e.text.find("neck-down") != std::string::npos);
  r.rules.minimums.track_width = mm_to_nm(0.12);  // no narrower track allowed: now a proof
  const auto p = analysis::EscapeAnalyser(r.b, r.rules).run(r.pin);
  CHECK(p.enclosed);
  CHECK(p.via_in_pad_fits);  // a 0.8 mm via keeps 0.5 mm from the ring (edge at 0.65 mm) only within 0.15 mm of the centre: in the pad
}

TEST_CASE("escape proof: a ring with 0.4 mm gaps does not enclose the pin", "[escape_proof]") {
  const Ring r = make_ring(1.1);
  const auto e = analysis::EscapeAnalyser(r.b, r.rules).run(r.pin);
  CHECK(e.analysed);
  CHECK_FALSE(e.enclosed);
  CHECK_FALSE(e.soft_only);
}

TEST_CASE("escape proof: a pin walled in by routed tracks names the tracks", "[escape_proof]") {
  Ring r = make_ring(1.1);  // the pad ring alone leaves 0.4 mm gaps: the pin is not enclosed by pads
  REQUIRE_FALSE(analysis::EscapeAnalyser(r.b, r.rules).run(r.pin).enclosed);
  const int pin_net = static_cast<int>(r.b.pads[static_cast<std::size_t>(r.pin)].net);
  int other = -1;
  for (const auto& pd : r.b.pads)
    if (static_cast<int>(pd.net) != pin_net && pd.net != 0) { other = static_cast<int>(pd.net); break; }
  REQUIRE(other > 0);
  // A closed square of tracks of another net around the pin: the only walls are routed copper.
  const Coord h = mm_to_nm(0.45), w = mm_to_nm(0.3);
  auto seg = [&](Coord x0, Coord y0, Coord x1, Coord y1) {
    model::Track t;
    t.a = {x0, y0};
    t.b = {x1, y1};
    t.width = w;
    t.layer = 0;
    t.net = static_cast<model::NetId>(other);
    r.b.tracks.push_back(t);
  };
  seg(-h, -h, h, -h);
  seg(h, -h, h, h);
  seg(h, h, -h, h);
  seg(-h, h, -h, -h);
  const auto e = analysis::EscapeAnalyser(r.b, r.rules).run(r.pin);
  REQUIRE(e.enclosed);
  REQUIRE(e.wall_items.size() == 4);
  for (int i = 0; i < 4; ++i) {
    CHECK(e.wall_items[static_cast<std::size_t>(i)].kind == static_cast<int>(drc::ItemKind::Track));
    CHECK(e.wall_items[static_cast<std::size_t>(i)].index == i);
    CHECK(e.wall_items[static_cast<std::size_t>(i)].net == other);
  }
}

TEST_CASE("escape proof: a pin walled in by routed vias names the vias", "[escape_proof]") {
  Ring r = make_ring(1.1);  // the pad ring alone does not enclose the pin
  REQUIRE_FALSE(analysis::EscapeAnalyser(r.b, r.rules).run(r.pin).enclosed);
  const int pin_net = static_cast<int>(r.b.pads[static_cast<std::size_t>(r.pin)].net);
  int other = -1;
  for (const auto& pd : r.b.pads)
    if (static_cast<int>(pd.net) != pin_net && pd.net != 0) { other = static_cast<int>(pd.net); break; }
  REQUIRE(other > 0);
  // Four routed vias on the axes around the pin: too close together for a track between them, and the pin's own
  // via fits only inside its pad.
  const Coord d = mm_to_nm(0.48);
  const Coord zero = 0;
  for (const auto& xy : {std::pair{d, zero}, std::pair{-d, zero}, std::pair{zero, d}, std::pair{zero, -d}}) {
    model::Via v;
    v.pos = {xy.first, xy.second};
    v.size = mm_to_nm(0.5);
    v.drill = mm_to_nm(0.25);
    v.layer_top = 0;
    v.layer_bottom = 1;
    v.net = static_cast<model::NetId>(other);
    r.b.vias.push_back(v);
  }
  const auto e = analysis::EscapeAnalyser(r.b, r.rules).run(r.pin);
  REQUIRE(e.enclosed);
  REQUIRE(e.wall_items.size() == 4);
  for (int i = 0; i < 4; ++i) {
    CHECK(e.wall_items[static_cast<std::size_t>(i)].kind == static_cast<int>(drc::ItemKind::Via));
    CHECK(e.wall_items[static_cast<std::size_t>(i)].index == i);
    CHECK(e.wall_items[static_cast<std::size_t>(i)].net == other);
  }
}

TEST_CASE("escape proof: a pin walled in by routed arcs names the arcs", "[escape_proof]") {
  Ring r = make_ring(1.1);
  REQUIRE_FALSE(analysis::EscapeAnalyser(r.b, r.rules).run(r.pin).enclosed);
  const int pin_net = static_cast<int>(r.b.pads[static_cast<std::size_t>(r.pin)].net);
  int other = -1;
  for (const auto& pd : r.b.pads)
    if (static_cast<int>(pd.net) != pin_net && pd.net != 0) { other = static_cast<int>(pd.net); break; }
  REQUIRE(other > 0);
  // Two routed half-circle arcs of another net close the ring around the pin.
  const Coord rad = mm_to_nm(0.5), zero = 0;
  auto arc = [&](model::Point a, model::Point mid, model::Point b) {
    model::ArcTrack t;
    t.a = a;
    t.mid = mid;
    t.b = b;
    t.width = mm_to_nm(0.3);
    t.layer = 0;
    t.net = static_cast<model::NetId>(other);
    r.b.arcs.push_back(t);
  };
  arc({-rad, zero}, {zero, -rad}, {rad, zero});
  arc({rad, zero}, {zero, rad}, {-rad, zero});
  const auto e = analysis::EscapeAnalyser(r.b, r.rules).run(r.pin);
  REQUIRE(e.enclosed);
  REQUIRE(e.wall_items.size() == 2);
  for (int i = 0; i < 2; ++i) {
    CHECK(e.wall_items[static_cast<std::size_t>(i)].kind == static_cast<int>(drc::ItemKind::Arc));
    CHECK(e.wall_items[static_cast<std::size_t>(i)].index == i);
    CHECK(e.wall_items[static_cast<std::size_t>(i)].net == other);
  }
}

TEST_CASE("escape proof: a via escape blocked by routed copper on another layer names it", "[escape_proof]") {
  Ring r = make_ring(1.1);  // 0.4 mm gaps, 0.4 mm vias: a via fits beside the pin on the top layer
  // No track gets out: the class track needs 0.25 + 2 x 0.1 mm in a 0.4 mm gap, and the board minimum is the
  // same, so no neck-down exists either. What keeps the pin open is its via escape.
  for (auto& cl : r.rules.classes) cl.track_width = mm_to_nm(0.25);
  r.rules.minimums.track_width = mm_to_nm(0.25);
  REQUIRE_FALSE(analysis::EscapeAnalyser(r.b, r.rules).run(r.pin).enclosed);  // the via escape is open
  const int pin_net = static_cast<int>(r.b.pads[static_cast<std::size_t>(r.pin)].net);
  int other = -1;
  for (const auto& pd : r.b.pads)
    if (static_cast<int>(pd.net) != pin_net && pd.net != 0) { other = static_cast<int>(pd.net); break; }
  REQUIRE(other > 0);
  // One routed track on the bottom layer under the pin: every via cell beside the pin sits over it.
  model::Track t;
  t.a = {-mm_to_nm(1.0), 0};
  t.b = {mm_to_nm(1.0), 0};
  t.width = mm_to_nm(1.2);
  t.layer = 1;
  t.net = static_cast<model::NetId>(other);
  r.b.tracks.push_back(t);
  const auto e = analysis::EscapeAnalyser(r.b, r.rules).run(r.pin);
  REQUIRE(e.enclosed);
  // Exactly the bottom track is named: the ring pads are fixed copper and never appear in wall_items.
  REQUIRE(e.wall_items.size() == 1);
  CHECK(e.wall_items[0].kind == static_cast<int>(drc::ItemKind::Track));
  CHECK(e.wall_items[0].index == 0);
  CHECK(e.wall_items[0].net == other);
}

TEST_CASE("escape proof: a routed via blocker under fixed copper is not named", "[escape_proof]") {
  Ring r = make_ring(1.1);  // as the cross-layer case: the via escape is what keeps the pin open
  for (auto& cl : r.rules.classes) cl.track_width = mm_to_nm(0.25);
  r.rules.minimums.track_width = mm_to_nm(0.25);
  const int pin_net = static_cast<int>(r.b.pads[static_cast<std::size_t>(r.pin)].net);
  int other = -1;
  for (const auto& pd : r.b.pads)
    if (static_cast<int>(pd.net) != pin_net && pd.net != 0) { other = static_cast<int>(pd.net); break; }
  REQUIRE(other > 0);
  // The same bottom track as the cross-layer case: on its own it is the via's sole blocker and is named.
  model::Track t;
  t.a = {-mm_to_nm(1.0), 0};
  t.b = {mm_to_nm(1.0), 0};
  t.width = mm_to_nm(1.2);
  t.layer = 1;
  t.net = static_cast<model::NetId>(other);
  r.b.tracks.push_back(t);
  // Plus a large fixed pad of the same other net over the pin on the top layer: every via cell beside the pin
  // is now fixed-blocked on the top layer, so ripping the bottom track could never place the via (issue 45).
  model::Pad big = r.b.pads[static_cast<std::size_t>(r.pin)];
  big.pos = {0, 0};
  big.size_x = mm_to_nm(2.4);
  big.size_y = mm_to_nm(2.4);
  big.copper = model::layer_bit(0);
  big.net = static_cast<model::NetId>(other);
  big.drill_x = 0;
  big.drill_y = 0;
  r.b.pads.push_back(big);
  const auto e = analysis::EscapeAnalyser(r.b, r.rules).run(r.pin);
  REQUIRE(e.enclosed);
  CHECK(e.wall_items.empty());
}
