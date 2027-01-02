// SPDX-License-Identifier: GPL-3.0-or-later
// Unit tests for the placer (tm::place).
#include <catch2/catch_test_macros.hpp>

#include "core/platform.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>

#include "core/rng.hpp"
#include "crules/engine.hpp"
#include "io/kicad/board_editor.hpp"
#include "io/kicad/board_reader.hpp"
#include "io/kicad/project_reader.hpp"
#include "model/rules.hpp"
#include "place/anneal.hpp"
#include "place/arrange.hpp"
#include "place/closure.hpp"
#include "place/constraints.hpp"
#include "place/exits.hpp"
#include "place/global.hpp"
#include "place/legalize.hpp"
#include "place/lower_bound.hpp"
#include "place/pack.hpp"
#include "place/place_advice.hpp"
#include "place/placer.hpp"
#include "place/routable.hpp"
#include "place/wirelength.hpp"

using namespace tmk;
using namespace tmk::place;

namespace {

constexpr Coord MM = 1'000'000;

// A synthetic board: rectangular outline [0, w] x [0, h].
Problem board(Coord w, Coord h) {
  Problem p;
  p.outline = {{0, 0}, {w, 0}, {w, h}, {0, h}};
  p.edges.push_back(Shape::polyline({{0, 0}, {w, 0}, {w, h}, {0, h}, {0, 0}}, 0));
  p.region = Box{0, 0, w, h};
  p.clearance = 250'000;
  p.max_need = 200'000;
  // A fixed copper text block in one corner.
  p.fixed_copper.push_back(CopperShape{Shape::polygon({{MM, MM}, {3 * MM, MM}, {3 * MM, 2 * MM}, {MM, 2 * MM}}), 1, 0, 200'000});
  return p;
}

// Adds a part with a rectangular courtyard (half sizes hx, hy around the origin) and pins at `offs`.
int add_part(Problem& p, Point pos, Coord hx, Coord hy, const std::vector<Point>& offs, bool movable, int side = 0) {
  Part pt;
  pt.fp = static_cast<int>(p.parts.size());
  pt.ref = "U" + std::to_string(p.parts.size());
  pt.lib_id = "lib:" + std::to_string(hx) + "x" + std::to_string(hy);
  pt.movable = movable;
  pt.side = side;
  pt.pos0 = pos;
  pt.shape_key = std::hash<std::string>{}(pt.lib_id) * 31u + static_cast<std::uint64_t>(side);
  for (int r = 0; r < 4; ++r) {
    std::vector<Point> c = {{-hx, -hy}, {hx, -hy}, {hx, hy}, {-hx, hy}};
    for (auto& q : c) q = rot90(q, r);
    auto& g = pt.geom[z(r)];
    g.cy[z(side)].push_back(Shape::polygon(c, 0));
    g.body = g.cy[z(side)].back().box;
    g.edge_box = g.body;
    for (const auto& o : offs) {
      g.pads.push_back(Shape::point(rot90(o, r), 100'000));
      g.edge_box.add(g.pads.back().box);
      g.copper.push_back(CopperShape{g.pads.back(), 1, 0, 200'000});  // no net: clearance to every other pad
      g.copper_box.add(g.pads.back().box);
    }
    g.body.add(g.copper_box);
  }
  pt.area = (2 * hx + p.clearance) * (2 * hy + p.clearance);
  p.parts.push_back(pt);
  return static_cast<int>(p.parts.size()) - 1;
}

// Connects (part, pin offset index) pairs into a net.
void add_net(Problem& p, const std::vector<std::pair<int, Point>>& pins, int weight = kSignalWeight) {
  PNet n;
  n.name = "N" + std::to_string(p.nets.size());
  n.weight = weight;
  n.signal = weight == kSignalWeight;
  const int ni = static_cast<int>(p.nets.size());
  for (const auto& [part, off] : pins) {
    Pin q;
    q.part = part;
    q.net = ni;
    for (int r = 0; r < 4; ++r) q.off[z(r)] = rot90(off, r);
    n.pins.push_back(static_cast<int>(p.pins.size()));
    p.parts[z(part)].pins.push_back(static_cast<int>(p.pins.size()));
    p.pins.push_back(q);
  }
  p.nets.push_back(n);
}

// A random synthetic problem: n movable two-pin parts plus 4 fixed anchors, random nets.
Problem random_problem(int n, std::uint64_t seed, Coord size = 40 * MM) {
  Problem p = board(size, size);
  const RngStream rng(seed, 1, 0);
  std::uint64_t k = 0;
  auto u = [&] { return rng.uniform(k++); };
  const Point anchors[4] = {{2 * MM, 2 * MM}, {size - 2 * MM, 2 * MM}, {size - 2 * MM, size - 2 * MM}, {2 * MM, size - 2 * MM}};
  for (const auto& a : anchors) add_part(p, a, 1 * MM, 1 * MM, {{0, 0}}, false);
  for (int i = 0; i < n; ++i) {
    const Coord hx = static_cast<Coord>(0.5e6 + u() * 1.5e6), hy = static_cast<Coord>(0.4e6 + u() * 0.8e6);
    const Point pos{static_cast<Coord>((0.1 + 0.8 * u()) * static_cast<double>(size)), static_cast<Coord>((0.1 + 0.8 * u()) * static_cast<double>(size))};
    add_part(p, pos, hx, hy, {{-hx / 2, 0}, {hx / 2, 0}}, true);
  }
  const int parts = static_cast<int>(p.parts.size());
  for (int e = 0; e < n + 4; ++e) {
    std::vector<std::pair<int, Point>> pins;
    const int deg = 2 + static_cast<int>(u() * 3);
    for (int d = 0; d < deg; ++d) {
      const int part = static_cast<int>(u() * parts) % parts;
      const Part& pt = p.parts[z(part)];
      const Point off = pt.movable ? Point{(u() < 0.5 ? -1 : 1) * (pt.geom[0].cy[0].front().box.x1 / 2), 0} : Point{0, 0};
      pins.emplace_back(part, off);
    }
    add_net(p, pins, e % 7 == 0 ? kPowerWeight : kSignalWeight);
  }
  return p;
}

}  // namespace

TEST_CASE("rot90 matches KiCad rotation", "[place]") {
  const Point q{3, -7};
  for (int r = 0; r < 4; ++r) CHECK(rot90(q, r) == geom::rotate(q, 90.0 * r));
}

TEST_CASE("convex hull", "[place]") {
  const auto h = convex_hull({{0, 0}, {10, 0}, {10, 10}, {0, 10}, {5, 5}, {5, 0}, {0, 0}});
  CHECK(h.size() == 4);
}

// M24: a cross-shaped courtyard (a QFP's notched outline) drawn as twelve lines in shuffled order and directions is one outline that keeps
// its corners free; an outline with a gap is not one (KiCad: malformed courtyard).
TEST_CASE("courtyard outlines: chained lines keep a cross shape's corners", "[place]") {
  const std::vector<Point> cross{{2, 0}, {8, 0}, {8, 2}, {10, 2}, {10, 8}, {8, 8}, {8, 10}, {2, 10}, {2, 8}, {0, 8}, {0, 2}, {2, 2}};
  std::vector<model::Graphic> g(cross.size());
  for (std::size_t i = 0; i < cross.size(); ++i) {
    g[i].kind = model::Graphic::Kind::Line;
    g[i].layer = "F.CrtYd";
    const Point c = cross[i], d = cross[(i + 1) % cross.size()];
    const Point a{c.x * 1'000'000, c.y * 1'000'000}, b{d.x * 1'000'000, d.y * 1'000'000};
    g[i].a = i % 2 ? b : a;  // every other line drawn backwards
    g[i].b = i % 2 ? a : b;
  }
  std::vector<const model::Graphic*> gs;
  for (std::size_t i : {3u, 0u, 7u, 11u, 1u, 5u, 9u, 2u, 6u, 10u, 4u, 8u}) gs.push_back(&g[i]);
  const auto loops = courtyard_outlines(gs);
  REQUIRE(loops.size() == 1);
  CHECK(loops[0].size() == 12);
  CHECK_FALSE(geom::point_in_polygon(Point{1'000'000, 1'000'000}, loops[0]));  // a corner notch is free
  CHECK(geom::point_in_polygon(Point{5'000'000, 5'000'000}, loops[0]));
  g[4].b = g[4].b + Point{100'000, 0};  // a 0.1 mm gap
  CHECK(courtyard_outlines(gs).empty());
}

TEST_CASE("power-like net names", "[place]") {
  for (const char* s : {"GND", "/power/GNDA", "+3V3", "+5V", "VCC", "VBUS", "3V3", "12V", "-12V", "AGND"}) CHECK(power_like_name(s));
  for (const char* s : {"SDA", "/MCU/PA3", "Net-(R1-Pad2)", "VSYNC_IN", "RESET"}) CHECK_FALSE(power_like_name(s));
}

TEST_CASE("ground-like net names", "[place]") {
  for (const char* s : {"GND", "/power/GNDA", "AGND", "VSS", "0V"}) CHECK(ground_like_name(s));
  for (const char* s : {"+3V3", "VCC", "VBUS", "SDA"}) CHECK_FALSE(ground_like_name(s));
}

TEST_CASE("translated closer() agrees with geom::closer_than", "[place]") {
  const RngStream rng(5, 2, 0);
  std::uint64_t k = 0;
  auto u = [&] { return rng.uniform(k++); };
  for (int it = 0; it < 3000; ++it) {
    std::vector<Point> a, b;
    for (int i = 0; i < 4; ++i) a.push_back({static_cast<Coord>(u() * 4e6), static_cast<Coord>(u() * 4e6)});
    a = place::convex_hull(a);
    if (a.size() < 3) continue;
    b = {{0, 0}, {1'000'000, 0}, {1'000'000, 500'000}, {0, 500'000}};
    const Shape sa = Shape::polygon(a), sb = Shape::polygon(b);
    const Point da{static_cast<Coord>(u() * 2e6), static_cast<Coord>(u() * 2e6)}, db{static_cast<Coord>(u() * 4e6), static_cast<Coord>(u() * 4e6)};
    const Coord c = static_cast<Coord>(u() * 5e5) + 1;
    CHECK(closer(sa, da, sb, db, c) == geom::closer_than(translated(sa, da), translated(sb, db), c));
  }
}

TEST_CASE("min-cost flow on a small graph", "[place]") {
  MinCostFlow g(4);
  g.add_arc(0, 1, 1, 2);
  g.add_arc(0, 2, 5, 2);
  g.add_arc(1, 3, 1, 1);
  g.add_arc(1, 2, -1, 5);
  g.add_arc(2, 3, 2, 5);
  const auto [flow, cost] = g.solve(0, 3, 4);
  CHECK(flow == 4);
  // Two units via 0-1 (one to 3 directly: 2, one via 2: 1-1+2=2), two via 0-2-3: 7 each.
  CHECK(cost == 2 + 2 + 7 + 7);
}

TEST_CASE("HPWL lower bound is exact on a chain and bounds random placements", "[place]") {
  Problem p = board(20 * MM, 20 * MM);
  const int a = add_part(p, {2 * MM, 10 * MM}, MM / 2, MM / 2, {{0, 0}}, false);
  const int b = add_part(p, {12 * MM, 10 * MM}, MM / 2, MM / 2, {{0, 0}}, false);
  const int m = add_part(p, {5 * MM, 3 * MM}, 2 * MM, MM / 2, {{-MM, 0}, {MM, 0}}, true);
  add_net(p, {{a, {0, 0}}, {m, {-MM, 0}}});
  add_net(p, {{m, {MM, 0}}, {b, {0, 0}}});
  Placement pl = Placement::initial(p);
  // The part spans 2 mm of the 10 mm gap: minimum 8 mm (x) + 0 (y), weight 10.
  CHECK(hpwl_lower_bound(p, pl, RotationModel::Fixed) == 8 * MM * kSignalWeight);
  // Any rotation: the bound may only be weaker.
  CHECK(hpwl_lower_bound(p, pl, RotationModel::Any) <= 8 * MM * kSignalWeight);
  // The B2B quadratic optimum reaches it here.
  quadratic_place(p, pl, 8);
  CHECK(std::llabs(weighted_hpwl(p, pl) - 8 * MM * kSignalWeight) < 10'000);

  for (std::uint64_t s = 1; s <= 5; ++s) {
    Problem q = random_problem(25, s);
    Placement ql = Placement::initial(q);
    const auto lb_any = hpwl_lower_bound(q, ql, RotationModel::Any);
    const auto lb_fix = hpwl_lower_bound(q, ql, RotationModel::Fixed);
    CHECK(lb_any <= lb_fix);
    CHECK(lb_fix <= weighted_hpwl(q, ql));
    quadratic_place(q, ql, 8);
    CHECK(lb_fix <= weighted_hpwl(q, ql));
    // Random rotations and positions never beat the any-rotation bound.
    const RngStream rng(s, 3, 0);
    for (std::size_t i = 0; i < q.parts.size(); ++i)
      if (q.parts[i].movable) ql.rot[i] = static_cast<std::uint8_t>(rng.u64(i) & 3);
    CHECK(lb_any <= weighted_hpwl(q, ql));
  }
}

TEST_CASE("raster fast path knows where no track may go", "[place]") {
  Problem p = random_problem(10, 11, 30 * MM);
  for (auto& pt : p.parts)
    for (auto& g : pt.geom) {
      g.copper = {CopperShape{Shape::point({0, 0}, 100'000), 1, 1, 200'000}};
      g.copper.back().joins = true;
      g.copper_box = g.copper.back().s.box;
    }
  p.no_tracks.push_back({Shape::polygon({{10 * MM, 10 * MM}, {20 * MM, 10 * MM}, {20 * MM, 20 * MM}, {10 * MM, 20 * MM}}), 1, false});
  Raster R(p, 50'000);
  int shut = 0;
  for (Coord x = 2 * MM; x < 28 * MM; x += MM / 2)
    for (Coord y = 2 * MM; y < 28 * MM; y += MM / 2) {
      const bool f = R.free(0, {x, y}, 0);
      CHECK(f == R.free_reference(0, {x, y}, 0));
      const bool in = x > 10 * MM && x < 20 * MM && y > 10 * MM && y < 20 * MM;
      if (in) CHECK_FALSE(f);
      shut += in && !f;
    }
  CHECK(shut > 300);
}

TEST_CASE("density: a part fixed elsewhere than in the input takes its room there", "[place][arrange]") {
  Problem p = random_problem(30, 5, 30 * MM);
  Placement pl = Placement::initial(p);
  const Point there{15 * MM, 15 * MM};
  const int big = add_part(p, {-60 * MM, -60 * MM}, 8 * MM, 8 * MM, {{0, 0}}, false);  // in the input it lies beside the board
  pl.pos.push_back(there);
  pl.rot.push_back(0);
  Problem q = p;
  q.parts[z(big)].pos0 = there;
  CHECK(density_overflow(p, pl) == density_overflow(q, pl));
}

TEST_CASE("raster fast path is conservative (raster free implies exactly legal)", "[place]") {
  Problem p = random_problem(60, 11, 30 * MM);
  Placement pl = Placement::initial(p);
  // Insert half the parts, then probe random candidate positions for the others.
  Legality L(p);
  Raster R(p, 50'000);
  for (std::size_t i = 0; i < p.parts.size(); i += 2) {
    L.insert(static_cast<int>(i), pl.pos[i], pl.rot[i]);
    R.add(static_cast<int>(i), pl.pos[i], pl.rot[i], +1);
  }
  const RngStream rng(3, 4, 0);
  std::uint64_t k = 0;
  int free_count = 0;
  for (int it = 0; it < 20000; ++it) {
    const int part = 1 + 2 * static_cast<int>(rng.u64(k++) % (p.parts.size() / 2));
    if (z(part) >= p.parts.size()) continue;
    const Point q{static_cast<Coord>(rng.uniform(k++) * 30e6), static_cast<Coord>(rng.uniform(k++) * 30e6)};
    const int r = static_cast<int>(rng.u64(k++) & 3);
    const bool f = R.free(part, q, r);
    REQUIRE(f == R.free_reference(part, q, r));  // summed-area tables agree with the cell scan
    if (f) {
      ++free_count;
      REQUIRE(L.legal(part, q, r));
    }
  }
  CHECK(free_count > 100);
}

TEST_CASE("legalisation removes every overlap", "[place]") {
  for (std::uint64_t s = 1; s <= 3; ++s) {
    Problem p = random_problem(80, s, 40 * MM);
    Placement pl = Placement::initial(p);
    const Violations v0 = check_all(p, pl);
    CHECK(v0.overlaps > 0);  // random placement is illegal
    const LegaliseStats st = legalise(p, pl, false);
    CHECK(st.failed == 0);
    const Violations v = check_all(p, pl);
    CHECK(v.overlaps == 0);
    CHECK(v.outside == 0);
  }
}

TEST_CASE("recording a placement never changes it", "[place]") {
  Problem p = random_problem(40, 23, 32 * MM);
  for (const bool tempering : {false, true}) {
    PlaceOptions o;
    o.threads = 3;
    o.runs = 3;
    o.effort = 0.5;
    o.tempering = tempering;
    Placement a = Placement::initial(p), b = Placement::initial(p);
    tmk::place::place(p, a, o);
    std::vector<std::string> stages;
    Placement last;
    o.trace = [&](const std::string& st, const Placement& x, double) {
      stages.push_back(st);
      last = x;
    };
    tmk::place::place(p, b, o);
    CHECK(a.pos == b.pos);
    CHECK(a.rot == b.rot);
    REQUIRE(!stages.empty());
    CHECK(stages.front() == "input");
    CHECK(stages.back() == "placed");
    CHECK(std::count(stages.begin(), stages.end(), "annealing") > 10);
    CHECK(last.pos == b.pos);
  }
}

TEST_CASE("full pipeline: legal, deterministic, incremental cost exact", "[place]") {
  Problem p = random_problem(50, 21, 35 * MM);
  PlaceOptions o;
  o.threads = 4;
  o.runs = 4;
  o.effort = 0.5;
  Placement a = Placement::initial(p), b = Placement::initial(p);
  const PlaceReport ra = tmk::place::place(p, a, o);
  const PlaceReport rb = tmk::place::place(p, b, o);
  CHECK(ra.legal);
  CHECK(ra.after.overlaps == 0);
  CHECK(a.pos == b.pos);
  CHECK(a.rot == b.rot);
  // The annealer's incrementally tracked best cost equals the cost recomputed from scratch.
  CHECK(ra.anneal.cost == anneal_cost(p, a, o.alpha_cross_mm));
  CHECK(ra.after.whpwl >= ra.lb_any_rot);
  // Different thread counts give the same answer (budgets are in moves, runs are independent).
  o.threads = 1;
  Placement c = Placement::initial(p);
  tmk::place::place(p, c, o);
  CHECK(a.pos == c.pos);
  // Refine never makes the annealing cost worse than its legal start.
  o.mode = "refine";
  Placement d = a;
  const PlaceReport rd = tmk::place::place(p, d, o);
  CHECK(rd.legal);
  CHECK(anneal_cost(p, d, o.alpha_cross_mm) <= anneal_cost(p, a, o.alpha_cross_mm));
}

TEST_CASE("rotation descent is monotone", "[place]") {
  Problem p = random_problem(40, 8);
  Placement pl = Placement::initial(p);
  const auto before = weighted_hpwl(p, pl);
  optimise_rotations(p, pl);
  CHECK(weighted_hpwl(p, pl) <= before);
}

TEST_CASE("extraction from a KiCad board", "[place][fixture]") {
  const std::string path = std::string(TM_SOURCE_DIR) + "/bench/data/freerouting/scripts/benchmark/fixtures/PCBench/1Bitsy_1bitsy/unrouted.kicad_pcb";
  if (!std::filesystem::exists(path)) SKIP("fixture missing: " + path);
  const auto lb = io::read_board_file(path);
  const auto rules = io::read_design_rules(path);
  const Problem p = extract(lb.board, rules, path);
  CHECK(!p.outline.empty());
  CHECK(p.movable_count() > 10);
  CHECK(!p.nets.empty());
  for (const auto& pt : p.parts) CHECK((!pt.geom[0].cy[0].empty() || !pt.geom[0].cy[1].empty()));
  // Pins at rotation 0 reproduce the absolute pad positions.
  for (const auto& q : p.pins) {
    const Point abs = p.parts[z(q.part)].pos0 + q.off[0];
    bool found = false;
    for (int pi : lb.board.footprints[z(p.parts[z(q.part)].fp)].pads) found |= lb.board.pads[z(pi)].pos == abs;
    CHECK(found);
  }
  // The human placement is a valid input: the bound is below its HPWL.
  const Placement pl = Placement::initial(p);
  CHECK(hpwl_lower_bound(p, pl, RotationModel::Fixed) <= weighted_hpwl(p, pl));
}

TEST_CASE("parts dropped beside the board are placed; parts overhanging the edge stay", "[place]") {
  // R1 on the 20 x 10 mm board, R2/R3 beside it, R4 straddling the right edge.
  auto fp = [](const char* ref, double x, double y) {
    return std::string("  (footprint \"R\" (layer \"F.Cu\") (at ") + std::to_string(x) + " " + std::to_string(y) + ")\n" +
           "    (property \"Reference\" \"" + ref + "\" (at 0 0) (layer \"F.SilkS\"))\n" +
           "    (pad \"1\" smd rect (at -1 0) (size 1 1) (layers \"F.Cu\") (net 1 \"A\"))\n" +
           "    (pad \"2\" smd rect (at 1 0) (size 1 1) (layers \"F.Cu\") (net 2 \"B\"))\n  )\n";
  };
  const std::string text = "(kicad_pcb (version 20240108) (generator \"pcbnew\")\n"
                           "  (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (37 \"F.SilkS\" user) (44 \"Edge.Cuts\" user))\n"
                           "  (net 0 \"\") (net 1 \"A\") (net 2 \"B\")\n" +
                           fp("R1", 5, 5) + fp("R2", 40, 5) + fp("R3", 60, 20) + fp("R4", 21, 5) +
                           "  (gr_rect (start 0 0) (end 20 10) (layer \"Edge.Cuts\") (stroke (width 0.1) (type solid)))\n)\n";
  const auto dir = std::filesystem::temp_directory_path() / ("tmk_place_offboard_" + std::to_string(tmk::platform::current_pid()));  // per process
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const std::string path = (dir / "b.kicad_pcb").string();
  {
    std::ofstream(path) << text;
  }
  const auto lb = io::read_board_file(path);
  const Problem p = extract(lb.board, io::read_design_rules(path), path);
  std::filesystem::remove_all(dir);
  // Off-board pads must not prevent accepting the Edge.Cuts loop.
  REQUIRE(!p.outline.empty());
  auto part = [&](const char* ref) -> const Part& {
    for (const auto& pt : p.parts)
      if (pt.ref == ref) return pt;
    FAIL("no part " << ref);
    return p.parts.front();
  };
  CHECK(part("R1").movable);
  CHECK(part("R2").movable);
  CHECK(part("R3").movable);
  CHECK_FALSE(part("R4").movable);
  CHECK(part("R4").fixed_reason == "overhangs the board edge in the input");
  Placement pl = Placement::initial(p);
  PlaceOptions o;
  o.mode = "full";
  o.runs = 2;
  o.threads = 2;
  o.effort = 0.5;
  const PlaceReport r = tmk::place::place(p, pl, o);
  CHECK(r.legal);
  CHECK(r.legalise_failed == 0);
  for (std::size_t i = 0; i < p.parts.size(); ++i) {
    if (!p.parts[i].movable) continue;
    const Box& body = p.parts[i].geom[pl.rot[i]].body;
    const Point q = pl.pos[i];
    CHECK(q.x + body.x0 >= 0);
    CHECK(q.x + body.x1 <= 20 * MM);
    CHECK(q.y + body.y0 >= 0);
    CHECK(q.y + body.y1 <= 10 * MM);
  }
}

TEST_CASE("D202: a part that owns a keepout is placed; a fixed part off the board makes the result not finished", "[place][m28]") {
  // R1 on a 20 x 10 mm board. K1 parked beside it with its own track keepout (footprints allowed: movable).
  // K2's keepout excludes footprints: movable too, the area goes with it (D302). L1 is locked beside the board.
  auto fp = [](const char* ref, double x, double y, const std::string& extra) {
    return std::string("  (footprint \"R\" (layer \"F.Cu\") (at ") + std::to_string(x) + " " + std::to_string(y) + ")" + extra + "\n" +
           "    (property \"Reference\" \"" + ref + "\" (at 0 0) (layer \"F.SilkS\"))\n" +
           "    (pad \"1\" smd rect (at -1 0) (size 1 1) (layers \"F.Cu\") (net 1 \"A\"))\n" +
           "    (pad \"2\" smd rect (at 1 0) (size 1 1) (layers \"F.Cu\") (net 2 \"B\"))\n";
  };
  auto zone = [](double x, double y, const char* footprints) {
    return std::string("    (zone (layer \"F.Cu\") (hatch edge 0.5) (keepout (tracks not_allowed) (vias not_allowed) (pads allowed) "
                       "(copperpour not_allowed) (footprints ") + footprints + "))\n      (polygon (pts (xy " + std::to_string(x - 0.5) + " " +
           std::to_string(y - 0.5) + ") (xy " + std::to_string(x + 0.5) + " " + std::to_string(y - 0.5) + ") (xy " + std::to_string(x + 0.5) +
           " " + std::to_string(y + 0.5) + "))))\n";
  };
  const std::string text = "(kicad_pcb (version 20240108) (generator \"pcbnew\")\n"
                           "  (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (37 \"F.SilkS\" user) (44 \"Edge.Cuts\" user))\n"
                           "  (net 0 \"\") (net 1 \"A\") (net 2 \"B\")\n" +
                           fp("R1", 5, 5, "") + "  )\n" + fp("K1", 40, 5, "") + zone(40, 5, "allowed") + "  )\n" +
                           fp("K2", 50, 5, "") + zone(50, 5, "not_allowed") + "  )\n" + fp("L1", 60, 20, " (locked yes)") + "  )\n" +
                           "  (footprint \"D\" (layer \"F.Cu\") (at 70 20) (locked yes)\n    (property \"Reference\" \"D1\" (at 0 0) (layer \"F.SilkS\"))\n"
                           "    (pad \"\" smd circle (at 0 0) (size 1 1) (layers \"F.Cu\")))\n" +
                           "  (gr_rect (start 0 0) (end 20 10) (layer \"Edge.Cuts\") (stroke (width 0.1) (type solid)))\n)\n";
  const auto dir = std::filesystem::temp_directory_path() / ("tmk_place_keepout_" + std::to_string(tmk::platform::current_pid()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const std::string path = (dir / "b.kicad_pcb").string();
  {
    std::ofstream(path) << text;
  }
  const auto lb = io::read_board_file(path);
  PlaceOptions o;
  o.mode = "full";
  o.runs = 2;
  o.threads = 2;
  o.effort = 0.5;
  ExtractOptions eo;
  eo.scratch = true;
  const Problem p = extract(lb.board, io::read_design_rules(path), path, eo);
  std::filesystem::remove_all(dir);
  auto idx = [&](const char* ref) {
    for (std::size_t i = 0; i < p.parts.size(); ++i)
      if (p.parts[i].ref == ref) return i;
    FAIL("no part " << ref);
    return std::size_t{0};
  };
  CHECK(p.parts[idx("K1")].movable);
  CHECK(p.parts[idx("K2")].movable);
  CHECK(p.keepouts.empty());
  CHECK_FALSE(p.parts[idx("L1")].movable);
  Placement pl = Placement::initial(p);
  const PlaceReport r = tmk::place::place(p, pl, o);
  // K1 is on the board now.
  const std::size_t k = idx("K1");
  const Box& body = p.parts[k].geom[pl.rot[k]].body;
  CHECK(pl.pos[k].x + body.x0 >= 0);
  CHECK(pl.pos[k].x + body.x1 <= 20 * MM);
  // L1 is fixed beside the board: named, and the result is not finished. What was placed is legal, so no fallback
  // throws it away; D1, a locked mark without a connected pad, is no part of the placement.
  CHECK(r.legal);
  CHECK_FALSE(r.finished());
  CHECK(r.fixed_off_board == std::vector<std::string>{"L1"});
}

TEST_CASE("D302: a module's area without other parts moves with it, covers both sides and may hang over the edge", "[place][m28]") {
  // M1: two pads at its origin and an antenna area 4..10 mm above them on both sides, drawn in board coordinates. The board is
  // 14 x 8 mm: the area fits only by hanging over an edge. Three parts on the back and three on the front must stay out of it.
  auto part = [](const std::string& ref, double x, double y, const char* side) {
    const std::string s = side;
    return "  (footprint \"R\" (layer \"" + s + ".Cu\") (at " + std::to_string(x) + " " + std::to_string(y) + ")\n    (property \"Reference\" \"" + ref +
           "\" (at 0 0) (layer \"" + s + ".SilkS\"))\n    (pad \"1\" smd rect (at -0.6 0) (size 0.6 0.8) (layers \"" + s + ".Cu\") (net 1 \"A\"))\n" +
           "    (pad \"2\" smd rect (at 0.6 0) (size 0.6 0.8) (layers \"" + s + ".Cu\") (net 2 \"B\")))\n";
  };
  auto text = [&](const char* locked) {
    std::string t = "(kicad_pcb (version 20240108) (generator \"pcbnew\")\n"
                    "  (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (37 \"F.SilkS\" user) (44 \"Edge.Cuts\" user))\n"
                    "  (net 0 \"\") (net 1 \"A\") (net 2 \"B\")\n"
                    "  (footprint \"M\" (layer \"F.Cu\") (at 40 5)" + std::string(locked) + "\n    (property \"Reference\" \"M1\" (at 0 0) (layer \"F.SilkS\"))\n"
                    "    (pad \"1\" smd rect (at -2 0) (size 1 2) (layers \"F.Cu\") (net 1 \"A\"))\n"
                    "    (pad \"2\" smd rect (at 2 0) (size 1 2) (layers \"F.Cu\") (net 2 \"B\"))\n"
                    "    (zone (layers \"F&B.Cu\") (hatch edge 0.5) (keepout (tracks not_allowed) (vias not_allowed) (pads not_allowed) "
                    "(copperpour not_allowed) (footprints not_allowed))\n      (polygon (pts (xy 37 -5) (xy 43 -5) (xy 43 1) (xy 37 1)))))\n";
    for (int i = 0; i < 3; ++i) t += part("F" + std::to_string(i + 1), 50, 5 + 3 * i, "F") + part("B" + std::to_string(i + 1), 60, 5 + 3 * i, "B");
    return t + "  (gr_rect (start 0 0) (end 14 8) (layer \"Edge.Cuts\") (stroke (width 0.1) (type solid)))\n)\n";
  };
  auto problem = [&](const char* locked) {
    const auto path = (std::filesystem::temp_directory_path() / ("tmk_place_ant_" + std::to_string(tmk::platform::current_pid()) + ".kicad_pcb")).string();
    std::ofstream(path) << text(locked);
    const auto lb = io::read_board_file(path);
    ExtractOptions eo;
    eo.scratch = true;
    const Problem p = extract(lb.board, io::read_design_rules(path), path, eo);
    std::filesystem::remove(path);
    return p;
  };
  const Problem fixed = problem(" (locked yes)");
  CHECK(fixed.keepouts.size() == 1);  // a module that stays keeps its area as one of the board's
  const Problem p = problem("");
  CHECK(p.keepouts.empty());
  REQUIRE(p.parts[0].ref == "M1");
  REQUIRE(p.parts[0].movable);
  CHECK(p.parts[0].geom[0].cy[1].size() == 1);
  PlaceOptions o;
  o.mode = "full";
  o.runs = 2;
  o.threads = 2;
  o.effort = 2;
  for (const std::uint64_t seed : {1u, 2u, 3u}) {
    o.seed = seed;
    Placement pl = Placement::initial(p);
    const PlaceReport r = tmk::place::place(p, pl, o);
    REQUIRE(r.finished());
    Shape area = p.parts[0].geom[pl.rot[0]].cy[1].front();
    for (auto& q : area.pts) q = q + pl.pos[0];
    area.update_box();
    for (std::size_t i = 1; i < p.parts.size(); ++i)
      for (const auto& c : p.parts[i].geom[pl.rot[i]].copper) {
        Shape s = c.s;
        for (auto& q : s.pts) q = q + pl.pos[i];
        s.update_box();
        CHECK_FALSE(geom::closer_than(area, s, 0));
      }
  }
}

TEST_CASE("D202: RF nets are weighted in placement; the RF class names are matched", "[place][m28]") {
  CHECK(model::rf_class_name("RF50"));
  CHECK(model::rf_class_name("host_rf"));
  CHECK(model::rf_class_name("ANT1"));
  CHECK(model::rf_class_name("Z50R"));
  CHECK(model::rf_class_name("CPW_50_Ohm"));
  CHECK_FALSE(model::rf_class_name("Default"));
  CHECK_FALSE(model::rf_class_name("PWR"));
  CHECK_FALSE(model::rf_class_name("SURF"));  // "RF" inside a word is not a class name
  const std::string text = "(kicad_pcb (version 20240108) (generator \"pcbnew\")\n"
                           "  (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (44 \"Edge.Cuts\" user))\n"
                           "  (net 0 \"\") (net 1 \"ANT_FEED\") (net 2 \"SIG\")\n"
                           "  (footprint \"R\" (layer \"F.Cu\") (at 5 5) (property \"Reference\" \"R1\" (at 0 0) (layer \"F.Cu\"))\n"
                           "    (pad \"1\" smd rect (at -1 0) (size 1 1) (layers \"F.Cu\") (net 1 \"ANT_FEED\"))\n"
                           "    (pad \"2\" smd rect (at 1 0) (size 1 1) (layers \"F.Cu\") (net 2 \"SIG\")))\n"
                           "  (footprint \"R\" (layer \"F.Cu\") (at 15 5) (property \"Reference\" \"R2\" (at 0 0) (layer \"F.Cu\"))\n"
                           "    (pad \"1\" smd rect (at -1 0) (size 1 1) (layers \"F.Cu\") (net 1 \"ANT_FEED\"))\n"
                           "    (pad \"2\" smd rect (at 1 0) (size 1 1) (layers \"F.Cu\") (net 2 \"SIG\")))\n"
                           "  (gr_rect (start 0 0) (end 20 10) (layer \"Edge.Cuts\") (stroke (width 0.1) (type solid)))\n)\n";
  const auto dir = std::filesystem::temp_directory_path() / ("tmk_place_rf_" + std::to_string(tmk::platform::current_pid()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const std::string path = (dir / "b.kicad_pcb").string();
  std::ofstream(path) << text;
  const auto lb = io::read_board_file(path);
  const auto rules = io::read_design_rules(path);
  std::filesystem::remove_all(dir);
  auto weight = [](const Problem& p, const char* name) {
    for (const auto& n : p.nets)
      if (n.name == name) return n.weight;
    FAIL("no net " << name);
    return 0;
  };
  const Problem plain = extract(lb.board, rules, path);
  ExtractOptions eo;
  eo.rf_nets = {"ANT_FEED"};
  const Problem rf = extract(lb.board, rules, path, eo);
  CHECK(weight(rf, "ANT_FEED") == eo.rf_weight);
  CHECK(weight(rf, "ANT_FEED") > weight(plain, "ANT_FEED"));
  CHECK(weight(rf, "SIG") == weight(plain, "SIG"));
}

TEST_CASE("decoupling capacitors are tied to an IC supply pin, objective only", "[place][fixture]") {
  const std::string path = std::string(TM_SOURCE_DIR) + "/bench/data/freerouting/scripts/benchmark/fixtures/PCBench/ChirpHardware_chirp/unrouted.kicad_pcb";
  if (!std::filesystem::exists(path)) SKIP("fixture missing: " + path);
  const auto lb = io::read_board_file(path);
  const auto rules = io::read_design_rules(path);
  const Problem on = extract(lb.board, rules, path);
  ExtractOptions eo;
  eo.decap_affinity = false;
  const Problem off = extract(lb.board, rules, path, eo);
  int tied = 0;
  for (const auto& n : on.nets) {
    if (!n.affinity) continue;
    ++tied;
    REQUIRE(n.pins.size() == 2);
    CHECK_FALSE(n.signal);
    CHECK(n.weight == kSignalWeight);
    CHECK(on.parts[z(on.pins[z(n.pins[0])].part)].ref.starts_with("C"));
    const std::string ic = on.parts[z(on.pins[z(n.pins[1])].part)].ref;
    CHECK((ic.starts_with("U") || ic.starts_with("IC")));
  }
  CHECK(tied > 0);
  CHECK(on.nets.size() == off.nets.size() + static_cast<std::size_t>(tied));
  // Reported wirelength ignores the pseudo-nets; the objective includes them.
  const Placement a = Placement::initial(on), b = Placement::initial(off);
  CHECK(total_hpwl(on, a) == total_hpwl(off, b));
  CHECK(weighted_hpwl(on, a) > weighted_hpwl(off, b));
  CHECK(count_crossings(on, a) == count_crossings(off, b));
}

TEST_CASE("D202: held decoupling ties: nearest candidate, hinge, exact incremental cost, valid bound", "[place][fixture][m28]") {
  const std::string path = std::string(TM_SOURCE_DIR) + "/bench/data/freerouting/scripts/benchmark/fixtures/PCBench/ice40_stm32_fsmc_test_pcb_fsmc_ice40/unrouted.kicad_pcb";
  if (!std::filesystem::exists(path)) SKIP("fixture missing: " + path);
  const auto lb = io::read_board_file(path);
  const auto rules = io::read_design_rules(path);
  ExtractOptions eo;
  eo.decap_hold = true;
  eo.decap_hold_target = 1'000'000;
  eo.decap_hold_pct = 300;
  const Problem p = extract(lb.board, rules, path, eo);
  const Problem plain = extract(lb.board, rules, path);
  int held = 0;
  const Placement pl = Placement::initial(p);
  for (std::size_t n = 0; n < p.nets.size(); ++n) {
    const PNet& net = p.nets[n];
    if (net.alt_pins.empty()) continue;
    ++held;
    REQUIRE(net.pins.size() == 2);
    // The cost is the distance to the nearest candidate, with the hinge.
    const Point a = pl.pin(p, net.pins[0]);
    auto d = [&](int pi) { const Point q = pl.pin(p, pi); return std::llabs(q.x - a.x) + std::llabs(q.y - a.y); };
    Coord best = d(net.pins[1]);
    for (int pi : net.alt_pins) best = std::min<Coord>(best, d(pi));
    const Coord want = best > 1'000'000 ? best + (best - 1'000'000) / 100 * 300 : best;
    CHECK(net_hpwl(p, pl, static_cast<int>(n)) == want);
    for (int pi : net.alt_pins) {  // registered on its part, so moving the part re-costs the tie
      const auto& pins = p.parts[z(p.pins[z(pi)].part)].pins;
      CHECK(std::find(pins.begin(), pins.end(), pi) != pins.end());
    }
  }
  CHECK(held > 0);
  // Reported wirelength is unchanged; the annealer's tracked cost is exact; the HPWL bound still bounds.
  CHECK(total_hpwl(p, pl) == total_hpwl(plain, Placement::initial(plain)));
  PlaceOptions o;
  o.mode = "full";
  o.threads = 2;
  o.runs = 2;
  o.effort = 0.3;
  Placement a = Placement::initial(p);
  const PlaceReport r = tmk::place::place(p, a, o);
  CHECK(r.anneal.cost == anneal_cost(p, a, o.alpha_cross_mm));
  CHECK(r.after.whpwl >= r.lb_any_rot);
}

TEST_CASE("D202: held ties to a large IC aim outside its body with --decap-hold-standoff-mm", "[place][fixture][m28]") {
  const std::string path = std::string(TM_SOURCE_DIR) + "/bench/data/freerouting/scripts/benchmark/fixtures/PCBench/ice40_stm32_fsmc_test_pcb_fsmc_ice40/unrouted.kicad_pcb";
  if (!std::filesystem::exists(path)) SKIP("fixture missing: " + path);
  const auto lb = io::read_board_file(path);
  const auto rules = io::read_design_rules(path);
  ExtractOptions on;
  on.decap_hold = true;
  on.decap_hold_standoff = 1'000'000;
  ExtractOptions off = on;
  off.decap_hold_standoff = 0;
  const Problem a = extract(lb.board, rules, path, on), b = extract(lb.board, rules, path, off);
  REQUIRE(a.nets.size() == b.nets.size());
  REQUIRE(a.pins.size() == b.pins.size());
  int large = 0, small = 0;
  for (std::size_t n = 0; n < a.nets.size(); ++n) {
    if (a.nets[n].alt_pins.empty()) continue;
    std::vector<int> ic_pins{a.nets[n].pins[1]};
    ic_pins.insert(ic_pins.end(), a.nets[n].alt_pins.begin(), a.nets[n].alt_pins.end());
    for (const int pi : ic_pins) {
      const Pin& pa = a.pins[z(pi)];
      const Pin& pb = b.pins[z(pi)];
      const Part& part = a.parts[z(pa.part)];
      const Box& body = part.geom[0].body;
      if (static_cast<int>(lb.board.footprints[z(part.fp)].pads.size()) >= kDecapStandoffPins) {  // the extractor's test
        // Outside the body by exactly the standoff on one side, the other coordinate the pin's own.
        const Point o = pa.off[0];
        const bool x_side = o.x == body.x0 - 1'000'000 || o.x == body.x1 + 1'000'000;
        const bool y_side = o.y == body.y0 - 1'000'000 || o.y == body.y1 + 1'000'000;
        CHECK((x_side ? o.y == pb.off[0].y : (y_side && o.x == pb.off[0].x)));
        ++large;
      } else {
        CHECK(pa.off[0] == pb.off[0]);
        ++small;
      }
    }
  }
  CHECK(large > 0);  // (this fixture's held ties all go to large ICs; `small` stays 0 here)
  (void)small;
}

TEST_CASE("D171: decoupling ties spread only for unplaced caps; the standoff target is outside the IC", "[place][fixture]") {
  const std::string path = std::string(TM_SOURCE_DIR) + "/bench/data/freerouting/scripts/benchmark/fixtures/PCBench/ice40_stm32_fsmc_test_pcb_fsmc_ice40/unrouted.kicad_pcb";
  if (!std::filesystem::exists(path)) SKIP("fixture missing: " + path);
  const auto lb = io::read_board_file(path);
  const auto rules = io::read_design_rules(path);
  // (cap part, IC part, IC-side offset) of every decoupling tie.
  auto ties = [](const Problem& p) {
    std::vector<std::tuple<int, int, Point>> v;
    for (const auto& n : p.nets)
      if (n.affinity && n.name.starts_with("~decap ")) {
        const Pin& a = p.pins[z(n.pins[0])];
        const Pin& c = p.pins[z(n.pins[1])];
        v.emplace_back(a.part, c.part, c.off[0]);
      }
    return v;
  };
  ExtractOptions on, off;
  CHECK_FALSE(off.decap_spread);  // off by default
  on.decap_spread = true;
  on.decap_standoff = 0;
  // A real placement: the caps are on the board, so nothing changes.
  CHECK(ties(extract(lb.board, rules, path, on)) == ties(extract(lb.board, rules, path, off)));
  // From scratch: the ties are spread, over more distinct IC pins than nearest-pin gives.
  on.scratch = off.scratch = true;
  const Problem ps = extract(lb.board, rules, path, on), pn = extract(lb.board, rules, path, off);
  const auto ts = ties(ps), tn = ties(pn);
  REQUIRE(ts.size() == tn.size());
  REQUIRE(!ts.empty());
  auto distinct = [](const std::vector<std::tuple<int, int, Point>>& v) {
    std::set<std::pair<int, std::pair<Coord, Coord>>> s;
    for (const auto& [c, ic, o] : v) s.insert({ic, {o.x, o.y}});
    return s.size();
  };
  CHECK(distinct(ts) >= distinct(tn));
  // With a standoff, a tie to an IC of 48+ pads ends that far outside the IC's body on one axis, inside its span on the other.
  ExtractOptions so = on;
  so.decap_standoff = 2 * MM;
  // Off (the default) is the old behaviour whatever the standoff.
  ExtractOptions off_so = off;
  off_so.decap_standoff = 2 * MM;
  CHECK(ties(extract(lb.board, rules, path, off_so)) == tn);
  const Problem pso = extract(lb.board, rules, path, so);
  int big = 0;
  for (const auto& [c, ic, o] : ties(pso)) {
    const Part& pt = pso.parts[z(ic)];
    if (static_cast<int>(lb.board.footprints[z(pt.fp)].pads.size()) < kDecapStandoffPins) continue;
    ++big;
    const Box& bx = pt.geom[0].body;
    const bool on_x = o.x == bx.x1 + 2 * MM || o.x == bx.x0 - 2 * MM;
    const bool on_y = o.y == bx.y1 + 2 * MM || o.y == bx.y0 - 2 * MM;
    CHECK(on_x != on_y);
    if (on_x) CHECK((o.y >= bx.y0 && o.y <= bx.y1));
    if (on_y) CHECK((o.x >= bx.x0 && o.x <= bx.x1));
  }
  CHECK(big > 0);
}

TEST_CASE("component-rule proximity pseudo-nets are objective only and skip D25-tied parts", "[place][fixture][crules]") {
  const std::string path = std::string(TM_SOURCE_DIR) + "/bench/data/freerouting/scripts/benchmark/fixtures/PCBench/1Bitsy_1bitsy/unrouted.kicad_pcb";
  if (!std::filesystem::exists(path)) SKIP("fixture missing: " + path);
  const auto lb = io::read_board_file(path);
  const auto rules = io::read_design_rules(path);
  const auto& cat = crules::builtin_catalogue();
  const auto det = crules::detect(lb.board, cat);
  ExtractOptions eo;
  for (const auto& a : crules::placement_affinities(lb.board, cat, det, crules::Mode::Soft)) eo.affinities.push_back({a.pad_a, a.pad_b, a.weight, a.name});
  REQUIRE(!eo.affinities.empty());
  const Problem off = extract(lb.board, rules, path);
  const Problem on = extract(lb.board, rules, path, eo);
  int extra = 0, xtal = 0;
  for (std::size_t n = off.nets.size(); n < on.nets.size(); ++n) {
    const auto& net = on.nets[n];
    REQUIRE(net.affinity);
    CHECK_FALSE(net.signal);
    REQUIRE(net.pins.size() == 2);
    CHECK(on.pins[z(net.pins[0])].part != on.pins[z(net.pins[1])].part);
    // No part D25 already tied is pulled again.
    const std::string& sat = on.parts[z(on.pins[z(net.pins[0])].part)].ref;
    for (const auto& m : off.nets)
      if (m.affinity) CHECK(off.parts[z(off.pins[z(m.pins[0])].part)].ref != sat);
    xtal += net.name.starts_with("~XTAL-") ? 1 : 0;
    ++extra;
  }
  CHECK(extra > 0);
  CHECK(xtal > 0);
  CHECK(extra <= static_cast<int>(eo.affinities.size()));
  const Placement a = Placement::initial(on), b = Placement::initial(off);
  CHECK(total_hpwl(on, a) == total_hpwl(off, b));
  CHECK(count_crossings(on, a) == count_crossings(off, b));
  CHECK(weighted_hpwl(on, a) > weighted_hpwl(off, b));
}

// ---- Connector edge pulls (doc 15 CONN-01, --edge-attraction) ---------------------------------------------------

namespace {

// One-pin pseudo-net from a pin at `off` of `part` to the vertical line x = ax (or horizontal y = ay).
void add_pull(Problem& p, int part, Point off, bool vertical, Coord at, int weight) {
  add_net(p, {{part, off}}, weight);
  PNet& n = p.nets.back();
  n.name = "~pull " + std::to_string(part);
  n.signal = false;
  n.affinity = true;
  if (vertical) n.has_ax = true, n.ax = at;
  else n.has_ay = true, n.ay = at;
}

}  // namespace

TEST_CASE("edge pulls: one-pin anchored nets, exact incremental cost, objective only", "[place][crules]") {
  const Problem base = random_problem(40, 77, 35 * MM);
  Problem p = base;
  std::vector<int> pulled;
  for (std::size_t i = 0; i < p.parts.size() && pulled.size() < 6; ++i)
    if (p.parts[i].movable) pulled.push_back(static_cast<int>(i));
  for (std::size_t k = 0; k < pulled.size(); ++k)  // alternate left edge (x = 0) and top edge (y = 0)
    add_pull(p, pulled[k], {0, 0}, k % 2 == 0, 0, 4 * kSignalWeight);
  // HPWL of a pull = distance of the pin to the line on its axis.
  const Placement s = Placement::initial(p);
  for (std::size_t k = 0; k < pulled.size(); ++k) {
    const int n = static_cast<int>(base.nets.size() + k);
    const Point at = s.pin(p, p.nets[z(n)].pins[0]);
    CHECK(net_hpwl(p, s, n) == (k % 2 == 0 ? at.x : at.y));
  }
  // Reported wirelength and crossings ignore the pulls; the objective counts them.
  CHECK(total_hpwl(p, s) == total_hpwl(base, Placement::initial(base)));
  CHECK(count_crossings(p, s) == count_crossings(base, Placement::initial(base)));
  CHECK(weighted_hpwl(p, s) > weighted_hpwl(base, Placement::initial(base)));
  // The annealer's incremental cost stays exact (independent runs, tempering, LNS) and the result is deterministic.
  PlaceOptions o;
  o.threads = 2;
  o.runs = 2;
  o.effort = 0.5;
  Placement a = Placement::initial(p), b = Placement::initial(p);
  const PlaceReport ra = tmk::place::place(p, a, o);
  tmk::place::place(p, b, o);
  CHECK(ra.legal);
  CHECK(a.pos == b.pos);
  CHECK(ra.anneal.cost == anneal_cost(p, a, o.alpha_cross_mm));
  o.tempering = true;  // (lns_polish runs after the annealer and is checked through lns_improve below)
  Placement t = Placement::initial(p);
  const PlaceReport rt = tmk::place::place(p, t, o);
  CHECK(rt.anneal.cost == anneal_cost(p, t, o.alpha_cross_mm));
  Placement start = Placement::initial(p);
  legalise(p, start, false);
  AnnealOptions ao;
  ao.lns_window = 6;
  ao.exact_window = 3;
  const LnsResult r = lns_improve(p, start, ao, 40);
  CHECK(r.cost_before == anneal_cost(p, start, ao.alpha_cross_mm));
  CHECK(r.cost_after == anneal_cost(p, r.pl, ao.alpha_cross_mm));
  CHECK(r.cost_after <= r.cost_before);
  // The pulls work: the pulled parts end up closer to their edges than without them.
  Placement free_pl = Placement::initial(base);
  o.tempering = false;
  tmk::place::place(base, free_pl, o);
  Coord with = 0, without = 0;
  for (std::size_t k = 0; k < pulled.size(); ++k) {
    with += k % 2 == 0 ? a.pos[z(pulled[k])].x : a.pos[z(pulled[k])].y;
    without += k % 2 == 0 ? free_pl.pos[z(pulled[k])].x : free_pl.pos[z(pulled[k])].y;
  }
  CHECK(with < without);
  // The HPWL lower bound ignores the pulls, so it stays a lower bound of the objective.
  CHECK(ra.after.whpwl >= ra.lb_any_rot);
}

TEST_CASE("edge pulls from component rules: movable connectors only, objective only", "[place][fixture][crules]") {
  const std::string path = std::string(TM_SOURCE_DIR) + "/bench/data/freerouting/scripts/benchmark/fixtures/PCBench/1Bitsy_1bitsy/unrouted.kicad_pcb";
  if (!std::filesystem::exists(path)) SKIP("fixture missing: " + path);
  const auto lb = io::read_board_file(path);
  const auto rules = io::read_design_rules(path);
  const auto& cat = crules::builtin_catalogue();
  const auto det = crules::detect(lb.board, cat);
  CHECK(crules::edge_attractions(lb.board, cat, det, crules::Mode::Report).empty());
  const auto pulls = crules::edge_attractions(lb.board, cat, det, crules::Mode::Soft);
  REQUIRE(!pulls.empty());
  std::set<int> fps;
  for (const auto& e : pulls) {
    CHECK(fps.insert(e.footprint).second);  // once per footprint
    CHECK_FALSE(lb.board.footprints[z(e.footprint)].locked);
    CHECK(lb.board.footprints[z(e.footprint)].lib_id.find("Pin_Header") == std::string::npos);
    CHECK_FALSE(e.body.empty());
  }
  ExtractOptions eo;
  eo.fix_edge_connectors = false;  // make every connector movable so pulls are added
  for (const auto& e : pulls) eo.edge_pulls.push_back({e.footprint, e.body, e.weight, e.name});
  ExtractOptions plain;
  plain.fix_edge_connectors = false;
  const Problem off = extract(lb.board, rules, path, plain);
  const Problem on = extract(lb.board, rules, path, eo);
  int added = 0;
  for (std::size_t n = off.nets.size(); n < on.nets.size(); ++n) {
    const auto& net = on.nets[n];
    CHECK(net.affinity);
    CHECK_FALSE(net.signal);
    CHECK(net.pins.size() == 1);
    CHECK(net.has_ax != net.has_ay);
    CHECK(on.parts[z(on.pins[z(net.pins[0])].part)].movable);
    ++added;
  }
  CHECK(added > 0);
  CHECK(added <= static_cast<int>(pulls.size()));
  const Placement a = Placement::initial(on), b = Placement::initial(off);
  CHECK(total_hpwl(on, a) == total_hpwl(off, b));
  CHECK(count_crossings(on, a) == count_crossings(off, b));
}

// ---- M8: routability term, parallel tempering, LNS, exact windows, ECO, routability loop -----------------------

namespace {

bool all_legal(const Problem& p, const Placement& pl) {
  const Violations v = check_all(p, pl);
  return v.overlaps == 0 && v.outside == 0;
}

// A legal start: the random problem legalised.
Placement legal_start(const Problem& p) {
  Placement pl = Placement::initial(p);
  legalise(p, pl, false);
  return pl;
}

// A synthetic router: each net is one connection, routed when its HPWL is at most `limit`.
RouteFn fake_router(const Problem& p, Coord limit, int* calls = nullptr) {
  return [&p, limit, calls](const Placement& pl) {
    if (calls) ++*calls;
    RouteEval e;
    e.ok = true;
    for (std::size_t n = 0; n < p.nets.size(); ++n) {
      if (p.nets[n].pins.size() < 2) continue;
      ++e.connections;
      if (net_hpwl(p, pl, static_cast<int>(n)) <= limit) {
        ++e.routed;
        continue;
      }
      RouteEval::Failure f;
      f.net = p.nets[n].name;
      f.part_a = p.pins[z(p.nets[n].pins[0])].part;
      f.part_b = p.pins[z(p.nets[n].pins[1])].part;
      f.a = pl.pin(p, p.nets[n].pins[0]);
      f.b = pl.pin(p, p.nets[n].pins[1]);
      e.failed.push_back(f);
    }
    return e;
  };
}

}  // namespace

TEST_CASE("RUDY map: the pins of ties do not count, in a move as from scratch", "[place][m8]") {
  Problem p = random_problem(40, 31, 30 * MM);
  for (int k = 0; k < 12; k += 2) {  // a tie is a net of two pins that stands for a wish, not for a wire
    add_net(p, {{k, {0, 0}}, {k + 1, {0, 0}}}, 5);
    p.nets.back().affinity = true;
  }
  CongestionMap m = make_congestion_map(p);
  scale_bins(m, {{15 * MM, 15 * MM}}, 40 * MM, 0.01);  // full everywhere, so each pin shows
  AnnealOptions o;
  o.runs = 2;
  o.threads = 2;
  o.effort = 0.3;
  o.beta_congestion = 2.0;
  o.congestion = &m;
  const AnnealResult r = anneal(p, legal_start(p), o);
  CHECK(r.overflow > 0);
  CHECK(r.overflow == rudy_overflow(p, r.pl, m));
  CHECK(r.cost == anneal_cost(p, r.pl, o.alpha_cross_mm, o.beta_congestion, &m));
}

TEST_CASE("RUDY map: capacity inside the outline, scaling, incremental demand equals the reference", "[place][m8]") {
  Problem p = random_problem(40, 31, 30 * MM);
  CongestionMap m = make_congestion_map(p);
  std::int64_t cap = 0;
  for (auto c : m.cap) cap += c;
  CHECK(cap > 0);
  const Placement pl = legal_start(p);
  const auto d = rudy_demand(p, pl, m);
  std::int64_t total = 0;
  for (auto v : d) total += v;
  CHECK(total > 0);
  // Shrinking capacity can only raise the overflow.
  const auto o0 = rudy_overflow(p, pl, m);
  scale_bins(m, {{15 * MM, 15 * MM}}, 5 * MM, 0.1);
  CHECK(rudy_overflow(p, pl, m) >= o0);
  // The annealer's incremental cost with the routability term equals the from-scratch cost.
  AnnealOptions o;
  o.runs = 2;
  o.threads = 2;
  o.effort = 0.3;
  o.refine = true;
  o.beta_congestion = 2.0;
  o.congestion = &m;
  const AnnealResult r = anneal(p, pl, o);
  CHECK(r.cost == anneal_cost(p, r.pl, o.alpha_cross_mm, o.beta_congestion, &m));
  CHECK(r.overflow == rudy_overflow(p, r.pl, m));
  CHECK(all_legal(p, r.pl));
}

TEST_CASE("parallel tempering: legal, exact cost, identical for any thread count", "[place][m8]") {
  Problem p = random_problem(45, 41, 35 * MM);
  const Placement start = legal_start(p);
  AnnealOptions o;
  o.runs = 4;
  o.effort = 0.2;
  o.tempering = true;
  o.lns_rate = 0.01;
  o.threads = 1;
  const AnnealResult a = anneal(p, start, o);
  o.threads = 4;
  const AnnealResult b = anneal(p, start, o);
  o.threads = 3;
  const AnnealResult c = anneal(p, start, o);
  o.threads = 16;  // more threads than replicas (clamped)
  const AnnealResult d = anneal(p, start, o);
  CHECK(a.pl.pos == d.pl.pos);
  // P2 (doc 14): fixed parts never move.
  for (std::size_t i = 0; i < p.parts.size(); ++i)
    if (!p.parts[i].movable) CHECK(a.pl.pos[i] == start.pos[i]);
  CHECK(a.pl.pos == b.pl.pos);
  CHECK(a.pl.rot == b.pl.rot);
  CHECK(a.pl.pos == c.pl.pos);
  CHECK(a.cost == b.cost);
  CHECK(a.exchanges_tried > 0);
  CHECK(a.exchanges_accepted == b.exchanges_accepted);
  CHECK(a.lns_tried > 0);
  CHECK(all_legal(p, a.pl));
  CHECK(a.cost == anneal_cost(p, a.pl, o.alpha_cross_mm));
  CHECK(a.cost <= anneal_cost(p, start, o.alpha_cross_mm));
  // The whole pipeline with tempering is deterministic across thread counts too.
  PlaceOptions po;
  po.tempering = true;
  po.runs = 4;
  po.effort = 0.1;
  po.lns_polish = 20;
  po.threads = 1;
  Placement x = Placement::initial(p), y = Placement::initial(p);
  const PlaceReport rx = tmk::place::place(p, x, po);
  po.threads = 4;
  tmk::place::place(p, y, po);
  CHECK(rx.legal);
  CHECK(x.pos == y.pos);
  CHECK(x.rot == y.rot);
}

TEST_CASE("LNS never worsens the cost and keeps the placement legal", "[place][m8]") {
  for (std::uint64_t s = 1; s <= 3; ++s) {
    Problem p = random_problem(40, 50 + s, 30 * MM);
    const Placement start = legal_start(p);
    CongestionMap m = make_congestion_map(p);
    AnnealOptions o;
    o.seed = s;
    o.lns_window = 8;
    o.exact_window = 3;
    o.beta_congestion = s == 2 ? 1.0 : 0.0;
    o.congestion = &m;
    const LnsResult r = lns_improve(p, start, o, 60);
    CHECK(r.tried == 60);
    CHECK(r.cost_after <= r.cost_before);
    CHECK(r.cost_before == anneal_cost(p, start, o.alpha_cross_mm, o.beta_congestion, &m));
    CHECK(r.cost_after == anneal_cost(p, r.pl, o.alpha_cross_mm, o.beta_congestion, &m));
    CHECK(all_legal(p, r.pl));
    if (s == 1) CHECK(r.improved > 0);
    // Deterministic.
    const LnsResult r2 = lns_improve(p, start, o, 60);
    CHECK(r2.pl.pos == r.pl.pos);
  }
}

TEST_CASE("exact window: the bound also holds for held ties", "[place][m8]") {
  Problem p = random_problem(30, 61, 25 * MM);
  const auto wires = p.nets.size();
  for (int i = 4; i < 32; i += 2) {  // part i is to be near the far part or near its neighbour, whichever is closer: the two pins' box is no bound
    add_net(p, {{i, {0, 0}}, {(i + 17) % 30, {0, 0}}}, 400);
    auto& n = p.nets.back();
    n.affinity = true;
    Pin alt = p.pins.back();
    alt.part = i + 1;
    n.alt_pins.push_back(static_cast<int>(p.pins.size()));
    p.parts[z(alt.part)].pins.push_back(static_cast<int>(p.pins.size()));
    p.pins.push_back(alt);
  }
  CHECK(p.nets.size() > wires);
  const Placement start = legal_start(p);
  AnnealOptions o;
  o.alpha_cross_mm = 0;  // no crossings: nothing but the wire length in the bound
  for (int seed_part = 4; seed_part < 34; seed_part += 3) {
    std::vector<int> w;
    for (int i = seed_part; i < seed_part + 4 && z(i) < p.parts.size(); ++i) w.push_back(i);
    Placement a = start, b = start;
    const WindowResult ra = solve_window(p, a, w, o, true);
    const WindowResult rb = solve_window(p, b, w, o, false);
    CHECK(ra.proven);
    CHECK(rb.proven);
    CHECK(ra.cost_after == rb.cost_after);
  }
}

TEST_CASE("exact window: branch and bound equals full enumeration and never worsens", "[place][m8]") {
  Problem p = random_problem(30, 61, 25 * MM);
  const Placement start = legal_start(p);
  AnnealOptions o;
  int improved = 0;
  for (int seed_part = 4; seed_part < 34; seed_part += 6) {
    std::vector<int> w;
    for (int i = seed_part; i < seed_part + 4 && z(i) < p.parts.size(); ++i) w.push_back(i);
    Placement a = start, b = start;
    const WindowResult ra = solve_window(p, a, w, o, true);
    const WindowResult rb = solve_window(p, b, w, o, false);
    CHECK(ra.proven);
    CHECK(rb.proven);
    CHECK(ra.cost_after == rb.cost_after);  // the bound only prunes, it never changes the optimum
    CHECK(ra.leaves <= rb.leaves);
    CHECK(ra.cost_after <= ra.cost_before);
    CHECK(ra.cost_after == anneal_cost(p, a, o.alpha_cross_mm));
    CHECK(all_legal(p, a));
    // Parts outside the window do not move.
    for (std::size_t i = 0; i < p.parts.size(); ++i)
      if (std::find(w.begin(), w.end(), static_cast<int>(i)) == w.end()) CHECK(a.pos[i] == start.pos[i]);
    improved += ra.improved ? 1 : 0;
  }
  CHECK(improved > 0);
}

TEST_CASE("ECO: only improving moves, locked parts never move, legal", "[place][m8]") {
  Problem p = random_problem(35, 71, 30 * MM);
  Placement start = legal_start(p);
  // Lock a third of the movable parts (as a KiCad lock would).
  std::vector<int> locked;
  for (std::size_t i = 0; i < p.parts.size(); ++i)
    if (p.parts[i].movable && i % 3 == 0) {
      p.parts[i].movable = false;
      locked.push_back(static_cast<int>(i));
    }
  int calls = 0;
  const RouteFn route = fake_router(p, 12 * MM, &calls);
  const RouteEval e0 = route(start);
  REQUIRE(e0.unrouted() > 0);
  EcoOptions o;
  o.rounds = 4;
  o.candidates = 6;
  const EcoResult r = eco_place(p, start, e0, o, route);
  CHECK(r.eval.unrouted() <= e0.unrouted());
  CHECK(r.committed == static_cast<int>(r.moves.size()));
  if (r.committed > 0) CHECK(r.eval.unrouted() < e0.unrouted());
  CHECK(r.routes <= o.rounds * o.candidates);
  for (int i : locked) {
    CHECK(r.pl.pos[z(i)] == start.pos[z(i)]);
    CHECK(r.pl.rot[z(i)] == start.rot[z(i)]);
  }
  CHECK(all_legal(p, r.pl));
  // The reported result is what the router says about the returned placement.
  CHECK(route(r.pl).unrouted() == r.eval.unrouted());
  // Deterministic.
  const EcoResult r2 = eco_place(p, start, e0, o, route);
  CHECK(r2.pl.pos == r.pl.pos);
  // P8 (doc 14): one round moves at most one part (two for a swap), and only a part near a failed connection.
  o.rounds = 1;
  const EcoResult r1 = eco_place(p, start, e0, o, route);
  std::vector<int> moved;
  for (std::size_t i = 0; i < p.parts.size(); ++i)
    if (r1.pl.pos[i] != start.pos[i] || r1.pl.rot[i] != start.rot[i]) moved.push_back(static_cast<int>(i));
  CHECK(moved.size() <= 2);
  int near_count = 0;
  for (int i : moved) {
    bool close = false;
    const Box& g = p.parts[z(i)].geom[start.rot[z(i)]].body;
    const Box body{g.x0 + start.pos[z(i)].x, g.y0 + start.pos[z(i)].y, g.x1 + start.pos[z(i)].x, g.y1 + start.pos[z(i)].y};
    for (const auto& f : e0.failed) {
      Box fb;
      fb.add(f.a);
      fb.add(f.b);
      close |= f.part_a == i || f.part_b == i || fb.inflated(o.corridor).intersects(body);
    }
    near_count += close ? 1 : 0;
  }
  // A swap partner need not be near (it takes the near part's place); at least one moved part must be.
  if (!moved.empty()) CHECK(near_count >= 1);
}

TEST_CASE("P5: byte-identical board for 1, 3 and 16 threads (tempering + LNS + RUDY, refine)", "[place][m8][fixture]") {
  const std::string path = std::string(TM_SOURCE_DIR) + "/bench/data/freerouting/scripts/benchmark/fixtures/PCBench/1Bitsy_1bitsy/unrouted.kicad_pcb";
  if (!std::filesystem::exists(path)) SKIP("fixture missing: " + path);
  const auto rules = io::read_design_rules(path);
  std::vector<std::string> out;
  for (int threads : {1, 3, 16}) {
    auto lb = io::read_board_file(path);
    ExtractOptions eo;
    eo.default_clearance = 0;
    const Problem p = extract(lb.board, rules, path, eo);
    Placement pl = Placement::initial(p);
    PlaceOptions o;
    o.mode = "refine";
    o.runs = 4;
    o.threads = threads;
    o.effort = 0.3;
    o.tempering = true;
    o.lns_rate = 0.02;
    o.beta_congestion = 1.0;
    const PlaceReport r = tmk::place::place(p, pl, o);
    CHECK(r.legal);
    for (std::size_t i = 0; i < p.parts.size(); ++i)
      if (!p.parts[i].movable) CHECK((pl.pos[i] == p.parts[i].pos0 && pl.rot[i] == 0));  // P2
    io::BoardEditor ed(lb, 1);
    for (std::size_t i = 0; i < p.parts.size(); ++i)
      if (pl.pos[i] != p.parts[i].pos0 || pl.rot[i] != 0)
        ed.move_footprint(static_cast<std::size_t>(p.parts[i].fp), pl.pos[i], p.parts[i].angle0 + 90.0 * pl.rot[i]);
    out.push_back(ed.write());
  }
  CHECK(out[0] == out[1]);
  CHECK(out[0] == out[2]);
}

TEST_CASE("routability loop: never worse than its best seed, locked parts fixed", "[place][m8]") {
  Problem p = random_problem(30, 81, 30 * MM);
  for (std::size_t i = 0; i < p.parts.size(); ++i)
    if (p.parts[i].movable && i % 4 == 0) p.parts[i].movable = false;
  const Placement start = legal_start(p);
  const RouteFn route = fake_router(p, 10 * MM);
  LoopOptions o;
  o.place.threads = 2;
  o.place.runs = 2;
  o.place.effort = 0.3;
  o.rounds = 2;
  o.eco_candidates = 3;
  std::vector<Candidate> seeds{{"input", start, {}, 0}};
  const LoopResult r = routability_loop(p, seeds, o, route);
  REQUIRE(!r.tried.empty());
  CHECK(r.best.eval.unrouted() <= r.tried.front().eval.unrouted());
  for (const auto& t : r.tried) CHECK(t.eval.ok);
  CHECK(all_legal(p, r.best.pl));
  for (std::size_t i = 0; i < p.parts.size(); ++i)
    if (!p.parts[i].movable) CHECK(r.best.pl.pos[i] == start.pos[i]);
  CHECK(route(r.best.pl).unrouted() == r.best.eval.unrouted());
}

TEST_CASE("routability loop: with absolute seed legality illegal seeds are reference only unless the input is accepted as it is", "[place][m8]") {
  Problem p = random_problem(30, 83, 30 * MM);
  const Placement legal = legal_start(p);
  // Overlapping parts give the fake router the shortest wires.
  Placement piled = legal;
  for (std::size_t i = 0; i < p.parts.size(); ++i)
    if (p.parts[i].movable) piled.pos[i] = Point{15 * MM, 15 * MM};
  REQUIRE(measure(p, piled).overlaps > 0);
  const RouteFn route = fake_router(p, 10 * MM);
  REQUIRE(route(piled).unrouted() < route(legal).unrouted());
  LoopOptions o;
  o.place.threads = 2;
  o.place.runs = 2;
  o.place.effort = 0.3;
  o.rounds = 1;
  o.eco_candidates = 2;
  {
    // Default: the input is compared as it is, conflicts and all, and wins on routing.
    const LoopResult r = routability_loop(p, {{"input", piled, {}, 0}, {"legal", legal, {}, 0}}, o, route);
    CHECK(r.tried.front().label == "input");
    CHECK_FALSE(r.tried.front().legal);
    CHECK(r.best.eval.unrouted() <= route(piled).unrouted());  // the incumbent started from the input, not from "legal"
    CHECK(r.best.eval.unrouted() < route(legal).unrouted());
  }
  o.absolute_seed_legality = true;  // --repair-input
  {
    const LoopResult r = routability_loop(p, {{"input", piled, {}, 0}, {"legal", legal, {}, 0}}, o, route);
    REQUIRE(r.tried.size() >= 2);
    CHECK_FALSE(r.tried.front().legal);
    CHECK(r.best.legal);
    CHECK(r.best.label != "input");
    CHECK(all_legal(p, r.best.pl));
  }
  {
    // With no legal seed, return the input without improving it.
    const LoopResult r = routability_loop(p, {{"input", piled, {}, 0}}, o, route);
    CHECK(r.best.label == "input");
    CHECK_FALSE(r.best.legal);
    CHECK(r.rounds == 0);
    CHECK(r.best.pl.pos == piled.pos);
  }
  {
    // The no-repair exception admits the first seed despite its conflicts.
    LoopOptions oa = o;
    oa.accept_first_seed_conflicts = true;
    const LoopResult r = routability_loop(p, {{"input", piled, {}, 0}, {"legal", legal, {}, 0}}, oa, route);
    CHECK(r.best.label == "input");
    CHECK_FALSE(r.best.legal);
  }
}

TEST_CASE("placement closure: only improving trials kept, locked parts fixed, legal, deterministic, learns", "[place][closure]") {
  Problem p = random_problem(30, 81, 30 * MM);
  std::vector<int> locked;
  for (std::size_t i = 0; i < p.parts.size(); ++i)
    if (p.parts[i].movable && i % 4 == 0) {
      p.parts[i].movable = false;
      locked.push_back(static_cast<int>(i));
    }
  const Placement start = legal_start(p);
  int calls = 0;
  const RouteFn route = fake_router(p, 10 * MM, &calls);
  const RouteEval e0 = route(start);
  REQUIRE(e0.unrouted() > 0);
  ClosureOptions o;
  o.max_routes = 25;
  o.stall = 4;
  o.place.threads = 2;
  o.place.runs = 2;
  o.place.effort = 0.3;
  int radical_calls = 0;
  o.radical = [&](int k) -> std::optional<Placement> {  // a "whole-board placement": the start legalised again with another seed
    ++radical_calls;
    if (k >= 2) return std::nullopt;
    PlaceOptions po;
    po.mode = "refine";
    po.seed = 100 + static_cast<std::uint64_t>(k);
    po.threads = 2;
    po.runs = 2;
    po.effort = 0.3;
    Placement x = start;
    return tmk::place::place(p, x, po).legal ? x : Placement{};
  };
  calls = 0;
  const ClosureResult r = placement_closure(p, start, e0, o, route);
  CHECK(r.routes == calls);
  CHECK(r.routes <= o.max_routes);
  CHECK(r.eval.unrouted() <= e0.unrouted());
  CHECK(route(r.pl).unrouted() == r.eval.unrouted());  // the reported result is the router's on the returned placement
  CHECK(all_legal(p, r.pl));
  for (int i : locked) {
    CHECK(r.pl.pos[z(i)] == start.pos[z(i)]);
    CHECK(r.pl.rot[z(i)] == start.rot[z(i)]);
  }
  // Each kept trial strictly improves on the one before; statistics add up.
  int last = e0.unrouted(), pulls = 0, wins = 0;
  for (const auto& t : r.trials)
    if (t.accepted) {
      CHECK(t.after < t.before);
      CHECK(t.before == last);
      last = t.after;
    }
  CHECK(last == r.eval.unrouted());
  for (const auto& s : r.stats) {
    pulls += s.pulls;
    wins += s.wins;
  }
  CHECK(wins == r.accepted);
  CHECK(pulls >= r.routes);
  if (r.eval.unrouted() > 0) CHECK((r.stop == "route budget" || r.stop == "no candidates"));
  else CHECK(r.stop == "complete");
  // Deterministic.
  const ClosureResult r2 = placement_closure(p, start, e0, o, route);
  CHECK(r2.pl.pos == r.pl.pos);
  CHECK(r2.pl.rot == r.pl.rot);
  CHECK(r2.trials.size() == r.trials.size());
  // A complete input is returned as it is, without a route.
  RouteEval done = e0;
  done.routed = done.connections;
  done.failed.clear();
  calls = 0;
  CHECK(placement_closure(p, start, done, o, route).routes == 0);
  CHECK(calls == 0);
  // A learned prior that says only "rotate" pays steers the first trial there.
  ArmTable prior{};
  for (auto& a : prior) a = {50, 0};
  prior[kRotate] = {50, 40};
  o.prior = &prior;
  o.max_routes = 1;
  const ClosureResult r3 = placement_closure(p, start, e0, o, route);
  REQUIRE(r3.trials.size() == 1);
  CHECK(r3.trials[0].arm == kRotate);
}

TEST_CASE("placement closure: a start with overlaps gets no new one (a moved part must be conflict-free)", "[place][closure]") {
  Problem p = random_problem(30, 81, 30 * MM);
  Placement bad = legal_start(p);
  // Overlap pairs of movable parts, as hand placements often have in the placer's conservative model.
  int made = 0;
  for (std::size_t i = 0; i + 1 < p.parts.size() && made < 4; i += 2)
    if (p.parts[i].movable && p.parts[i + 1].movable) {
      bad.pos[i] = bad.pos[i + 1];
      ++made;
    }
  REQUIRE(measure(p, bad).overlaps > 0);
  const RouteFn route = fake_router(p, 10 * MM);
  const RouteEval e0 = route(bad);
  REQUIRE(e0.unrouted() > 0);
  ClosureOptions o;
  o.max_routes = 20;
  o.place.threads = 2;
  o.place.runs = 2;
  o.place.effort = 0.3;
  const ClosureResult r = placement_closure(p, bad, e0, o, route);
  const Metrics m = measure(p, r.pl, &bad);
  CHECK(m.new_overlaps == 0);
  CHECK(m.new_outside == 0);
}

TEST_CASE("placement closure: the stall rule escalates to a radical trial", "[place][closure]") {
  Problem p = random_problem(30, 81, 30 * MM);
  const Placement start = legal_start(p);
  // A router that never improves: every trial fails, so after `stall` trials a radical arm must be chosen.
  const RouteFn fixed = fake_router(p, 10 * MM);
  const RouteEval e0 = fixed(start);
  REQUIRE(e0.unrouted() > 0);
  const RouteFn never = [&](const Placement&) { return e0; };
  ClosureOptions o;
  o.max_routes = 6;
  o.stall = 3;
  o.radical = [&](int) -> std::optional<Placement> { return start; };
  const ClosureResult r = placement_closure(p, start, e0, o, never);
  REQUIRE(r.trials.size() >= 4);
  for (int i = 0; i < 3; ++i) CHECK_FALSE(r.trials[z(i)].forced);
  CHECK(r.trials[3].forced);
  CHECK((r.trials[3].arm == kWindow || r.trials[3].arm == kReplace));
  CHECK(r.accepted == 0);
  CHECK(r.pl.pos == start.pos);
}

TEST_CASE("minimal repair: only parts in a conflict move, and the result is legal", "[place][m8]") {
  Problem p = random_problem(30, 85, 30 * MM);
  const Placement legal = legal_start(p);
  // Drop two movable parts onto two others: four parts in conflict, the rest untouched.
  std::vector<int> mov;
  for (std::size_t i = 0; i < p.parts.size(); ++i)
    if (p.parts[i].movable) mov.push_back(static_cast<int>(i));
  REQUIRE(mov.size() >= 4);
  Placement bad = legal;
  bad.pos[z(mov[0])] = legal.pos[z(mov[1])];
  bad.pos[z(mov[2])] = legal.pos[z(mov[3])];
  const Metrics before = measure(p, bad);
  REQUIRE(before.overlaps > 0);
  std::set<std::string> in_conflict;
  for (const auto& c : before.conflicts) {
    const auto slash = c.find('/');
    in_conflict.insert(c.substr(0, slash));
    in_conflict.insert(c.substr(slash + 1));
  }
  int moved = -1;
  const auto rep = repaired(p, bad, &moved);
  REQUIRE(rep.has_value());
  CHECK(all_legal(p, *rep));
  CHECK(moved >= 1);
  for (std::size_t i = 0; i < p.parts.size(); ++i)
    if (!in_conflict.count(p.parts[i].ref)) {
      CHECK(rep->pos[i] == bad.pos[i]);
      CHECK(rep->rot[i] == bad.rot[i]);
    }
  // Legal input needs no repair.
  const auto same = repaired(p, legal, &moved);
  REQUIRE(same.has_value());
  CHECK(same->pos == legal.pos);
  CHECK(moved == 0);
}

// ---- Side assignment (doc 04 §3 C/E, D48) ----------------------------------------------------------------------

namespace {

ExtractOptions flip_options(const io::LoadedBoard& lb) {
  ExtractOptions eo;
  eo.flip = true;
  eo.flip_ok.assign(lb.board.footprints.size(), 0);
  for (std::size_t i = 0; i < lb.board.footprints.size(); ++i) eo.flip_ok[i] = io::flip_supported(lb, i) ? 1 : 0;
  return eo;
}

bool about(Point a, Point b, Coord tol = 2) { return std::llabs(a.x - b.x) <= tol && std::llabs(a.y - b.y) <= tol; }
bool about(const Box& a, const Box& b, Coord tol = 2) { return about(Point{a.x0, a.y0}, Point{b.x0, b.y0}, tol) && about(Point{a.x1, a.y1}, Point{b.x1, b.y1}, tol); }

}  // namespace

TEST_CASE("flip: the placer's mirrored geometry is what the KiCad writer produces", "[place][fixture][flip]") {
  for (const char* name : {"1Bitsy_1bitsy", "ChirpHardware_chirp"}) {
    const std::string path = std::string(TM_SOURCE_DIR) + "/bench/data/freerouting/scripts/benchmark/fixtures/PCBench/" + name + "/unrouted.kicad_pcb";
    if (!std::filesystem::exists(path)) SKIP("fixture missing: " + path);
    auto lb = io::read_board_file(path);
    const auto rules = io::read_design_rules(path);
    const ExtractOptions eo = flip_options(lb);
    const Problem p = extract(lb.board, rules, path, eo);
    REQUIRE(p.flippable_count() > 5);
    // Every flippable part to a flipped state (all four turns occur) at a shifted origin, written KiCad style.
    Placement pl = Placement::initial(p);
    io::BoardEditor ed(lb, 1);
    int k = 0;
    for (std::size_t i = 0; i < p.parts.size(); ++i) {
      const Part& pt = p.parts[i];
      if (!pt.may_flip()) {
        CHECK(pt.flip_reason.empty() == !pt.movable);  // a movable part that may not flip says why
        continue;
      }
      pl.rot[i] = static_cast<std::uint8_t>(kFlipBit | (k++ & 3));
      pl.pos[i] = pt.pos0 + Point{1'000'000, -2'000'000};
      ed.flip_footprint(static_cast<std::size_t>(pt.fp), pl.pos[i], pt.angle_of(pl.rot[i]));
    }
    // Read back (text round trip) and extract without flipping: each part's input state must equal our state.
    const auto b2 = io::read_board(sexpr::Document::parse(lb.doc.write()));
    const Problem q = extract(b2, rules, path);
    REQUIRE(q.parts.size() == p.parts.size());
    REQUIRE(q.pins.size() == p.pins.size());
    for (std::size_t i = 0; i < p.parts.size(); ++i) {
      const Part& a = p.parts[i];
      const Part& c = q.parts[i];
      if (!flipped(pl.rot[i])) continue;
      CHECK(c.side == 1 - a.side);
      CHECK(c.side == a.side_in(pl.rot[i]));
      CHECK(std::fmod(c.angle0 - a.angle_of(pl.rot[i]) + 720.0, 360.0) < 1e-6);
      const PartGeom& ga = a.geom[pl.rot[i]];
      const PartGeom& gc = c.geom[0];
      for (int s = 0; s < 2; ++s) {
        REQUIRE(ga.cy[z(s)].size() == gc.cy[z(s)].size());
        for (std::size_t j = 0; j < ga.cy[z(s)].size(); ++j) CHECK(about(ga.cy[z(s)][j].box, gc.cy[z(s)][j].box));
      }
      REQUIRE(ga.pads.size() == gc.pads.size());
      for (std::size_t j = 0; j < ga.pads.size(); ++j) CHECK(about(ga.pads[j].box, gc.pads[j].box));
      REQUIRE(ga.copper.size() == gc.copper.size());
      for (std::size_t j = 0; j < ga.copper.size(); ++j) {
        CHECK(about(ga.copper[j].s.box, gc.copper[j].s.box));
        CHECK(ga.copper[j].layers == gc.copper[j].layers);
      }
    }
    const Placement qi = Placement::initial(q);
    for (std::size_t j = 0; j < p.pins.size(); ++j)
      // Real pads only: decoupling ties pick the nearest IC pad of the input, which moved.
      if (flipped(pl.rot[z(p.pins[j].part)]) && !p.nets[z(p.pins[j].net)].affinity) {
        const Point u = pl.pin(p, static_cast<int>(j)), v = qi.pin(q, static_cast<int>(j));
        INFO(name << " " << p.parts[z(p.pins[j].part)].ref << " net " << p.nets[z(p.pins[j].net)].name << " " << u.x << "," << u.y << " vs " << v.x << "," << v.y);
        CHECK(about(u, v));
      }
  }
}

TEST_CASE("flip: legal, exact incremental cost with the via term, deterministic, only allowed parts flip", "[place][fixture][flip]") {
  const std::string path = std::string(TM_SOURCE_DIR) + "/bench/data/freerouting/scripts/benchmark/fixtures/PCBench/ChirpHardware_chirp/unrouted.kicad_pcb";
  if (!std::filesystem::exists(path)) SKIP("fixture missing: " + path);
  const auto lb = io::read_board_file(path);
  const auto rules = io::read_design_rules(path);
  ExtractOptions eo = flip_options(lb);
  const Problem p0 = extract(lb.board, rules, path, eo);
  std::string pinned;
  for (const auto& pt : p0.parts)
    if (pt.may_flip()) pinned = pt.ref;  // the user pins one part to its side (--keep-side)
  eo.keep_side = {pinned};
  const Problem p = extract(lb.board, rules, path, eo);
  std::vector<Placement> res;
  for (int threads : {1, 3}) {
    PlaceOptions o;
    o.mode = "full";
    o.runs = 3;
    o.threads = threads;
    o.effort = 0.3;
    o.flip = true;
    Placement pl = Placement::initial(p);
    const PlaceReport r = tmk::place::place(p, pl, o);
    CHECK(r.legal);
    CHECK(r.after.flipped > 0);
    CHECK(r.anneal.cost == anneal_cost(p, r.anneal.pl, o.alpha_cross_mm, 0, nullptr, o.via_mm));
    CHECK(r.after.whpwl >= r.lb_any_rot);  // the any-rotation bound covers both sides of flippable parts
    for (std::size_t i = 0; i < p.parts.size(); ++i) {
      const Part& pt = p.parts[i];
      if (!pt.may_flip()) CHECK_FALSE(flipped(pl.rot[i]));  // locked, fixed, through-hole, pinned (rule 6)
      if (!pt.movable) CHECK((pl.pos[i] == pt.pos0 && pl.rot[i] == 0));
      if (pt.ref == pinned) CHECK_FALSE(flipped(pl.rot[i]));
    }
    res.push_back(pl);
  }
  CHECK(res[0].pos == res[1].pos);
  CHECK(res[0].rot == res[1].rot);
}

TEST_CASE("flip: with no part allowed to flip, --flip changes nothing", "[place][flip]") {
  Problem p = random_problem(30, 5, 30 * MM);
  PlaceOptions o;
  o.runs = 2;
  o.threads = 2;
  o.effort = 0.3;
  Placement a = Placement::initial(p), b = Placement::initial(p);
  tmk::place::place(p, a, o);
  o.flip = true;
  tmk::place::place(p, b, o);
  CHECK(a.pos == b.pos);
  CHECK(a.rot == b.rot);
}

TEST_CASE("flip: swap states exchange absolute poses on either side", "[place][flip]") {
  Part a, b;
  a.angle0 = 0;
  b.angle0 = 90;  // dk = 1
  for (int sb = 0; sb < kStates; ++sb) {
    const int sa = swap_state(sb, 1);
    CHECK(flipped(sa) == flipped(sb));
    CHECK(std::fmod(a.angle_of(sa) - b.angle_of(sb) + 720.0, 360.0) == 0.0);
    const int back = swap_state(sa, -1);
    CHECK(std::fmod(b.angle_of(back) - a.angle_of(sa) + 720.0, 360.0) == 0.0);
  }
}

TEST_CASE("placement advice: strict parsing, locked parts refused, rotation states", "[place][advice]") {
  Problem p = board(30 * MM, 30 * MM);
  const int a = add_part(p, {10 * MM, 10 * MM}, MM, MM, {{0, 0}}, true);
  const int b = add_part(p, {20 * MM, 20 * MM}, MM, MM, {{0, 0}}, false);
  p.parts[z(b)].fixed_reason = "locked";
  p.parts[z(a)].angle0 = 90;
  const std::string ra = p.parts[z(a)].ref, rb = p.parts[z(b)].ref;
  const auto adv = parse_place_advice(R"({"version": 1, "note": "n", "seeds": [{"name": "s", "moves": [{"ref": ")" + ra +
                                          R"(", "at": [12.5, 9], "rotate": 270}]}], "eco": [{"ref": ")" + ra + R"(", "at": [11, 10]}]})", p);
  REQUIRE(adv.seeds.size() == 1);
  CHECK(adv.seeds[0].moves[0].pos == Point{12'500'000, 9'000'000});
  CHECK(adv.seeds[0].moves[0].rot == 2);  // 90 + 2 x 90
  CHECK(adv.eco[0].rot == 0);             // unchanged orientation
  CHECK(adv.note == "n");
  const Placement t = apply_seed(Placement::initial(p), adv.seeds[0]);
  CHECK(t.pos[z(a)] == Point{12'500'000, 9'000'000});
  CHECK(t.pos[z(b)] == p.parts[z(b)].pos0);
  auto refused = [&](const std::string& text, const std::string& needle) {
    try {
      parse_place_advice(text, p, "f.json");
    } catch (const std::runtime_error& e) {
      INFO(e.what());
      CHECK(std::string(e.what()).find(needle) != std::string::npos);
      return true;
    }
    return false;
  };
  CHECK(refused(R"({"version": 1, "eco": [{"ref": ")" + rb + R"(", "at": [1, 1]}]})", "may not move (locked)"));  // rule 6
  CHECK(refused(R"({"version": 1, "eco": [{"ref": "NOPE", "at": [1, 1]}]})", "eco[0].ref"));
  CHECK(refused(R"({"version": 1, "eco": [{"ref": ")" + ra + R"(", "at": [1, 1], "rotate": 45}]})", "eco[0].rotate"));
  CHECK(refused(R"({"version": 1, "seeds": [{"moves": [{"ref": ")" + ra + R"(", "at": [1, 1], "flip": true}]}]})", "unknown key \"flip\""));
  CHECK(refused(R"({"version": 2})", "version"));
  CHECK(refused(R"({"version": 1, "eco": [{"ref": ")" + ra + R"(", "at": [1]}]})", "eco[0].at"));
  CHECK(refused(R"({"version": 1, "seeds": [{"moves": []}]})", "seeds[0].moves"));
  CHECK(refused(R"({"version": 1, "seeds": [{"moves": [{"ref": ")" + ra + R"(", "at": [1, 1]}, {"ref": ")" + ra + R"(", "at": [2, 2]}]}]})", "already moved"));
  CHECK(refused("{", "not valid JSON"));
}

TEST_CASE("placement advice: an advised seed or ECO move is kept only when it routes more", "[place][advice][m8]") {
  // Two parts joined by one net, 16 mm apart; the synthetic router routes nets of HPWL <= 6 mm.
  Problem p = board(30 * MM, 30 * MM);
  const int a = add_part(p, {5 * MM, 15 * MM}, MM, MM, {{0, 0}}, true);
  const int b = add_part(p, {21 * MM, 15 * MM}, MM, MM, {{0, 0}}, false);
  add_net(p, {{a, {0, 0}}, {b, {0, 0}}});
  const RouteFn route = fake_router(p, 6 * MM);
  const Placement start = Placement::initial(p);
  const RouteEval e0 = route(start);
  REQUIRE(e0.unrouted() == 1);
  const std::string ra = p.parts[z(a)].ref;
  // Seeds: a good one (next to b) is kept; a bad one (farther away) is routed but not kept.
  const auto adv = parse_place_advice(R"({"version": 1, "seeds": [{"name": "far", "moves": [{"ref": ")" + ra + R"(", "at": [3, 15]}]},
                                                                 {"name": "near", "moves": [{"ref": ")" + ra + R"(", "at": [17, 15]}]}]})", p);
  std::vector<Candidate> seeds{{"input", start, {}, 0}};
  for (const auto& s : adv.seeds) seeds.push_back(Candidate{"advice: " + s.name, apply_seed(start, s), {}, 0});
  LoopOptions lo;
  lo.rounds = 0;
  const LoopResult r = routability_loop(p, seeds, lo, route);
  CHECK(r.best.label == "advice: near");
  CHECK(r.best.eval.unrouted() == 0);
  CHECK(r.tried.size() == 3);
  // ECO: the advised move is routed first and committed; a useless advised move alone commits nothing.
  const auto good = parse_place_advice(R"({"version": 1, "eco": [{"ref": ")" + ra + R"(", "at": [17, 15]}]})", p);
  EcoOptions eo;
  eo.rounds = 1;
  eo.candidates = 0;  // only the advice is routed
  eo.advised = &good.eco;
  const EcoResult er = eco_place(p, start, e0, eo, route);
  CHECK(er.committed == 1);
  CHECK(er.routes == 1);
  CHECK(er.pl.pos[z(a)] == Point{17 * MM, 15 * MM});
  REQUIRE(!er.moves.empty());
  CHECK(er.moves[0].find("advice: ") == 0);
  const auto bad = parse_place_advice(R"({"version": 1, "eco": [{"ref": ")" + ra + R"(", "at": [3, 15]}]})", p);
  eo.advised = &bad.eco;
  const EcoResult eb = eco_place(p, start, e0, eo, route);
  CHECK(eb.committed == 0);
  CHECK(eb.pl.pos == start.pos);
  // An advised move onto the fixed part is not legal and is not routed.
  const auto clash = parse_place_advice(R"({"version": 1, "eco": [{"ref": ")" + ra + R"(", "at": [21, 15]}]})", p);
  eo.advised = &clash.eco;
  CHECK(eco_place(p, start, e0, eo, route).routes == 0);
}

TEST_CASE("constraints: strict parsing", "[place][constraints]") {
  const auto c = parse_constraints(R"({"version": 1, "note": "n", "ties": [{"part": "C1", "pad": "1", "to": "U1", "to_pad": "4", "weight": 12}],
    "distances": [{"a": ["R1"], "b": ["L1", "L2"], "mm": 4}, {"a": ["U1"], "b": "*", "except": ["C1"], "mm": 1.5, "soft": true}],
    "rooms": [{"refs": ["U2"], "rect": [-1, 2, 30.5, 40]}], "fixed": ["J1"]})");
  REQUIRE(c.ties.size() == 1);
  CHECK(c.ties[0].weight == 12);
  REQUIRE(c.distances.size() == 2);
  CHECK((c.distances[0].need == 4 * MM && !c.distances[0].soft && !c.distances[0].all));
  CHECK((c.distances[1].all && c.distances[1].soft && c.distances[1].except.size() == 1));
  CHECK(c.rooms[0].rect.x0 == -MM);
  CHECK(c.rooms[0].rect.x1 == 30'500'000);
  CHECK(c.fixed == std::vector<std::string>{"J1"});
  CHECK(c.has_soft());
  auto refused = [](const std::string& text, const std::string& needle) {
    try {
      parse_constraints(text, "f.json");
    } catch (const std::runtime_error& e) {
      INFO(e.what());
      CHECK(std::string(e.what()).find(needle) != std::string::npos);
      return true;
    }
    return false;
  };
  CHECK(refused("{", "not valid JSON"));
  CHECK(refused(R"({"version": 2})", "version"));
  CHECK(refused(R"({"version": 1, "tie": []})", "unknown key \"tie\""));
  CHECK(refused(R"({"version": 1, "ties": [{"part": "C1", "pad": "1", "to": "C1", "to_pad": "2"}]})", "ties[0]"));
  CHECK(refused(R"({"version": 1, "ties": [{"part": "C1", "to": "U1", "to_pad": "2"}]})", "ties[0].pad"));
  CHECK(refused(R"({"version": 1, "distances": [{"a": ["A"], "b": ["B"], "mm": -1}]})", "distances[0].mm"));
  CHECK(refused(R"({"version": 1, "distances": [{"a": ["A"], "b": "all", "mm": 1}]})", "distances[0].b"));
  CHECK(refused(R"({"version": 1, "distances": [{"a": [], "b": ["B"], "mm": 1}]})", "distances[0].a"));
  CHECK(refused(R"({"version": 1, "rooms": [{"refs": ["A"], "rect": [5, 0, 5, 9]}]})", "is empty"));
}

TEST_CASE("constraints: distances and rooms hold through every stage of the placer", "[place][constraints]") {
  for (std::uint64_t s = 1; s <= 3; ++s) {
    Problem p = random_problem(30, s, 60 * MM);
    const std::size_t n = p.parts.size();
    std::vector<int> mv;
    for (std::size_t i = 0; i < n; ++i)
      if (p.parts[i].movable) mv.push_back(static_cast<int>(i));
    REQUIRE(mv.size() > 12);
    // 3 mm between two groups that the nets do not keep apart, and a room for a third
    p.pair_need.assign(n * n, 0);
    p.max_pair_need = 3 * MM;
    auto far = [&](int a, int b) { p.pair_need[z(a) * n + z(b)] = p.pair_need[z(b) * n + z(a)] = 3 * MM; };
    for (int i = 0; i < 4; ++i)
      for (int k = 4; k < 8; ++k) far(mv[z(i)], mv[z(k)]);
    const Box room{30 * MM, 30 * MM, 58 * MM, 58 * MM};
    for (int i = 8; i < 12; ++i) {
      p.parts[z(mv[z(i)])].has_room = true;
      p.parts[z(mv[z(i)])].room = room;
    }
    PlaceOptions o;
    o.mode = "full";
    o.seed = s;
    o.runs = 2;
    o.threads = 2;
    o.effort = 0.3;
    o.lns_rate = 0.02;
    Placement pl = Placement::initial(p);
    const PlaceReport r = place::place(p, pl, o);
    CHECK(r.legalise_failed == 0);
    CHECK(r.legal);
    auto gap2 = [&](int a, int b) {  // squared distance of the two courtyard boxes (rectangles, quarter turns: exact)
      const Box u = p.parts[z(a)].geom[pl.rot[z(a)]].cy[z(p.parts[z(a)].side)][0].box, v = p.parts[z(b)].geom[pl.rot[z(b)]].cy[z(p.parts[z(b)].side)][0].box;
      const Point d = pl.pos[z(b)] - pl.pos[z(a)];
      const double dx = static_cast<double>(std::max<Coord>({v.x0 + d.x - u.x1, u.x0 - v.x1 - d.x, 0})), dy = static_cast<double>(std::max<Coord>({v.y0 + d.y - u.y1, u.y0 - v.y1 - d.y, 0}));
      return dx * dx + dy * dy;
    };
    for (int i = 0; i < 4; ++i)
      for (int k = 4; k < 8; ++k)
        if (p.parts[z(mv[z(i)])].side == p.parts[z(mv[z(k)])].side) CHECK(gap2(mv[z(i)], mv[z(k)]) >= 9e12);
    for (int i = 8; i < 12; ++i) {
      const int a = mv[z(i)];
      const Box& b = p.parts[z(a)].geom[pl.rot[z(a)]].body;
      CHECK((b.x0 + pl.pos[z(a)].x >= room.x0 && b.y0 + pl.pos[z(a)].y >= room.y0 && b.x1 + pl.pos[z(a)].x <= room.x1 && b.y1 + pl.pos[z(a)].y <= room.y1));
    }
    // a placement that breaks a distance is counted as a conflict
    Placement bad = pl;
    const int a = mv[0], b = mv[4];
    if (p.parts[z(a)].side == p.parts[z(b)].side) {
      const Box& u = p.parts[z(a)].geom[bad.rot[z(a)]].body;
      const Box& v = p.parts[z(b)].geom[bad.rot[z(b)]].body;
      bad.pos[z(b)] = Point{bad.pos[z(a)].x + u.x1 - v.x0 + MM, bad.pos[z(a)].y};
      Legality L(p);
      CHECK(L.pair_conflict(a, bad.pos[z(a)], bad.rot[z(a)], b, bad.pos[z(b)], bad.rot[z(b)]));
    }
  }
}

TEST_CASE("constraints: resolved against a board, and nothing without them", "[place][constraints]") {
  const auto dir = std::filesystem::temp_directory_path() / ("tm_constraints_" + std::to_string(::getpid()));
  std::filesystem::create_directories(dir);
  const std::string path = (dir / "b.kicad_pcb").string();
  auto part = [](const std::string& ref, double x, const char* n1, const char* n2) {
    return "(footprint \"L:P\" (layer \"F.Cu\") (at " + std::to_string(x) + " 20) (property \"Reference\" \"" + ref + "\" (at 0 0) (layer \"F.SilkS\"))"
           "(fp_rect (start -1.5 -1) (end 1.5 1) (stroke (width 0.05) (type solid)) (fill no) (layer \"F.CrtYd\"))"
           "(pad \"1\" smd rect (at -1 0) (size 0.8 0.8) (layers \"F.Cu\") (net " + n1 + "))(pad \"2\" smd rect (at 1 0) (size 0.8 0.8) (layers \"F.Cu\") (net " + n2 + ")))\n";
  };
  std::ofstream(path) << "(kicad_pcb (version 20241229) (generator \"t\") (general (thickness 1.6)) (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal) (25 \"Edge.Cuts\" user) (31 \"F.CrtYd\" user))\n"
                         "(net 0 \"\")(net 1 \"A\")(net 2 \"B\")\n(gr_rect (start 0 0) (end 60 40) (stroke (width 0.1) (type solid)) (fill no) (layer \"Edge.Cuts\"))\n"
                      << part("U1", 10, "1 \"A\"", "2 \"B\"") << part("C1", 20, "1 \"A\"", "2 \"B\"") << part("R1", 30, "1 \"A\"", "2 \"B\"") << part("L1", 40, "1 \"A\"", "2 \"B\"")
                      << part("X9", 50, "1 \"A\"", "2 \"B\"") << part("X9", 55, "1 \"A\"", "2 \"B\"") << ")\n";
  const auto lb = io::read_board_file(path);
  const auto rules = io::read_design_rules(path);
  ExtractOptions eo;
  eo.decap_affinity = false;
  const Problem plain = extract(lb.board, rules, path, eo);
  REQUIRE(plain.parts.size() == 6);
  CHECK(plain.pair_need.empty());
  auto with = [&](const std::string& text, int pct = 100) {
    ExtractOptions e = eo;
    e.constraints = std::make_shared<const Constraints>(parse_constraints(text));
    e.soft_pct = pct;
    return extract(lb.board, rules, path, e);
  };
  // an empty file changes nothing but the note
  const Problem none = with(R"({"version": 1})");
  CHECK((none.nets.size() == plain.nets.size() && none.pair_need.empty() && none.movable_count() == plain.movable_count()));
  const std::string text = R"({"version": 1, "ties": [{"part": "C1", "pad": "2", "to": "U1", "to_pad": "1", "weight": 15}],
    "distances": [{"a": ["R1"], "b": ["L1"], "mm": 4}, {"a": ["U1"], "b": "*", "except": ["C1"], "mm": 2, "soft": true}],
    "rooms": [{"refs": ["L1"], "rect": [20, 5, 58, 38]}], "fixed": ["R1"]})";
  const Problem p = with(text);
  auto at = [&](const std::string& ref) {
    for (std::size_t i = 0; i < p.parts.size(); ++i)
      if (p.parts[i].ref == ref) return static_cast<int>(i);
    return -1;
  };
  REQUIRE(p.nets.size() == plain.nets.size() + 1);
  const PNet& t = p.nets.back();
  CHECK((t.affinity && !t.signal && t.weight == 15 && t.pins.size() == 2));
  CHECK(p.pins[z(t.pins[0])].part == at("C1"));
  CHECK(p.pins[z(t.pins[1])].part == at("U1"));
  CHECK(p.pair_clearance(at("R1"), at("L1")) == 4 * MM);
  CHECK(p.pair_clearance(at("L1"), at("R1")) == 4 * MM);
  CHECK(p.pair_clearance(at("U1"), at("C1")) == p.clearance);
  CHECK(p.pair_clearance(at("U1"), at("L1")) == 2 * MM);
  CHECK(with(text, 50).pair_clearance(at("U1"), at("L1")) == MM);
  CHECK(with(text, 0).pair_clearance(at("U1"), at("L1")) == p.clearance);
  CHECK(with(text, 0).pair_clearance(at("R1"), at("L1")) == 4 * MM);  // a hard distance stays
  CHECK(!p.parts[z(at("R1"))].movable);
  CHECK(p.parts[z(at("L1"))].has_room);
  auto refused = [&](const std::string& body, const std::string& needle) {
    try {
      with("{\"version\": 1, " + body + "}");
    } catch (const std::runtime_error& e) {
      INFO(e.what());
      CHECK(std::string(e.what()).find(needle) != std::string::npos);
      return true;
    }
    return false;
  };
  CHECK(refused(R"("fixed": ["U77"])", "no footprint \"U77\""));
  CHECK(refused(R"("fixed": ["X9"])", "more than one footprint"));
  CHECK(refused(R"("ties": [{"part": "C1", "pad": "9", "to": "U1", "to_pad": "1"}])", "has no pad \"9\""));
  CHECK(refused(R"("rooms": [{"refs": ["L1"], "rect": [0, 0, 9, 9]}, {"refs": ["L1"], "rect": [0, 0, 8, 8]}])", "already in another room"));
  std::filesystem::remove_all(dir);
}

TEST_CASE("outline: of several boards in one file, the one with the connected parts", "[place][constraints]") {
  // A large plate with parts that have no net, and beside it the board; the new parts still lie below both.
  std::string text = "(kicad_pcb (version 20240108) (generator \"pcbnew\")\n"
                     "  (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (37 \"F.SilkS\" user) (44 \"Edge.Cuts\" user))\n"
                     "  (net 0 \"\") (net 1 \"A\") (net 2 \"B\")\n";
  auto rect = [&](int x0, int y0, int x1, int y1) {
    text += "  (gr_rect (start " + std::to_string(x0) + " " + std::to_string(y0) + ") (end " + std::to_string(x1) + " " + std::to_string(y1) + ") (layer \"Edge.Cuts\") (stroke (width 0.1) (type solid)))\n";
  };
  auto fp = [&](const std::string& ref, int x, int y, const std::string& net, bool locked) {
    text += "  (footprint \"R\"" + std::string(locked ? " (locked yes)" : "") + " (layer \"F.Cu\") (at " + std::to_string(x) + " " + std::to_string(y) + ")\n    (property \"Reference\" \"" + ref + "\" (at 0 0) (layer \"F.SilkS\"))\n";
    for (const char* pad : {"\"1\" smd rect (at -1 0)", "\"2\" smd rect (at 1 0)"}) text += std::string("    (pad ") + pad + " (size 1 1) (layers \"F.Cu\")" + net + ")\n";
    text += "  )\n";
  };
  rect(0, 0, 100, 80);
  rect(120, 0, 160, 40);
  rect(135, 15, 140, 20);  // a cutout of the board
  for (int i = 0; i < 6; ++i) fp("X" + std::to_string(i), 10 + 14 * i, 40, "", true);
  for (int i = 0; i < 3; ++i) fp("J" + std::to_string(i), 125 + 12 * i, 5, " (net 1 \"A\")", true);
  for (int i = 0; i < 5; ++i) fp("R" + std::to_string(i), 60, 200, i % 2 ? " (net 1 \"A\")" : " (net 2 \"B\")", false);
  text += ")\n";
  const auto path = std::filesystem::temp_directory_path() / ("tmk_place_several_" + std::to_string(::getpid()) + ".kicad_pcb");
  {
    std::ofstream(path) << text;
  }
  const auto lb = io::read_board_file(path.string());
  const Problem p = extract(lb.board, io::read_design_rules(path.string()), path.string());
  std::filesystem::remove(path);
  REQUIRE(!p.outline.empty());
  CHECK(p.region.x0 == 120 * MM);
  CHECK(p.region.x1 == 160 * MM);
  CHECK(p.cutouts.size() == 1);
}

TEST_CASE("constraints: a distance also keeps drilled pins of a part on the other side away", "[place][constraints]") {
  Problem p = board(40 * MM, 40 * MM);
  const int chip = add_part(p, {20 * MM, 20 * MM}, 3 * MM, 3 * MM, {{0, 0}}, true, 1);
  const int pins = add_part(p, {26 * MM, 20 * MM}, 1 * MM, 1 * MM, {}, true, 0), flat = add_part(p, {26 * MM, 20 * MM}, 1 * MM, 1 * MM, {}, true, 0);
  for (int r = 0; r < 4; ++r) p.parts[z(pins)].geom[z(r)].through.push_back(Shape::point({0, 0}, 500'000));
  const Point c{20 * MM, 20 * MM}, near{24 * MM, 20 * MM}, away{27 * MM, 20 * MM};
  CHECK(!Legality(p).pair_conflict(chip, c, 0, pins, near, 0));
  const std::size_t n = p.parts.size();
  p.pair_need.assign(n * n, 0);
  p.max_pair_need = 2 * MM;
  for (int k : {pins, flat}) p.pair_need[z(chip) * n + z(k)] = p.pair_need[z(k) * n + z(chip)] = 2 * MM;
  const Legality L(p);
  CHECK(L.pair_conflict(chip, c, 0, pins, near, 0));
  CHECK(L.pair_conflict(pins, near, 0, chip, c, 0));
  CHECK(!L.pair_conflict(chip, c, 0, pins, away, 0));
  CHECK(!L.hard_conflict(chip, c, 0, pins, near, 0));  // a distance is not an overlap
  CHECK(!L.pair_conflict(chip, c, 0, flat, near, 0));  // nothing of it reaches the chip's side
}

TEST_CASE("a pin that has to be connected stays out of an area without tracks", "[place]") {
  const auto dir = std::filesystem::temp_directory_path() / ("tm_no_tracks_" + std::to_string(::getpid()));
  std::filesystem::create_directories(dir);
  const std::string path = (dir / "b.kicad_pcb").string();
  auto part = [](const std::string& ref, double x, const char* n1, const char* n2) {
    return "(footprint \"L:P\" (layer \"F.Cu\") (at " + std::to_string(x) + " 30) (property \"Reference\" \"" + ref + "\" (at 0 0) (layer \"F.SilkS\"))"
           "(fp_rect (start -1.5 -1) (end 1.5 1) (stroke (width 0.05) (type solid)) (fill no) (layer \"F.CrtYd\"))"
           "(pad \"1\" smd rect (at -1 0) (size 0.8 0.8) (layers \"F.Cu\") (net " + n1 + "))(pad \"2\" smd rect (at 1 0) (size 0.8 0.8) (layers \"F.Cu\") (net " + n2 + ")))\n";
  };
  // the upper 10 mm of the board without tracks; net G has a copper area, net X a single pad
  auto extract_with = [&](const char* layers, const char* pour) {
    std::ofstream(path) << "(kicad_pcb (version 20241229) (generator \"t\") (general (thickness 1.6)) (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal) (25 \"Edge.Cuts\" user) (31 \"F.CrtYd\" user))\n"
                           "(net 0 \"\")(net 1 \"A\")(net 2 \"G\")(net 3 \"X\")\n(gr_rect (start 0 0) (end 60 40) (stroke (width 0.1) (type solid)) (fill no) (layer \"Edge.Cuts\"))\n"
                           "(zone (net 0) (net_name \"\") (layers " << layers << ") (uuid \"1\") (hatch edge 0.5) (keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour " << pour << ") (footprints allowed))"
                           " (polygon (pts (xy 0 0) (xy 60 0) (xy 60 10) (xy 0 10))))\n"
                           "(zone (net 2) (net_name \"G\") (layer \"B.Cu\") (uuid \"2\") (hatch edge 0.5) (polygon (pts (xy 0 0) (xy 60 0) (xy 60 40) (xy 0 40))))\n"
                        << part("R1", 10, "1 \"A\"", "1 \"A\"") << part("C1", 20, "2 \"G\"", "2 \"G\"") << part("T1", 30, "3 \"X\"", "0 \"\"") << ")\n";
    return extract(io::read_board_file(path).board, io::read_design_rules(path), path, {});
  };
  auto at = [](const Problem& p, const std::string& ref) {
    for (std::size_t i = 0; i < p.parts.size(); ++i)
      if (p.parts[i].ref == ref) return static_cast<int>(i);
    return -1;
  };
  const Point in{30 * MM, 5 * MM}, below{30 * MM, 20 * MM}, edge{30 * MM, 10'300'000};
  const Problem p = extract_with("\"F.Cu\" \"B.Cu\"", "not_allowed");
  REQUIRE(p.no_tracks.size() == 1);
  const Legality L(p);
  Raster grid(p, 100'000);
  for (const char* ref : {"R1", "C1"}) {
    const int i = at(p, ref);
    CHECK_FALSE(L.inside_ok(i, in, 0));
    CHECK_FALSE(L.inside_ok(i, edge, 0));  // a part of the pad reaches in
    CHECK_FALSE(grid.free_reference(i, in, 0));
    CHECK(L.inside_ok(i, below, 0));
  }
  CHECK(L.inside_ok(at(p, "T1"), in, 0));  // nothing to connect
  const Problem back = extract_with("\"B.Cu\"", "not_allowed");  // the pads' own side is open
  CHECK(Legality(back).inside_ok(at(back, "R1"), in, 0));
  const Problem open = extract_with("\"F.Cu\" \"B.Cu\"", "allowed");  // the copper area may reach its own pads
  CHECK(Legality(open).inside_ok(at(open, "C1"), in, 0));
  CHECK_FALSE(Legality(open).inside_ok(at(open, "R1"), in, 0));
}

TEST_CASE("legality: the inside test gives the same answer whatever was asked before", "[place][constraints]") {
  Problem p = board(60 * MM, 40 * MM);
  p.outline = {{0, 0}, {60 * MM, 0}, {60 * MM, 40 * MM}, {33 * MM, 40 * MM}, {21 * MM, 17 * MM}, {9 * MM, 40 * MM}, {0, 40 * MM}};  // a notch from below
  p.cutouts = {{{40 * MM, 10 * MM}, {50 * MM, 10 * MM}, {45 * MM, 21 * MM}}};
  p.edges.clear();
  for (auto loop : {p.outline, p.cutouts[0]}) {
    loop.push_back(loop[0]);
    p.edges.push_back(Shape::polyline(loop, 0));
  }
  const int a = add_part(p, {5 * MM, 5 * MM}, MM / 2, MM / 2, {{0, 0}}, true, 0);
  const Legality shared(p);  // remembers what it learnt about its cells
  int in = 0, out = 0, differ = 0;
  for (Coord y = -MM; y <= 41 * MM; y += 700'000)
    for (Coord x = -MM; x <= 61 * MM; x += 700'000) {
      const bool got = shared.inside_ok(a, {x, y}, 0);
      if (got != Legality(p).inside_ok(a, {x, y}, 0) || got != shared.inside_ok(a, {x, y}, 0)) ++differ;
      ++(got ? in : out);
    }
  CHECK(differ == 0);
  CHECK(in > 1000);
  CHECK(out > 500);
  CHECK(!shared.inside_ok(a, {21 * MM, 30 * MM}, 0));  // in the notch
  CHECK(!shared.inside_ok(a, {45 * MM, 14 * MM}, 0));  // in the cutout
}

TEST_CASE("board text on a mask layer keeps pads away, as mask graphics do", "[place][constraints]") {
  const std::string text = R"((kicad_pcb (version 20240108) (generator "pcbnew")
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (37 "F.SilkS" user) (38 "B.Mask" user) (39 "F.Mask" user) (44 "Edge.Cuts" user))
  (net 0 "") (net 1 "A")
  (gr_rect (start 0 0) (end 40 30) (layer "Edge.Cuts") (stroke (width 0.1) (type solid)))
  (gr_text "NAME" (at 20 15) (layer "F.Mask") (effects (font (size 2 2) (thickness 0.3))))
  (gr_text "silk" (at 20 25) (layer "F.SilkS") (effects (font (size 2 2) (thickness 0.3))))
  (footprint "R" (layer "F.Cu") (at 8 8) (property "Reference" "R1" (at 0 0) (layer "F.SilkS"))
    (pad "1" smd rect (at -1 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A"))
    (pad "2" smd rect (at 1 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A")))
)
)";
  const auto path = std::filesystem::temp_directory_path() / ("tmk_place_masktext_" + std::to_string(::getpid()) + ".kicad_pcb");
  {
    std::ofstream(path) << text;
  }
  const auto lb = io::read_board_file(path.string());
  const Problem p = extract(lb.board, io::read_design_rules(path.string()), path.string());
  std::filesystem::remove(path);
  REQUIRE(p.parts.size() == 1);
  REQUIRE(p.fixed_copper.size() == 1);
  const Legality L(p);
  CHECK(L.legal(0, {8 * MM, 8 * MM}, 0));
  CHECK(!L.legal(0, {20 * MM, 15 * MM}, 0));   // on the letters
  CHECK(!L.legal(0, {23 * MM, 15 * MM}, 0));
  CHECK(L.legal(0, {29 * MM, 15 * MM}, 0));    // beside them
  CHECK(L.legal(0, {20 * MM, 25 * MM}, 0));    // silkscreen is no opening
}

TEST_CASE("arrangements: distinct legal placements of the big parts, the same for every thread count", "[place][arrange]") {
  Problem p = random_problem(12, 5, 60 * MM);
  std::vector<Point> row;
  for (int i = 0; i < 20; ++i) row.push_back({0, (i - 10) * 2 * MM});
  const int j = add_part(p, {4 * MM, 30 * MM}, 2 * MM, 21 * MM, row, false);  // a connector with 20 pins on the left
  const std::vector<Point> four = {{-5 * MM, -5 * MM}, {5 * MM, -5 * MM}, {5 * MM, 5 * MM}, {-5 * MM, 5 * MM}};
  const int a = add_part(p, {30 * MM, 30 * MM}, 7 * MM, 6 * MM, four, true), b = add_part(p, {30 * MM, 30 * MM}, 6 * MM, 6 * MM, four, true);
  for (int i = 0; i < 4; ++i) add_net(p, {{j, row[z(4 * i)]}, {a, four[z(i)]}, {b, four[z(3 - i)]}});
  for (int i = 4; i < 20; ++i) add_net(p, {{j, row[z(i)]}});
  CHECK(big_parts(p) == std::vector<int>{a, b});

  ArrangeOptions o;
  o.starts = 24;
  o.moves = 1500;
  const auto one = chip_arrangements(p, o);
  o.threads = 4;
  const auto four_threads = chip_arrangements(p, o);
  REQUIRE(one.size() > 1);
  REQUIRE(one.size() == four_threads.size());
  // The wires that count, from scratch: the reference for the search's own sums.
  Problem wires = p;
  for (auto& n : wires.nets) std::erase_if(n.pins, [&](int q) { const int t = p.pins[z(q)].part; return p.parts[z(t)].movable && t != a && t != b; });
  std::erase_if(wires.nets, [&](const PNet& n) {
    std::set<int> on;
    for (int q : n.pins) on.insert(p.pins[z(q)].part);
    return !n.signal || on.size() < 2;
  });
  Legality L(p);
  for (std::size_t i = 0; i < one.size(); ++i) {
    Placement w = Placement::initial(p);
    for (std::size_t k = 0; k < 2; ++k) {
      w.pos[z(one[i].parts[k])] = one[i].pos[k];
      w.rot[z(one[i].parts[k])] = one[i].rot[k];
    }
    CHECK(one[i].hpwl == total_hpwl(wires, w));
    CHECK(one[i].crossings == count_crossings(wires, w));
    CHECK(one[i].pos == four_threads[i].pos);
    CHECK(one[i].rot == four_threads[i].rot);
    if (i > 0) CHECK(one[i - 1].hpwl + 2 * MM * one[i - 1].crossings <= one[i].hpwl + 2 * MM * one[i].crossings);
    L.clear();
    for (std::size_t k = 0; k < p.parts.size(); ++k)
      if (!p.parts[k].movable) L.insert(static_cast<int>(k), p.parts[k].pos0, 0);
    for (std::size_t k = 0; k < 2; ++k) {
      CHECK(L.legal(one[i].parts[k], one[i].pos[k], one[i].rot[k]));
      L.insert(one[i].parts[k], one[i].pos[k], one[i].rot[k]);
    }
  }

  // Full mode keeps the big parts where the arrangement has them; one that does not exist leaves the placer as it is.
  PlaceOptions po;
  po.threads = 2;
  po.effort = 0.2;
  Placement plain = Placement::initial(p), second = plain, none = plain;
  const PlaceReport r0 = place::place(p, plain, po);
  po.arrange = 2;
  Placement loose = plain;
  const PlaceReport rf = place::place(p, loose, po);  // with the big parts let go at the end
  po.release_arranged = false;
  const PlaceReport r2 = place::place(p, second, po);
  po.release_arranged = true;
  CHECK(rf.legal);
  CHECK(rf.arrange_index == 2);
  CHECK(rf.movable == p.movable_count());
  CHECK_FALSE(r2.arrange_released);
  CHECK(check_all(p, loose).overlaps == 0);
  CHECK(anneal_cost(p, loose, po.alpha_cross_mm) <= anneal_cost(p, second, po.alpha_cross_mm));
  CHECK(r0.arrange_index == 0);
  CHECK(r2.arrange_index == 2);
  REQUIRE(r2.arrange_count > 1);
  CHECK(r2.legal);
  CHECK(check_all(p, second).overlaps == 0);
  const auto all = chip_arrangements(p);
  CHECK(second.pos[z(a)] == all[1].pos[0]);
  CHECK(second.pos[z(b)] == all[1].pos[1]);
  po.arrange = 100'000;
  const PlaceReport rn = place::place(p, none, po);
  CHECK(rn.arrange_index == 0);
  CHECK(none.pos == plain.pos);
}

TEST_CASE("arrangements: none without big parts", "[place][arrange]") {
  const Problem p = random_problem(6, 3, 100 * MM);
  CHECK(big_parts(p).empty());
  CHECK(chip_arrangements(p).empty());
  Problem few = board(100 * MM, 100 * MM);  // nothing covers 1.2 %: the four largest of what covers 0.4 %
  for (Coord h : {4, 2, 5, 4, 5, 4}) add_part(few, {50 * MM, 50 * MM}, h * MM, h * MM, {{0, 0}}, true);
  CHECK(big_parts(few) == std::vector<int>{2, 4, 0, 3});
  const int one = add_part(few, {50 * MM, 50 * MM}, 8 * MM, 8 * MM, {{0, 0}}, true);
  CHECK(big_parts(few) == std::vector<int>{one, 2, 4, 0});
  const int two = add_part(few, {50 * MM, 50 * MM}, 7 * MM, 7 * MM, {{0, 0}}, true);
  CHECK(big_parts(few) == std::vector<int>{one, two});
}

TEST_CASE("arrangements: big parts stay off a cut-out and inside a board that is no rectangle", "[place][arrange]") {
  Problem p = board(60 * MM, 40 * MM);
  p.outline = {{0, 0}, {60 * MM, 0}, {60 * MM, 20 * MM}, {25 * MM, 20 * MM}, {25 * MM, 40 * MM}, {0, 40 * MM}};  // an L
  p.cutouts = {{{40 * MM, 8 * MM}, {46 * MM, 8 * MM}, {46 * MM, 12 * MM}, {40 * MM, 12 * MM}}};
  p.edges.clear();
  for (auto loop : {p.outline, p.cutouts[0]}) {
    loop.push_back(loop[0]);
    p.edges.push_back(Shape::polyline(loop, 0));
  }
  const std::vector<Point> two = {{-4 * MM, 0}, {4 * MM, 0}};
  const int j = add_part(p, {55 * MM, 3 * MM}, 2 * MM, 2 * MM, {{0, 0}}, false), a = add_part(p, {0, 0}, 5 * MM, 5 * MM, two, true),
            b = add_part(p, {0, 0}, 6 * MM, 4 * MM, two, true);
  add_net(p, {{j, {0, 0}}, {a, two[0]}});
  add_net(p, {{a, two[1]}, {b, two[0]}});
  ArrangeOptions o;
  o.starts = 40;
  o.moves = 2000;
  const auto all = chip_arrangements(p, o);
  REQUIRE(all.size() > 1);
  Legality L(p);
  for (const auto& x : all)
    for (std::size_t k = 0; k < x.parts.size(); ++k) CHECK(L.inside_ok(x.parts[k], x.pos[k], x.rot[k]));
}

TEST_CASE("packing: parts that fit only all together", "[place][pack]") {
  Problem p = board(20 * MM, 20 * MM);
  p.fixed_copper.clear();
  p.clearance = 0;
  const std::vector<Point> none;
  // A fixed bar across the board and, above and below it, parts that need 84 % of what is left.
  add_part(p, {10 * MM, 10 * MM}, 10 * MM, 1 * MM, none, false);
  for (int k = 0; k < 4; ++k) add_part(p, {40 * MM, 0}, 4 * MM, 3 * MM + 900'000, none, true);
  for (int k = 0; k < 4; ++k) add_part(p, {40 * MM, 0}, 1 * MM + 700'000, 2 * MM, none, true);
  Placement from = Placement::initial(p);
  for (std::size_t i = 1; i < p.parts.size(); ++i) from.pos[i] = {10 * MM, 10 * MM};
  PackOptions o;
  const PackResult one = pack(p, from, o);
  CHECK(one.failed.empty());
  CHECK(one.nowhere.empty());
  const Violations v = check_all(p, one.pl);
  CHECK(v.overlaps == 0);
  CHECK(v.outside == 0);
  CHECK(one.pl.pos[0] == p.parts[0].pos0);
  o.threads = 4;  // the thread count changes nothing
  const PackResult four = pack(p, from, o);
  CHECK(four.pl.pos == one.pl.pos);
  CHECK(four.pl.rot == one.pl.rot);
}

TEST_CASE("packing: what cannot fit is left out and named, the rest is legal", "[place][pack]") {
  Problem p = board(20 * MM, 20 * MM);
  p.clearance = 0;
  const std::vector<Point> none;
  const int wide = add_part(p, {40 * MM, 0}, 11 * MM, 11 * MM, none, true);  // larger than the board
  for (int k = 0; k < 5; ++k) add_part(p, {40 * MM, 0}, 4 * MM + 500'000, 4 * MM + 500'000, none, true);  // four fit, not five
  Placement from = Placement::initial(p);
  for (auto& q : from.pos) q = {10 * MM, 10 * MM};
  PackOptions o;
  o.starts = 4;
  o.moves = 3000;
  const PackResult r = pack(p, from, o);
  CHECK(r.nowhere == std::vector<int>{wide});
  REQUIRE(r.failed.size() == 2);
  CHECK(r.failed[0] == wide);
  Legality L(p);
  for (std::size_t i = 0; i < p.parts.size(); ++i) {
    if (std::find(r.failed.begin(), r.failed.end(), static_cast<int>(i)) != r.failed.end()) {
      CHECK(r.pl.pos[i] == p.parts[i].pos0);
      continue;
    }
    CHECK(L.legal(static_cast<int>(i), r.pl.pos[i], r.pl.rot[i]));
    L.insert(static_cast<int>(i), r.pl.pos[i], r.pl.rot[i]);
  }
}

TEST_CASE("a part without a courtyard, turned by an odd angle, takes the room of its pads and no more", "[place]") {
  const std::string text = "(kicad_pcb (version 20240108) (generator \"pcbnew\")\n"
                           "  (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (44 \"Edge.Cuts\" user))\n  (net 0 \"\")\n"
                           "  (footprint \"R\" (layer \"F.Cu\") (at 10 10 35)\n    (property \"Reference\" \"R1\" (at 0 0) (layer \"F.Cu\"))\n"
                           "    (pad \"1\" smd rect (at -1 0 35) (size 1 1) (layers \"F.Cu\"))\n    (pad \"2\" smd rect (at 1 0 35) (size 1 1) (layers \"F.Cu\"))\n  )\n"
                           "  (gr_rect (start 0 0) (end 20 20) (layer \"Edge.Cuts\") (stroke (width 0.1) (type solid)))\n)\n";
  const auto dir = std::filesystem::temp_directory_path() / ("tmk_place_odd_" + std::to_string(::getpid()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const std::string path = (dir / "b.kicad_pcb").string();
  {
    std::ofstream(path) << text;
  }
  const auto lb = io::read_board_file(path);
  const Problem p = extract(lb.board, io::read_design_rules(path), path);
  std::filesystem::remove_all(dir);
  REQUIRE(p.parts.size() == 1);
  REQUIRE(p.parts[0].geom[0].cy[0].size() == 1);
  const auto& q = p.parts[0].geom[0].cy[0][0].pts;
  REQUIRE(q.size() == 4);
  auto side = [&](std::size_t a, std::size_t b) { return std::hypot(static_cast<double>(q[a].x - q[b].x), static_cast<double>(q[a].y - q[b].y)) / 1e6; };
  CHECK(std::abs(side(0, 1) - 3.5) < 0.001);  // pads 3 x 1 mm and 0.25 mm around them
  CHECK(std::abs(side(1, 2) - 1.5) < 0.001);
  for (const auto& pad : p.parts[0].geom[0].pads)  // it lies along the part: every pad is inside it
    for (const auto& c : pad.pts) CHECK(geom::point_in_polygon(c, q));
}

TEST_CASE("a module on two rows of pins without a courtyard has a body between them", "[place]") {
  auto module = [](const char* ref, double x, const char* locked) {
    std::string s = "  (footprint \"M\" (layer \"F.Cu\")" + std::string(locked) + " (at " + std::to_string(x) + " 40)\n    (property \"Reference\" \"" + ref + "\" (at 0 0) (layer \"F.Cu\"))\n";
    for (int i = 0; i < 12; ++i)
      s += "    (pad \"" + std::to_string(i) + "\" smd rect (at " + (i < 6 ? "-8 " : "8 ") + std::to_string((i % 6) * 4 - 10) + ") (size 1 1) (layers \"F.Cu\"))\n";
    return s + "  )\n";
  };
  const std::string text = "(kicad_pcb (version 20240108) (generator \"pcbnew\")\n"
                           "  (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (44 \"Edge.Cuts\" user))\n  (net 0 \"\")\n" +
                           module("U1", 30, "") + module("U2", 60, " (locked yes)") +
                           "  (gr_rect (start 0 0) (end 100 80) (layer \"Edge.Cuts\") (stroke (width 0.1) (type solid)))\n)\n";
  const auto dir = std::filesystem::temp_directory_path() / ("tmk_place_body_" + std::to_string(::getpid()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const std::string path = (dir / "b.kicad_pcb").string();
  {
    std::ofstream(path) << text;
  }
  const auto lb = io::read_board_file(path);
  const auto rules = io::read_design_rules(path);
  const Problem p = extract(lb.board, rules, path);
  ExtractOptions tight;
  tight.interlock = true;
  const Problem q = extract(lb.board, rules, path, tight);
  std::filesystem::remove_all(dir);
  REQUIRE(p.parts.size() == 2);
  REQUIRE(q.parts.size() == 2);
  CHECK(p.interlocked == 0);
  CHECK(q.interlocked == 1);
  for (std::size_t i = 0; i < 2; ++i) {
    const auto &a = p.parts[i].geom[0].cy[0], &b = q.parts[i].geom[0].cy[0];
    CHECK(a.size() == (p.parts[i].ref == "U1" ? 1u : 12u));  // a fixed frame or shield stays open in the middle
    if (p.parts[i].ref != "U1") continue;
    // 17 x 21 mm over the pads: 0.25 mm more on every side, or a twentieth of 17 mm less when parts may interlock.
    CHECK(a[0].box.x1 - a[0].box.x0 == 17'500'000);
    CHECK(b[0].box.x1 - b[0].box.x0 == 15'300'000);
    CHECK(b[0].box.y1 - b[0].box.y0 == 19'300'000);
  }
}

TEST_CASE("a locked frame of pins round the board leaves its middle to the other parts", "[place]") {
  // Two rows of 13 pins, 1.7 mm each, on a board of 18 x 33 mm: with 0.25 mm round them they fill 23% of the box.
  std::string u = "  (footprint \"M\" (layer \"F.Cu\") (locked yes) (at 9 16.5)\n    (property \"Reference\" \"U4\" (at 0 0) (layer \"F.Cu\"))\n";
  for (int i = 0; i < 26; ++i)
    u += "    (pad \"" + std::to_string(i) + "\" thru_hole circle (at " + (i < 13 ? "-7.62 " : "7.62 ") + std::to_string((i % 13) * 2.54 - 15.24) + ") (size 1.7 1.7) (drill 1) (layers \"*.Cu\"))\n";
  const std::string text = "(kicad_pcb (version 20240108) (generator \"pcbnew\")\n"
                           "  (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (44 \"Edge.Cuts\" user))\n  (net 0 \"\")\n" + u + "  )\n"
                           "  (footprint \"R\" (layer \"F.Cu\") (at 40 10)\n    (property \"Reference\" \"R1\" (at 0 0) (layer \"F.Cu\"))\n"
                           "    (pad \"1\" smd rect (at -1 0) (size 1 1) (layers \"F.Cu\"))\n    (pad \"2\" smd rect (at 1 0) (size 1 1) (layers \"F.Cu\"))\n  )\n"
                           "  (gr_rect (start 0 0) (end 18 33) (layer \"Edge.Cuts\") (stroke (width 0.1) (type solid)))\n)\n";
  auto load = [](const std::string& t) {
    const auto dir = std::filesystem::temp_directory_path() / ("tmk_place_frame_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "b.kicad_pcb").string();
    {
      std::ofstream(path) << t;
    }
    const auto lb = io::read_board_file(path);
    Problem q = extract(lb.board, io::read_design_rules(path), path);
    std::filesystem::remove_all(dir);
    return q;
  };
  auto cells = [&](const std::string& end) {
    std::string t = text;
    const std::string old = "(end 18 33)";
    const Problem q = load(t.replace(t.find(old), old.size(), end));
    return q.parts[q.parts[0].ref == "U4" ? 0 : 1].geom[0].cy[0].size();
  };
  const Problem p = load(text);
  REQUIRE(p.parts.size() == 2);
  const int u4 = p.parts[0].ref == "U4" ? 0 : 1, r1 = 1 - u4;
  CHECK(p.parts[static_cast<std::size_t>(u4)].geom[0].cy[0].size() == 26);
  const Legality L(p);
  CHECK_FALSE(L.pair_conflict(u4, p.parts[static_cast<std::size_t>(u4)].pos0, 0, r1, Point{9'000'000, 16'500'000}, 0));  // in the middle
  CHECK(L.pair_conflict(u4, p.parts[static_cast<std::size_t>(u4)].pos0, 0, r1, Point{1'380'000, 16'500'000}, 0));       // on a pin
  CHECK(cells("(end 18 60)") == 26);  // 53% of the board
  CHECK(cells("(end 18 70)") == 1);   // 45%: a module with a body
}

TEST_CASE("ways out: what stands in front of a chip's signal pins costs, and the search moves it aside", "[place][exits]") {
  // A chip with seven 0.4 x 1.2 mm pads at the top and at the bottom, 0.8 mm apart. Pads 1 to 7 (top) carry S1 to S7, but pad 4 VCC; the
  // bottom ones no net, but pad 8 (left corner) S8. C1 lies across pads 4 and 5, R5 has S5 itself.
  auto part = [](const char* ref, double x, double y, const std::string& pads) {
    return "  (footprint \"" + std::string(ref) + "\" (layer \"F.Cu\") (at " + std::to_string(x) + " " + std::to_string(y) + ")\n    (property \"Reference\" \"" + ref +
           "\" (at 0 0) (layer \"F.Cu\"))\n" + pads + "  )\n";
  };
  auto pad = [](int n, double x, double y, double w, double h, int net, const std::string& name) {
    return "    (pad \"" + std::to_string(n) + "\" smd rect (at " + std::to_string(x) + " " + std::to_string(y) + ") (size " + std::to_string(w) + " " + std::to_string(h) +
           ") (layers \"F.Cu\")" + (net ? " (net " + std::to_string(net) + " \"" + name + "\")" : std::string()) + ")\n";
  };
  auto name = [](int n) { return n == 4 ? std::string("VCC") : n == 9 ? std::string("GND") : "/S" + std::to_string(n); };
  std::string nets = "  (net 0 \"\")\n", chip, far;
  for (int n = 1; n <= 9; ++n) nets += "  (net " + std::to_string(n) + " \"" + name(n) + "\")\n";
  for (int i = 0; i < 7; ++i) chip += pad(i + 1, (i - 3) * 0.8, -3, 0.4, 1.2, i + 1, name(i + 1));
  for (int i = 0; i < 7; ++i) chip += pad(i + 8, (i - 3) * 0.8, 3, 0.4, 1.2, i == 0 ? 8 : 0, name(8));
  for (int i = 0; i < 9; ++i) far += pad(i + 1, i * 2.54, 0, 1, 1, i + 1, name(i + 1));
  const std::string text = "(kicad_pcb (version 20240108) (generator \"pcbnew\")\n  (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (44 \"Edge.Cuts\" user))\n" + nets +
                           part("U1", 20, 20, chip) + part("J1", 10, 5, far) + part("C1", 20.4, 15.4, pad(1, 0, 0.5, 0.8, 0.6, 4, "VCC") + pad(2, 0, -0.5, 0.8, 0.6, 9, "GND")) +
                           part("R5", 21, 12, pad(1, 0, 0.5, 0.6, 0.6, 5, name(5)) + pad(2, 0, -0.5, 0.6, 0.6, 6, name(6))) +
                           "  (gr_rect (start 0 0) (end 40 40) (layer \"Edge.Cuts\") (stroke (width 0.1) (type solid)))\n)\n";
  const auto dir = std::filesystem::temp_directory_path() / ("tmk_place_exits_" + std::to_string(::getpid()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const std::string path = (dir / "b.kicad_pcb").string();
  {
    std::ofstream(path) << text;
  }
  const auto lb = io::read_board_file(path);
  const auto rules = io::read_design_rules(path);
  ExtractOptions eo;
  eo.flip = true;
  eo.decap_affinity = false;
  const Problem off = extract(lb.board, rules, path, eo);
  eo.exit_weight = 1.0;
  const Problem p = extract(lb.board, rules, path, eo);
  std::filesystem::remove_all(dir);
  CHECK(off.exit_weight == 0);
  CHECK(off.parts[0].geom[0].exits.empty());
  REQUIRE(p.parts.size() == 4);
  REQUIRE(p.exit_weight == kSignalWeight);
  const auto& ex = p.parts[0].geom[0].exits;  // S1 to S3, S5 to S7 up and S8 down: the corner pads belong to their long side
  REQUIRE(ex.size() == 7);
  for (std::size_t i = 0; i < 6; ++i) CHECK(ex[i].out == Point{0, -1});
  CHECK(ex[6].out == Point{0, 1});
  CHECK(ex[0].box.x0 == -2'700'000);
  CHECK(ex[0].box.x1 == -2'100'000);
  CHECK(ex[0].box.y0 == -7'100'000);
  CHECK(ex[0].box.y1 == -3'600'000);
  CHECK(p.parts[0].geom[1].exits[0].out == rot90(Point{0, -1}, 1));
  REQUIRE(p.parts[0].flippable);
  CHECK(p.parts[0].geom[kFlipBit].exits[0].out == Point{0, 1});  // mirrored to the other side, where C1's copper is not
  CHECK(p.parts[0].geom[kFlipBit].exits[0].layers != ex[0].layers);

  // C1 covers x 20.0 to 20.8. The way of pad 5 (20.5 to 21.1) is covered by half; its nearer copper ends at y 16.2, 3.3 mm of the way lie behind.
  const Placement pl = Placement::initial(p);
  CHECK(exits_blocked(p, 0, pl.pos[0], 0, 2, pl.pos[2], 0) == 1'650'000);
  CHECK(exits_blocked(p, 2, pl.pos[2], 0, 0, pl.pos[0], 0) == 1'650'000);
  CHECK(exits_blocked(p, 0, pl.pos[0], kFlipBit, 2, pl.pos[2], 0) == 0);
  // R5 in the way of pads 5 and 6, whose nets it has: nothing. In front of pad 7 (S7): 3.5 mm less the 0.2 mm that are left free.
  CHECK(exits_blocked(p, 0, pl.pos[0], 0, 3, {20'800'000, 15'400'000}, 0) == 0);
  CHECK(exits_blocked(p, 0, pl.pos[0], 0, 3, {22'400'000, 15'400'000}, 0) == 3'300'000);
  CHECK(exits_blocked(p, pl) == 1'650'000);

  // The incremental cost is the reference cost, with every kind of move, and what stood in the way is gone.
  Problem q = p;
  q.parts[0].movable = q.parts[1].movable = false;
  for (const bool tempering : {false, true}) {
    AnnealOptions o;
    o.runs = 2;
    o.threads = 2;
    o.effort = 2;
    o.beta_congestion = 1;
    o.lns_rate = 0.02;
    o.flip = true;
    o.tempering = tempering;
    for (const Problem& w : {p, q}) {
      const AnnealResult r = anneal(w, pl, o);
      CHECK(r.start_cost == anneal_cost(w, pl, o.alpha_cross_mm, 1, nullptr, o.via_mm));
      CHECK(r.cost == anneal_cost(w, r.pl, o.alpha_cross_mm, 1, nullptr, o.via_mm));
      CHECK(exits_blocked(w, r.pl) < 100'000);
    }
  }
}
