// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
//
// This file is part of TraceMaker (SiliconBrane fork).
// Faults found by the review of 2027-01-02 (bench/records/review-fixes-2027-01-02.md), one test each.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <nlohmann/json.hpp>
#include <string>
#include <tuple>

#include "core/platform.hpp"

#include <filesystem>
#include <fstream>

#include "drc/drc.hpp"
#include "drc/refill.hpp"
#include "drc/rule_engine.hpp"
#include "geom/clip.hpp"
#include "io/kicad/board_reader.hpp"
#include "io/kicad/project_reader.hpp"
#include "io/srj/srj.hpp"
#include "passes/layout_fixes.hpp"
#include "route/obstacles.hpp"
#include "route/router.hpp"

using namespace tmk;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

model::Board two_layers(double w_mm, double h_mm) {
  model::Board b;
  b.layers = {{0, "F.Cu", "F.Cu", "signal", "", 0}, {31, "B.Cu", "B.Cu", "signal", "", 1}};
  b.copper = {0, 1};
  b.nets = {{0, ""}};
  const Coord w = mm_to_nm(w_mm), h = mm_to_nm(h_mm);
  const model::Point c[4] = {{0, 0}, {w, 0}, {w, h}, {0, h}};
  for (int i = 0; i < 4; ++i) {
    model::Graphic g;
    g.kind = model::Graphic::Kind::Line;
    g.layer = "Edge.Cuts";
    g.a = c[i];
    g.b = c[(i + 1) % 4];
    g.width = mm_to_nm(0.1);
    b.graphics.push_back(g);
  }
  return b;
}

model::NetId net(model::Board& b, const std::string& name) {
  const auto id = static_cast<model::NetId>(b.nets.size());
  b.nets.push_back({id, name});
  b.net_index[name] = id;
  return id;
}

void pad(model::Board& b, const std::string& ref, const std::string& num, double x, double y, double sx, double sy, model::NetId n, double angle = 0) {
  int fi = -1;
  for (std::size_t i = 0; i < b.footprints.size(); ++i)
    if (b.footprints[i].reference == ref) fi = static_cast<int>(i);
  if (fi < 0) {
    fi = static_cast<int>(b.footprints.size());
    model::Footprint fp;
    fp.reference = ref;
    fp.lib_id = "T:" + ref;
    fp.pos = {mm_to_nm(x), mm_to_nm(y)};
    b.footprints.push_back(std::move(fp));
  }
  model::Pad p;
  p.footprint = fi;
  p.number = num;
  p.type = model::PadType::Smd;
  p.shape = model::PadShape::Rect;
  p.pos = {mm_to_nm(x), mm_to_nm(y)};
  p.size_x = mm_to_nm(sx);
  p.size_y = mm_to_nm(sy);
  p.angle = angle;
  p.copper = model::layer_bit(0);
  p.layers = {"F.Cu"};
  p.net = n;
  b.footprints[static_cast<std::size_t>(fi)].pads.push_back(static_cast<int>(b.pads.size()));
  b.pads.push_back(p);
}

model::DesignRules rules_of(double clearance, double pair_gap = 0) {
  model::DesignRules r;
  r.minimums.clearance = mm_to_nm(0.05);
  r.minimums.track_width = mm_to_nm(0.1);
  r.minimums.via_diameter = mm_to_nm(0.5);
  r.minimums.through_hole_diameter = mm_to_nm(0.25);
  r.minimums.copper_edge_clearance = mm_to_nm(0.1);
  model::NetClass d;
  d.name = "Default";
  d.clearance = mm_to_nm(clearance);
  d.track_width = mm_to_nm(0.2);
  d.via_diameter = mm_to_nm(0.6);
  d.via_drill = mm_to_nm(0.3);
  if (pair_gap > 0) d.diff_pair_gap = mm_to_nm(pair_gap);
  r.classes = {d};
  return r;
}

// A 5 x 5 ball array whose balls but the centre one each go to a pad on a ring around it (the problem of test_txn.cpp).
std::pair<model::Board, model::DesignRules> breakout() {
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
  for (int n = 0; n < 25; ++n) {
    if (n == 12) continue;
    const double x = 0.8 * (n % 5 - 2), y = 0.8 * (n / 5 - 2);
    const std::string id = "b" + std::to_string(n), tp = "t" + std::to_string(n), name = "c" + std::to_string(n);
    const auto [tx, ty] = ring[static_cast<std::size_t>((n * 5) % 24)];
    obstacles.push_back({{"type", "rect"}, {"layers", {"bottom"}}, {"center", {{"x", x}, {"y", y}}}, {"width", 0.36}, {"height", 0.36},
                         {"connectedTo", {id}}, {"obstacleId", "pad_" + id}, {"componentId", "bga"}});
    obstacles.push_back({{"type", "rect"}, {"layers", {"top"}}, {"center", {{"x", tx}, {"y", ty}}}, {"width", 0.6}, {"height", 0.5},
                         {"connectedTo", {tp}}, {"obstacleId", "pad_" + tp}, {"componentId", "T" + std::to_string(n)}});
    connections.push_back({{"name", name},
                           {"pointsToConnect",
                            {{{"x", x}, {"y", y}, {"layer", "bottom"}, {"pointId", id}}, {{"x", tx}, {"y", ty}, {"layer", "top"}, {"pointId", tp}}}},
                           {"rootConnectionName", name}});
  }
  p["obstacles"] = obstacles;
  p["connections"] = connections;
  const auto files = io::srj_to_kicad(io::read_srj(p.dump()));
  const fs::path dir = fs::temp_directory_path() / ("tm_review_" + std::to_string(tmk::platform::current_pid()));
  fs::create_directories(dir);
  std::ofstream(dir / "b.kicad_pcb") << files.pcb;
  std::ofstream(dir / "b.kicad_pro") << files.pro;
  if (!files.dru.empty()) std::ofstream(dir / "b.kicad_dru") << files.dru;
  std::pair<model::Board, model::DesignRules> r{io::read_board_file((dir / "b.kicad_pcb").string()).board, io::read_design_rules((dir / "b.kicad_pcb").string())};
  fs::remove_all(dir);
  return r;
}

}  // namespace

TEST_CASE("clean-up under relaxed rules keeps trades whose new copper has a via", "[review][route]") {
  // The clean-up of a relaxed round checks each trade in a mirror of the board under the board's own rules. The new copper used to be
  // in the mirror already when it was checked, so every via met its own hole and was refused. Rules relaxed by 1 nm must give the
  // trades the board's own rules give.
  const auto [b, rules] = breakout();
  model::DesignRules loose = rules;
  for (auto& c : loose.classes) c.clearance -= 1;
  loose.minimums.clearance -= 1;
  int trades = 0;
  for (const int seed : {1, 2, 3}) {
    CAPTURE(seed);
    route::RouterOptions o;
    o.work_budget = 4'000'000;
    o.time_limit_s = 3600;
    o.gpu_device = -1;
    o.cleanup_work = 4'000'000;
    o.seed = static_cast<decltype(o.seed)>(seed);
    const auto plain = route::Router(b, loose, o).run();
    o.strict_rules = &rules;
    const auto strict = route::Router(b, loose, o).run();
    CHECK(strict.routed == plain.routed);
    CHECK(strict.vias.size() == plain.vias.size());
    CHECK(strict.optimized == plain.optimized);
    trades += plain.optimized;
  }
  CHECK(trades > 0);
}

TEST_CASE("open vias: two mask openings are kept apart wherever the vias lie", "[review][route]") {
  // Vias without a tent open the mask by 0.15 mm each: 0.301 mm between two of them, more than the 0.1 mm clearance. The search box
  // only took the clearance, so a via in the next grid cell was not seen.
  auto b = two_layers(20, 20);
  const auto a = net(b, "A"), c = net(b, "B");
  const auto rules = rules_of(0.1);
  for (const bool routed : {false, true})
    for (int i = 0; i < 40; ++i) {
      CAPTURE(routed, i);
      const Coord x = mm_to_nm(8.0) + i * mm_to_nm(0.05);
      model::Board w = b;
      model::Via v;
      v.pos = {x, mm_to_nm(10)};
      v.size = mm_to_nm(0.6);
      v.drill = mm_to_nm(0.3);
      v.layer_top = 0;
      v.layer_bottom = 1;
      v.net = a;
      if (!routed) w.vias.push_back(v);
      route::Obstacles obs(w, rules);
      obs.set_via_mask(mm_to_nm(0.15));
      if (routed) {
        w.vias.push_back(v);
        obs.add_via(0, 7);
      }
      const Coord d = mm_to_nm(0.6), dr = mm_to_nm(0.3);
      const model::Point near{x + mm_to_nm(0.85), mm_to_nm(10)}, off{x + mm_to_nm(0.95), mm_to_nm(10)};  // 0.25 and 0.35 mm of gap
      CHECK(obs.via_state(near, d, dr, c, 0, false) == 2);
      CHECK(obs.via_state(off, d, dr, c, 0, false) == 0);
      if (routed) {
        CHECK(obs.routed_via_state(geom::Shape::point(near, d / 2), 3, c, false, dr / 2) == 2);
        CHECK(obs.routed_state(geom::Shape::point(near, d / 2), 0, c, drc::ItemKind::Via, false, nullptr) == 2);
      } else {
        CHECK(obs.fixed_via_code(near, d, dr, 0, c) != route::Obstacles::kFree);
        CHECK(obs.fixed_code(near, 0, d / 2, 0, c, true) != route::Obstacles::kFree);
        CHECK(obs.fixed_via_code(off, d, dr, 0, c) == route::Obstacles::kFree);
      }
    }
}

TEST_CASE("a pair half's closer gap is not lent to the other nets of its class", "[review][route]") {
  // D+ may pass D-'s copper at 0.1 mm, every other net keeps 0.3 mm. The map of free points is shared by the nets of a class and was
  // filled for the net that asked first: after D+ the other nets saw points as free that are not free for them. Such a route is
  // refused in the end by the exact check, after the search was spent on it.
  auto b = two_layers(20, 12);
  const auto dp = net(b, "D+"), dn = net(b, "D-"), s = net(b, "S");
  pad(b, "J1", "1", 10, 6, 0.6, 0.6, dn);
  const auto rules = rules_of(0.3, 0.1), even = rules_of(0.3, 0.3);
  const drc::RuleEngine re(b, rules);
  // The same point, the same class, two answers: no common map.
  const route::Obstacles obs(b, rules);
  const model::Point beside{mm_to_nm(10.6), mm_to_nm(6)};  // 0.2 mm from the pad for a track of 0.2 mm
  const Coord half = mm_to_nm(0.1);
  CHECK(obs.fixed_code(beside, 0, half, 0, dp) == route::Obstacles::kFree);
  CHECK(obs.fixed_code(beside, 0, half, 0, s) == dn);
  CHECK(re.pair_closer(dp));
  CHECK(re.pair_closer(dn));
  CHECK_FALSE(re.pair_closer(s));
  CHECK_FALSE(drc::RuleEngine(b, even).pair_closer(dp));  // no closer than the class: the map may be shared as before
}

TEST_CASE("thermal vias of a turned pad lie in the pad", "[review][passes][layout_fixes]") {
  auto b = two_layers(40, 40);
  const auto gnd = net(b, "GND"), v = net(b, "+3V3");
  const double angle = 30;
  pad(b, "U1", "1", 12, 12, 0.6, 0.6, v);
  pad(b, "U1", "2", 28, 12, 0.6, 0.6, v);
  pad(b, "U1", "3", 28, 28, 0.6, 0.6, v);
  pad(b, "U1", "EP", 20, 20, 8.0, 2.4, gnd, angle);
  std::vector<model::Via> vias;
  const auto tv = passes::add_thermal_via_arrays(b, rules_of(0.15), {}, vias);
  CHECK(tv.pads_found == 1);
  REQUIRE(vias.size() >= 4);
  for (const auto& w : vias) {
    const auto l = geom::rotate({w.pos.x - mm_to_nm(20), w.pos.y - mm_to_nm(20)}, -angle);
    CAPTURE(nm_to_mm(l.x), nm_to_mm(l.y));
    CHECK(std::abs(l.x) <= mm_to_nm(4.0) - w.size / 2);
    CHECK(std::abs(l.y) <= mm_to_nm(1.2) - w.size / 2);
  }
  // A second run counts the vias that are there and adds none.
  auto more = vias;
  CHECK(passes::add_thermal_via_arrays(b, rules_of(0.15), {}, more).vias_added == 0);
}

TEST_CASE("vias of the layout passes keep the board's annular ring", "[review][passes][layout_fixes]") {
  auto b = two_layers(40, 40);
  const auto gnd = net(b, "GND"), v = net(b, "+3V3");
  for (const auto& [n, x, y] : {std::tuple{"1", 12.0, 12.0}, {"2", 28.0, 12.0}, {"3", 28.0, 28.0}}) pad(b, "U1", n, x, y, 0.6, 0.6, v);
  pad(b, "U1", "EP", 20, 20, 5, 5, gnd);
  auto r = rules_of(0.15);
  r.minimums.via_annular_width = mm_to_nm(0.25);  // the class asks for 0.6 mm round 0.3 mm: 0.15 mm
  std::vector<model::Via> vias;
  passes::add_thermal_via_arrays(b, r, {}, vias);
  const auto thermal = vias.size();
  CHECK(thermal > 0);
  passes::add_edge_via_fence(b, r, {}, vias, {});
  CHECK(vias.size() > thermal);
  for (const auto& w : vias) CHECK(w.size - w.drill >= 2 * mm_to_nm(0.25));
}

TEST_CASE("a fill keeps off another net's via when no clearance is asked", "[review][refill]") {
  auto b = two_layers(20, 20);
  const auto gnd = net(b, "GND"), s = net(b, "S");
  auto r = rules_of(0);
  r.minimums = {};
  model::Zone z;
  z.net = gnd;
  z.copper = model::layer_bit(0);
  z.layers = {"F.Cu"};
  z.clearance = 0;
  const Coord m = mm_to_nm(1), e = mm_to_nm(19);
  z.outline = {{{m, m}, {e, m}, {e, e}, {m, e}}};
  b.zones.push_back(z);
  model::Via v;
  v.pos = {mm_to_nm(10), mm_to_nm(10)};
  v.size = mm_to_nm(2);
  v.drill = mm_to_nm(0.3);
  v.layer_top = 0;
  v.layer_bottom = 1;
  v.net = s;
  b.vias.push_back(v);
  b.zones[0].island_removal = 1;
  const auto f = drc::refill_zones(b, r).board.zones[0].fills;
  REQUIRE(f.size() == 1);
  CHECK_FALSE(geom::point_in_polygon({v.pos.x + mm_to_nm(0.8), v.pos.y}, f[0].second));  // on the via's ring
}

TEST_CASE("keep-outs of shapes drawn clockwise and anticlockwise add up", "[review][refill]") {
  const Coord m = mm_to_nm(1);
  const std::vector<model::Point> square{{0, 0}, {2 * m, 0}, {2 * m, 2 * m}, {0, 2 * m}};
  const std::vector<model::Point> turned{square.rbegin(), square.rend()};
  const auto track = geom::shape_rings(geom::Shape::segment({m, m}, {5 * m, m}, m / 10), m / 2, 5'000);
  const auto joined = [&](const std::vector<model::Point>& pad) {
    auto rings = geom::shape_rings(geom::Shape::polygon(pad), m / 2, 5'000);
    rings.insert(rings.end(), track.begin(), track.end());
    return geom::unite(rings);
  };
  const auto one = joined(square), two = joined(turned);
  CHECK(geom::contains(two, {m, m}));  // on the track, in the pad
  CHECK(std::abs(geom::area(one) - geom::area(two)) < 1e6);
}

TEST_CASE("rule conditions: a quoted quote inside a name", "[review][rules]") {
  auto b = two_layers(20, 20);
  const auto odd = net(b, "O'Brien"), back = net(b, "X\\"), c = net(b, "C");
  auto r = rules_of(0.2);
  for (const auto& [name, cond] : {std::pair{"q", "A.NetName == 'O\\'Brien'"}, {"b", "A.NetName == 'X\\'"}}) {
    model::CustomRule cr;
    cr.name = name;
    cr.condition = cond;
    model::Constraint k;
    k.type = "clearance";
    k.min = mm_to_nm(0.5);
    cr.constraints = {k};
    r.custom.push_back(cr);
  }
  const drc::RuleEngine re(b, r);
  CHECK(re.warnings().empty());
  drc::CopperItem x, y;
  x.kind = y.kind = drc::ItemKind::Track;
  x.layers = y.layers = 1;
  y.net = c;
  for (const auto n : {odd, back}) {
    x.net = n;
    CHECK(re.clearance(x, y, 0) == mm_to_nm(0.5));
  }
}

TEST_CASE("edge via fence follows an outline drawn as a rectangle or a polygon", "[review][passes][layout_fixes]") {
  auto lines = two_layers(30, 25);
  net(lines, "GND");
  auto one = lines;
  model::Graphic g = one.graphics[0];
  const Coord w = mm_to_nm(30), h = mm_to_nm(25);
  g.a = {0, 0};
  g.b = {w, h};
  g.pts = {{0, 0}, {w, 0}, {w, h}, {0, h}};
  std::vector<model::Via> by_line;
  const int n = passes::add_edge_via_fence(lines, rules_of(0.15), {}, by_line, {}).vias_added;
  CHECK(n > 8);
  for (const auto kind : {model::Graphic::Kind::Rect, model::Graphic::Kind::Poly}) {
    g.kind = kind;
    one.graphics = {g};
    std::vector<model::Via> vias;
    CHECK(passes::add_edge_via_fence(one, rules_of(0.15), {}, vias, {}).vias_added == n);
  }
}
