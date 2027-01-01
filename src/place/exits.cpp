// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
#include "place/exits.hpp"

#include <algorithm>
#include <cmath>
#include <set>

#include "drc/copper.hpp"

namespace tmk::place {

namespace {

Box turned(const Box& x, int state) {
  Box out;
  for (Point q : {Point{x.x0, x.y0}, Point{x.x1, x.y1}}) out.add(rot90(flipped(state) ? mirror_y(q) : q, state & 3));
  return out;
}

std::int64_t one_way(const Part& a, Point pa, int ra, const Part& b, Point pb, int rb) {
  const PartGeom& ga = a.geom[z(ra)];
  if (ga.exits.empty()) return 0;
  const PartGeom& gb = b.geom[z(rb)];
  const Point d = pb - pa;  // everything in a's frame
  auto at = [&](const Box& x) { return Box{x.x0 + d.x, x.y0 + d.y, x.x1 + d.x, x.y1 + d.y}; };
  if (gb.copper_box.empty() || !ga.exit_box.intersects(at(gb.copper_box))) return 0;
  std::int64_t sum = 0;
  for (const Exit& e : ga.exits) {
    if (!e.box.intersects(at(gb.copper_box)) || std::binary_search(b.board_nets.begin(), b.board_nets.end(), e.net)) continue;
    std::int64_t worst = 0;
    for (const CopperShape& c : gb.copper) {
      if (!(c.layers & e.layers)) continue;
      const Box x = at(c.s.box);
      const Coord w = std::min(x.x1, e.box.x1) - std::max(x.x0, e.box.x0), h = std::min(x.y1, e.box.y1) - std::max(x.y0, e.box.y0);
      if (w <= 0 || h <= 0) continue;
      const Coord behind = e.out.x > 0 ? e.box.x1 - std::max(x.x0, e.box.x0) : e.out.x < 0 ? std::min(x.x1, e.box.x1) - e.box.x0
                         : e.out.y > 0 ? e.box.y1 - std::max(x.y0, e.box.y0) : std::min(x.y1, e.box.y1) - e.box.y0;
      const Coord across = e.out.x != 0 ? h : w, width = e.out.x != 0 ? e.box.y1 - e.box.y0 : e.box.x1 - e.box.x0;
      worst = std::max(worst, static_cast<std::int64_t>(static_cast<geom::i128>(behind) * across / width));
    }
    sum += worst;
  }
  return sum;
}

}  // namespace

std::int64_t exits_blocked(const Problem& p, int a, Point pa, int ra, int b, Point pb, int rb) {
  return one_way(p.parts[z(a)], pa, ra, p.parts[z(b)], pb, rb) + one_way(p.parts[z(b)], pb, rb, p.parts[z(a)], pa, ra);
}

std::int64_t exits_blocked(const Problem& p, const Placement& pl) {
  std::int64_t s = 0;
  const int n = static_cast<int>(p.parts.size());
  for (int a = 0; a < n; ++a)
    for (int b = a + 1; b < n; ++b) s += exits_blocked(p, a, pl.pos[z(a)], pl.rot[z(a)], b, pl.pos[z(b)], pl.rot[z(b)]);
  return s;
}

void add_exits(Problem& p, const model::Board& b, const std::vector<int>& part_of_fp, double weight) {
  p.exit_weight = static_cast<std::int64_t>(std::llround(weight * kSignalWeight));
  if (p.exit_weight <= 0) return;
  std::set<std::string> signal;
  for (const auto& n : p.nets)
    if (n.signal) signal.insert(n.name);
  int ways = 0, chips = 0;
  for (std::size_t fi = 0; fi < b.footprints.size(); ++fi) {
    if (part_of_fp[fi] < 0) continue;
    const auto& fp = b.footprints[fi];
    Part& pt = p.parts[z(part_of_fp[fi])];
    std::vector<int> smd;
    Box rim;  // of the pad centres
    for (int pi : fp.pads) {
      const auto& pd = b.pads[z(pi)];
      if (pd.net > 0) pt.board_nets.push_back(pd.net);
      if (pd.copper == 0 || pd.drill_x > 0) continue;
      smd.push_back(pi);
      rim.add(pd.pos);
    }
    std::sort(pt.board_nets.begin(), pt.board_nets.end());
    pt.board_nets.erase(std::unique(pt.board_nets.begin(), pt.board_nets.end()), pt.board_nets.end());
    if (static_cast<int>(smd.size()) < kExitPads || std::fmod(fp.angle, 90.0) != 0.0) continue;
    std::vector<Exit> own;
    for (int pi : smd) {
      const auto& pd = b.pads[z(pi)];
      if (pd.net <= 0 || !signal.contains(b.nets[z(pd.net)].name)) continue;
      Box x;
      for (const auto& s : drc::pad_shapes(pd)) x.add(s.box);
      if (x.empty()) continue;
      // Out across the nearest side of the rim; a corner pad belongs to the side its long axis points at.
      constexpr Coord kRim = 600'000;
      const bool wide = x.x1 - x.x0 > x.y1 - x.y0;
      Point out{};
      std::pair<bool, Coord> best{true, kRim + 1};
      for (const auto& [far, dir] : {std::pair{pd.pos.x - rim.x0, Point{-1, 0}}, std::pair{rim.x1 - pd.pos.x, Point{1, 0}},
                                     std::pair{pd.pos.y - rim.y0, Point{0, -1}}, std::pair{rim.y1 - pd.pos.y, Point{0, 1}}}) {
        const std::pair<bool, Coord> k{(dir.x != 0) != wide, far};
        if (far <= kRim && k < best) best = k, out = dir;
      }
      if (out == Point{}) continue;
      Box e = x;
      if (out.x != 0) {
        e.y0 -= kExitMargin, e.y1 += kExitMargin;
        e.x0 = out.x > 0 ? x.x1 : x.x0 - kExitLength;
        e.x1 = out.x > 0 ? x.x1 + kExitLength : x.x0;
      } else {
        e.x0 -= kExitMargin, e.x1 += kExitMargin;
        e.y0 = out.y > 0 ? x.y1 : x.y0 - kExitLength;
        e.y1 = out.y > 0 ? x.y1 + kExitLength : x.y0;
      }
      own.push_back(Exit{Box{e.x0 - fp.pos.x, e.y0 - fp.pos.y, e.x1 - fp.pos.x, e.y1 - fp.pos.y}, out, pd.copper, pd.net});
    }
    if (own.empty()) continue;
    ++chips;
    ways += static_cast<int>(own.size());
    for (int state = 0; state < (pt.flippable ? kStates : 4); ++state) {
      PartGeom& g = pt.geom[z(state)];
      for (const Exit& e : own) {
        g.exits.push_back(Exit{turned(e.box, state), rot90(flipped(state) ? mirror_y(e.out) : e.out, state & 3),
                               flipped(state) ? flip_layers(e.layers, p.copper_layers) : e.layers, e.net});
        g.exit_box.add(g.exits.back().box);
      }
    }
  }
  p.notes.push_back("ways out: " + std::to_string(ways) + " signal pin(s) of " + std::to_string(chips) + " part(s) are kept open");
}

}  // namespace tmk::place
