// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
#include "place/arrange.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <optional>
#include <thread>

#include "core/rng.hpp"
#include "place/wirelength.hpp"

namespace tmk::place {
namespace {

constexpr std::uint64_t kStageArrange = 0x41525247;  // "ARRG"
constexpr std::size_t kMaxBig = 8, kMaxFew = 4;
constexpr double kBigShare = 0.012, kSmallShare = 0.004;  // of the board box
constexpr std::size_t kMaxNetParts = 8;               // a net on more parts than this says little about where a chip goes
constexpr Coord kEdgeRoom = 500'000;
constexpr Coord kLattice = 10'000;
constexpr Coord kOverlapWeight = 20;                  // mm of wire one mm of overlap costs
constexpr Coord kOutside = 5'000'000;                 // counted as this much overlap
constexpr Coord kMaxOverlap = 3'000'000;              // more is left over: the start is dropped
constexpr std::size_t kMaxArrangements = 64;          // more than anybody will route
constexpr Coord kRepairStep = 250'000, kRepairReach = 6'000'000;

Box courtyard_box(const Part& pt, int rot) {
  Box b;
  bool any = false;
  for (const auto& side : pt.geom[z(rot)].cy)
    for (const auto& s : side) {
      b.add(s.box);
      any = true;
    }
  return any ? b : pt.geom[z(rot)].body;
}
Box at(const Box& b, Point d) { return Box{b.x0 + d.x, b.y0 + d.y, b.x1 + d.x, b.y1 + d.y}; }

struct Search {
  const Problem& p;
  const ArrangeOptions& o;
  std::vector<int> big;
  std::vector<std::array<Box, 4>> box;       // per big part and quarter turn
  std::vector<std::vector<Coord>> gap;       // big x big
  struct Obstacle { int part; Box box; Coord gap; };
  std::vector<Obstacle> obst;
  Problem wires;                             // the same parts with only the nets that matter here
  // The same wires laid out for the inner loop: per net the box of its fixed pins and its pins on big parts.
  struct BigPin { std::uint32_t slot; std::array<Point, 4> off; };
  struct Wire { Box fixed; std::uint32_t first, last; };
  std::vector<BigPin> big_pins;
  std::vector<Wire> net_list;
  bool plain_outline = true;                 // the board is its box: nothing to ask the outline
  std::vector<Box> holes;                    // boxes of the cut-outs
  // Where the board is no rectangle: is the middle of each cell on it?  An outline can have thousands of points.
  Coord cell = 0;
  int nx = 0, ny = 0;
  std::vector<char> on_cells;

  Search(const Problem& problem, const ArrangeOptions& options) : p(problem), o(options), big(big_parts(problem)) {
    std::vector<char> in(p.parts.size(), 0);
    for (int b : big) {
      in[z(b)] = 1;
      std::array<Box, 4> bs;
      for (int r = 0; r < 4; ++r) bs[z(r)] = courtyard_box(p.parts[z(b)], r);
      box.push_back(bs);
    }
    const Coord row = std::min(o.pin_row_gap, std::min(p.region.x1 - p.region.x0, p.region.y1 - p.region.y0) * 15 / 100);
    for (std::size_t i = 0; i < p.parts.size(); ++i) {
      const Part& pt = p.parts[i];
      if (pt.movable) continue;
      in[i] = 1;
      const Box b = at(courtyard_box(pt, 0), pt.pos0);
      if (b.x1 <= p.region.x0 || b.x0 >= p.region.x1 || b.y1 <= p.region.y0 || b.y0 >= p.region.y1) continue;
      obst.push_back({static_cast<int>(i), b, static_cast<int>(pt.pins.size()) >= o.pin_row_pins ? row : 0});
    }
    for (int a : big) {
      gap.emplace_back();
      for (int b : big) {
        const Coord need = p.pair_clearance(a, b);
        gap.back().push_back(need > p.clearance ? need : o.gap);
      }
    }
    wires.parts = p.parts;
    wires.pins = p.pins;
    for (const auto& n : p.nets) {
      if (!n.signal || n.affinity) continue;
      PNet m = n;
      std::erase_if(m.pins, [&](int q) { return !in[z(p.pins[z(q)].part)]; });
      std::vector<int> on;
      for (int q : m.pins) on.push_back(p.pins[z(q)].part);
      std::sort(on.begin(), on.end());
      on.erase(std::unique(on.begin(), on.end()), on.end());
      if (on.size() >= 2 && on.size() <= kMaxNetParts) wires.nets.push_back(std::move(m));
    }
    for (const auto& n : wires.nets) {
      Wire w;
      w.first = static_cast<std::uint32_t>(big_pins.size());
      for (int q : n.pins) {
        const Pin& pin = p.pins[z(q)];
        const auto it = std::find(big.begin(), big.end(), pin.part);
        if (it == big.end()) w.fixed.add(p.parts[z(pin.part)].pos0 + pin.off[0]);
        else big_pins.push_back({static_cast<std::uint32_t>(it - big.begin()), {pin.off[0], pin.off[1], pin.off[2], pin.off[3]}});
      }
      w.last = static_cast<std::uint32_t>(big_pins.size());
      net_list.push_back(w);
    }
    if (p.outline.size() >= 3) {
      double twice = 0;
      for (std::size_t i = 0; i < p.outline.size(); ++i) {
        const Point a = p.outline[i], b = p.outline[(i + 1) % p.outline.size()];
        twice += static_cast<double>(a.x) * static_cast<double>(b.y) - static_cast<double>(b.x) * static_cast<double>(a.y);
      }
      plain_outline = std::abs(twice) / 2 >= 0.98 * static_cast<double>(p.region.x1 - p.region.x0) * static_cast<double>(p.region.y1 - p.region.y0);
    }
    if (!plain_outline) {
      const Coord w = p.region.x1 - p.region.x0, h = p.region.y1 - p.region.y0;
      cell = std::max<Coord>(250'000, std::max(w, h) / 400);
      nx = static_cast<int>(w / cell) + 1;
      ny = static_cast<int>(h / cell) + 1;
      for (int y = 0; y < ny; ++y)
        for (int x = 0; x < nx; ++x) on_cells.push_back(in_outline({p.region.x0 + x * cell + cell / 2, p.region.y0 + y * cell + cell / 2}) ? 1 : 0);
    }
    for (const auto& c : p.cutouts) {
      Box b;
      for (Point q : c) b.add(q);
      holes.push_back(b);
    }
  }

  // total_hpwl(wires, pl), without the walk through parts and pins.
  Coord wire_length(const Placement& pl) const {
    std::array<Point, kMaxBig> pos;
    std::array<std::uint8_t, kMaxBig> rot{};
    for (std::size_t i = 0; i < big.size(); ++i) {
      pos[i] = pl.pos[z(big[i])];
      rot[i] = pl.rot[z(big[i])];
    }
    Coord sum = 0;
    for (const Wire& w : net_list) {
      Box b = w.fixed;
      for (std::uint32_t k = w.first; k < w.last; ++k) b.add(pos[big_pins[k].slot] + big_pins[k].off[rot[big_pins[k].slot]]);
      sum += b.x1 - b.x0 + b.y1 - b.y0;
    }
    return sum;
  }
  bool on_board(Point q) const {
    const Coord x = (q.x - p.region.x0) / cell, y = (q.y - p.region.y0) / cell;
    return q.x >= p.region.x0 && q.y >= p.region.y0 && x < nx && y < ny && on_cells[static_cast<std::size_t>(y) * z(nx) + static_cast<std::size_t>(x)];
  }
  bool in_outline(Point q) const {
    bool in = false;
    for (std::size_t i = 0, j = p.outline.size() - 1; i < p.outline.size(); j = i++) {
      const Point a = p.outline[i], b = p.outline[j];
      if ((a.y > q.y) != (b.y > q.y) &&
          static_cast<double>(q.x - a.x) < static_cast<double>(b.x - a.x) * static_cast<double>(q.y - a.y) / static_cast<double>(b.y - a.y))
        in = !in;
    }
    return in;
  }
  // Boxes only, for the search: the corners and the middles of the sides on the board, no cut-out touched, inside its room.
  // settle() has the last word with the exact test.
  bool fits(int part, const Box& b) const {
    if (!plain_outline) {
      const Coord mx = (b.x0 + b.x1) / 2, my = (b.y0 + b.y1) / 2;
      for (Point q : {Point{b.x0, b.y0}, Point{b.x1, b.y0}, Point{b.x0, b.y1}, Point{b.x1, b.y1}, Point{mx, b.y0}, Point{mx, b.y1}, Point{b.x0, my}, Point{b.x1, my}})
        if (!on_board(q)) return false;
    }
    for (const Box& h : holes)
      if (h.intersects(b)) return false;
    const Part& pt = p.parts[z(part)];
    return !pt.has_room || (b.x0 >= pt.room.x0 && b.y0 >= pt.room.y0 && b.x1 <= pt.room.x1 && b.y1 <= pt.room.y1);
  }

  // Two parts on different sides are in each other's way only through their holes.
  bool share_side(int a, int b) const {
    const Part &x = p.parts[z(a)], &y = p.parts[z(b)];
    return x.side == y.side || !x.geom[0].through.empty() || !y.geom[0].through.empty();
  }
  static Coord overlap(const Box& a, const Box& b, Coord g) {
    const Coord dx = std::min(a.x1, b.x1) - std::max(a.x0, b.x0) + g, dy = std::min(a.y1, b.y1) - std::max(a.y0, b.y0) + g;
    return dx > 0 && dy > 0 ? std::min(dx, dy) : 0;
  }
  Coord overlaps(const Placement& pl) const {
    Coord sum = 0;
    std::array<Box, kMaxBig> at_now;
    for (std::size_t i = 0; i < big.size(); ++i) at_now[i] = at(box[i][pl.rot[z(big[i])]], pl.pos[z(big[i])]);
    for (std::size_t i = 0; i < big.size(); ++i) {
      const Box& b = at_now[i];
      const Coord out = std::max<Coord>(0, p.region.x0 + kEdgeRoom - b.x0) + std::max<Coord>(0, b.x1 - p.region.x1 + kEdgeRoom) +
                        std::max<Coord>(0, p.region.y0 + kEdgeRoom - b.y0) + std::max<Coord>(0, b.y1 - p.region.y1 + kEdgeRoom);
      sum += out;
      if (out == 0 && !fits(big[i], b)) sum += kOutside;
      for (std::size_t j = i + 1; j < big.size(); ++j)
        if (share_side(big[i], big[j])) sum += overlap(b, at_now[j], gap[i][j]);
      for (const auto& f : obst)
        if (share_side(big[i], f.part)) sum += overlap(b, f.box, std::max(gap[i][i], f.gap));
    }
    return sum;
  }

  // Exact: every big part on a legal spot, moved a little where the boxes were not enough.
  bool settle(Placement& pl, Legality& L) const {
    L.clear();
    for (std::size_t i = 0; i < p.parts.size(); ++i)
      if (!p.parts[i].movable) L.insert(static_cast<int>(i), pl.pos[i], pl.rot[i]);
    for (int b : big) {
      const Point want = pl.pos[z(b)];
      const int r = pl.rot[z(b)];
      bool found = L.legal(b, want, r);
      for (Coord d = kRepairStep; !found && d <= kRepairReach; d += kRepairStep) {
        std::optional<Point> best;
        std::int64_t best_d = 0;
        for (Coord u = -d; u <= d; u += kRepairStep)
          for (const Point q : {Point{want.x + u, want.y - d}, Point{want.x + u, want.y + d}, Point{want.x - d, want.y + u}, Point{want.x + d, want.y + u}}) {
            const std::int64_t e = (q.x - want.x) * (q.x - want.x) + (q.y - want.y) * (q.y - want.y);
            if ((!best || e < best_d) && L.legal(b, q, r)) {
              best = q;
              best_d = e;
            }
          }
        if (best) {
          pl.pos[z(b)] = *best;
          found = true;
        }
      }
      if (!found) return false;
      L.insert(b, pl.pos[z(b)], r);
    }
    return true;
  }

  std::optional<Arrangement> one(int start) const {
    const RngStream rng(o.seed, kStageArrange, static_cast<std::uint64_t>(start));
    std::uint64_t k = 0;
    auto u = [&] { return rng.uniform(k++); };
    auto between = [&](Coord a, Coord b) { return a + static_cast<Coord>(u() * static_cast<double>(std::max<Coord>(0, b - a))) / kLattice * kLattice; };
    const auto count = static_cast<std::uint64_t>(big.size());
    Placement pl = Placement::initial(p);
    const Box& g = p.region;
    const Coord inset = std::min<Coord>(5'000'000, std::min(g.x1 - g.x0, g.y1 - g.y0) / 4);
    for (int b : big) {
      pl.rot[z(b)] = static_cast<std::uint8_t>(rng.u64(k++) & 3);
      const Point c = middle(b, pl.rot[z(b)]);
      const Coord x = between(g.x0 + inset, g.x1 - inset), y = between(g.y0 + inset, g.y1 - inset);
      pl.pos[z(b)] = Point{x, y} - c;
    }
    auto cost_of = [&] { return wire_length(pl) + kOverlapWeight * overlaps(pl); };
    std::int64_t cost = cost_of();
    const double t0 = static_cast<double>(cost) * 0.02;
    for (int m = 0; m < o.moves; ++m) {
      const double done = static_cast<double>(m) / o.moves, t = t0 * std::pow(1e-3, done);
      const int a = big[rng.u64(k++) % count];
      const double kind = u();
      int c = -1;
      const Point pa = pl.pos[z(a)];
      const std::uint8_t ra = pl.rot[z(a)];
      Point pc{};
      if (kind < 0.6) {
        const Coord reach = std::max<Coord>(1'000'000, static_cast<Coord>(25e6 * (1 - done)));
        const Coord dx = between(-reach, reach), dy = between(-reach, reach);
        pl.pos[z(a)] = pa + Point{dx, dy};
      } else if (kind < 0.8 || count < 2) {
        pl.rot[z(a)] = static_cast<std::uint8_t>(rng.u64(k++) & 3);
        pl.pos[z(a)] = pa + middle(a, ra) - middle(a, pl.rot[z(a)]);  // turned about its middle
      } else {
        do c = big[rng.u64(k++) % count];
        while (c == a);
        pc = pl.pos[z(c)];
        const Point ma = middle(a, ra), mc = middle(c, pl.rot[z(c)]);
        pl.pos[z(a)] = pc + mc - ma;
        pl.pos[z(c)] = pa + ma - mc;
      }
      const std::int64_t now = cost_of();
      if (now <= cost || u() < std::exp(static_cast<double>(cost - now) / t)) {
        cost = now;
      } else {
        pl.pos[z(a)] = pa;
        pl.rot[z(a)] = ra;
        if (c >= 0) pl.pos[z(c)] = pc;
      }
    }
    if (overlaps(pl) >= kMaxOverlap) return std::nullopt;
    return arrangement(pl);
  }

  Arrangement arrangement(const Placement& pl) const {
    Arrangement r;
    r.parts = big;
    for (int b : big) {
      r.pos.push_back(pl.pos[z(b)]);
      r.rot.push_back(pl.rot[z(b)]);
    }
    r.hpwl = wire_length(pl);
    r.crossings = count_crossings(wires, pl);
    return r;
  }

  Point middle(int part, int rot) const {
    const Box b = box[z(static_cast<int>(std::find(big.begin(), big.end(), part) - big.begin()))][z(rot)];
    return Point{(b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2};
  }
};

}  // namespace

std::vector<int> big_parts(const Problem& p) {
  const double board = static_cast<double>(p.region.x1 - p.region.x0) * static_cast<double>(p.region.y1 - p.region.y0);
  std::vector<std::pair<double, int>> v;
  for (std::size_t i = 0; i < p.parts.size(); ++i) {
    if (!p.parts[i].movable) continue;
    const Box b = courtyard_box(p.parts[i], 0);
    const double a = static_cast<double>(b.x1 - b.x0) * static_cast<double>(b.y1 - b.y0);
    if (a >= kSmallShare * board) v.emplace_back(-a, static_cast<int>(i));
  }
  std::sort(v.begin(), v.end());
  std::vector<int> out;
  for (const auto& [a, i] : v)
    if (out.size() < kMaxBig && -a >= kBigShare * board) out.push_back(i);
  if (out.size() < 2) {  // a roomy board: its largest parts, though none is big
    out.clear();
    for (const auto& [a, i] : v)
      if (out.size() < kMaxFew) out.push_back(i);
  }
  return out;
}

std::vector<Arrangement> chip_arrangements(const Problem& p, const ArrangeOptions& o) {
  const Search s(p, o);
  if (s.big.empty()) return {};
  std::vector<std::optional<Arrangement>> got(z(o.starts));
  std::atomic<int> next{0};
  auto work = [&] {
    for (int i = next++; i < o.starts; i = next++) got[z(i)] = s.one(i);
  };
  std::vector<std::thread> pool;
  for (int i = 1; i < std::max(1, o.threads); ++i) pool.emplace_back(work);
  work();
  for (auto& t : pool) t.join();
  const auto alpha = static_cast<std::int64_t>(std::llround(o.alpha_cross_mm * 1e6));
  std::vector<Arrangement> all, out;
  for (auto& g : got)
    if (g) all.push_back(std::move(*g));
  const auto better = [&](const Arrangement& a, const Arrangement& b) { return a.hpwl + alpha * a.crossings < b.hpwl + alpha * b.crossings; };
  std::stable_sort(all.begin(), all.end(), better);
  auto different = [&](const Arrangement& a, const Arrangement& b) {
    for (std::size_t i = 0; i < a.pos.size(); ++i) {
      const Point d = a.pos[i] - b.pos[i];
      if (a.rot[i] != b.rot[i] || d.x * d.x + d.y * d.y >= o.apart * o.apart) return true;
    }
    return false;
  };
  const auto new_one = [&](const Arrangement& a) { return std::all_of(out.begin(), out.end(), [&](const auto& b) { return different(a, b); }); };
  Legality L(p);
  for (const auto& a : all) {
    if (out.size() >= kMaxArrangements) break;
    if (!new_one(a)) continue;
    Placement pl = Placement::initial(p);
    for (std::size_t i = 0; i < a.parts.size(); ++i) {
      pl.pos[z(a.parts[i])] = a.pos[i];
      pl.rot[z(a.parts[i])] = a.rot[i];
    }
    if (!s.settle(pl, L)) continue;
    Arrangement settled = s.arrangement(pl);  // it may have moved a little
    if (new_one(settled)) out.push_back(std::move(settled));
  }
  std::stable_sort(out.begin(), out.end(), better);
  return out;
}

}  // namespace tmk::place
