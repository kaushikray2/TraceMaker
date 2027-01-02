// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
//
// This file is part of TraceMaker (SiliconBrane fork).
// Faults found by the review of 2027-01-02 (bench/records/review-fixes-2027-01-02.md), one test each.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <nlohmann/json.hpp>
#include <string>

#include "core/platform.hpp"

#include <filesystem>
#include <fstream>

#include "drc/drc.hpp"
#include "drc/rule_engine.hpp"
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
  // D+ may pass D-'s pads at 0.1 mm, every other net keeps 0.3 mm. The map of free points is shared by class and was made for the net
  // that asked first: after D+ the signal S saw the 0.7 mm gap between two D- pads as open, for a track that needs 0.8 mm.
  auto b = two_layers(20, 12);
  const auto dp = net(b, "D+"), dn = net(b, "D-"), s = net(b, "S");
  auto rules = rules_of(0.3, 0.1);
  const drc::RuleEngine re(b, rules);
  CHECK(re.pair_closer(dp));
  CHECK(re.pair_closer(dn));
  CHECK_FALSE(re.pair_closer(s));
  auto even = rules_of(0.3, 0.3);
  CHECK_FALSE(drc::RuleEngine(b, even).pair_closer(dp));

  // A wall of two D- pads with the gap in the middle of the board; S goes straight through it or round the end of the wall.
  pad(b, "J1", "1", 10, 2.9, 0.6, 5.0, dn);
  pad(b, "J1", "2", 10, 7.6, 0.6, 3.0, dn);  // gap y 5.4 .. 6.1
  pad(b, "J2", "1", 2, 1, 0.6, 0.6, dp);
  pad(b, "J2", "2", 4, 1, 0.6, 0.6, dp);
  pad(b, "J3", "1", 6, 5.75, 0.6, 0.6, s);
  pad(b, "J3", "2", 14, 5.75, 0.6, 0.6, s);
  route::RouterOptions o;
  o.work_budget = 400'000;
  o.time_limit_s = 3600;
  o.gpu_device = -1;
  o.allow_vias = false;
  o.diff_pairs = false;
  o.skip_nets = {"D-"};
  const auto r = route::Router(b, rules, o).run();
  CHECK(r.routed == r.connections);
  CHECK(r.nogood_skips == 0);
  model::Board out = b;
  out.tracks = r.tracks;
  for (const auto& v : drc::run_drc(out, rules).violations) CHECK(v.type != "clearance");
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
