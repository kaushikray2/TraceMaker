// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
#include "passes/close_gaps.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <set>

#include "drc/connectivity.hpp"
#include "drc/copper.hpp"
#include "drc/drc.hpp"
#include "geom/shape.hpp"
#include "route/legalize.hpp"
#include "route/obstacles.hpp"
#include "route/router.hpp"

namespace tmk::passes {

namespace {

using drc::ItemKind;
using geom::Point;
using geom::Shape;
using model::NetId;

std::size_t z(int i) { return static_cast<std::size_t>(i); }

// The copper pieces of a board: KiCad's links (copper of one net that overlaps is joined), zone fills included.
struct Pieces {
  drc::CopperModel cm;
  std::unique_ptr<index::UniformGrid> grid;
  drc::Connectivity con;
  explicit Pieces(const model::Board& b) : cm(drc::build_copper(b)) {
    geom::Box all;
    for (const auto& it : cm.items) all.add(it.box);
    if (all.empty()) all = geom::Box{0, 0, 1, 1};
    grid = std::make_unique<index::UniformGrid>(all.inflated(1'000'000), 1'000'000, cm.items.size());
    for (std::size_t i = 0; i < cm.items.size(); ++i) grid->insert(static_cast<int>(i), cm.items[i].box);
    con = drc::compute_connectivity(b, cm, *grid, true);
  }
  // Per pad its piece, -1 for a pad without copper.
  std::vector<int> pads(const model::Board& b) const {
    std::vector<int> r(b.pads.size(), -1);
    for (std::size_t i = 0; i < cm.items.size(); ++i)
      if (cm.items[i].kind == ItemKind::Pad && cm.items[i].bare_of < 0 && cm.items[i].index >= 0) r[z(cm.items[i].index)] = con.root[i];
    return r;
  }
  // Pieces of each net that hold a pad or a zone fill.
  std::map<NetId, std::set<int>> of_nets() const {
    std::map<NetId, std::set<int>> g;
    for (std::size_t i = 0; i < cm.items.size(); ++i) {
      const auto& it = cm.items[i];
      if (it.net > 0 && it.bare_of < 0 && (it.kind == ItemKind::Pad || it.kind == ItemKind::Zone)) g[it.net].insert(con.root[i]);
    }
    return g;
  }
  int open() const {
    int n = 0;
    for (const auto& [net, g] : of_nets()) n += static_cast<int>(g.size()) - 1;
    return n;
  }
};

bool apart(const std::vector<int>& before, const std::vector<int>& after) {
  std::map<int, int> image;
  for (std::size_t p = 0; p < before.size(); ++p) {
    if (before[p] < 0) continue;
    const auto [it, fresh] = image.emplace(before[p], after[p]);
    if (!fresh && it->second != after[p]) return true;
  }
  return false;
}

// The faults of a board that a new or moved track can cause, per type. The fills are left out: they are refilled round the new copper.
std::map<std::string, int> faults(model::Board b, const model::DesignRules& rules) {
  for (auto& zn : b.zones) zn.fills.clear();
  drc::DrcOptions o;
  o.dangling = false;
  auto c = drc::run_drc(b, rules, o).counts();
  c.erase("unconnected_items");
  return c;
}

std::string item_name(const model::Board& b, const drc::CopperItem& it) {
  if (it.kind == ItemKind::Pad) {
    const auto& p = b.pads[z(it.index)];
    return (p.footprint >= 0 ? b.footprints[z(p.footprint)].reference : std::string("?")) + "." + p.number;
  }
  return it.kind == ItemKind::Via ? "via" : "track";
}

// One search on a fine lattice from the copper of one piece to that of any other piece of the net.
struct Search {
  const model::Board& b;
  route::Obstacles& obs;
  const CloseGapsOptions& opt;
  NetId net;
  Coord width, via_d, via_h;
  model::LayerMask layers;
  long work = 0;
  bool out_of_work = false;
  Coord slack = 0;

  Coord x0 = 0, y0 = 0, g = 0;
  int w = 0, h = 0, nl = 0;
  std::vector<std::int8_t> cell{}, via{};  // -1 unknown, 0 free, 1 needs copper moved, 2 blocked
  std::vector<std::int8_t> own{};          // 1 source copper, 2 target copper

  struct Node {
    Point p;
    int layer;
  };

  std::size_t id(int l, int x, int y) const { return (z(l) * z(h) + z(y)) * z(w) + z(x); }
  Point at(std::size_t n) const {
    const std::size_t k = n % (z(w) * z(h));
    return {x0 + static_cast<Coord>(k % z(w)) * g, y0 + static_cast<Coord>(k / z(w)) * g};
  }
  int layer_of(std::size_t n) const { return static_cast<int>(n / (z(w) * z(h))); }

  int soft_or(int soft, const std::function<int(Coord, bool)>& state) {
    // `soft`: with other nets' movable copper ignored; near enough only when the way misses it by no more than the slack.
    if (soft == 0) return 0;
    if (soft == 2 || slack <= 0) return 2;
    return state(-slack, false) == 0 ? 1 : 2;
  }
  int cell_state(std::size_t n) {
    auto& c = cell[n];
    if (c >= 0) return c;
    ++work;
    const Point p = at(n);
    const int l = layer_of(n);
    if (!(layers & model::layer_bit(l))) return c = 2;
    c = static_cast<std::int8_t>(soft_or(obs.disk_state(p, l, width / 2, net, 0, true), [&](Coord m, bool r) { return obs.disk_state(p, l, width / 2, net, m, r); }));
    return c;
  }
  int via_state(std::size_t n) {
    auto& c = via[n % (z(w) * z(h))];
    if (c >= 0) return c;
    ++work;
    const Point p = at(n);
    c = static_cast<std::int8_t>(soft_or(obs.via_state(p, via_d, via_h, net, 0, true), [&](Coord m, bool r) { return obs.via_state(p, via_d, via_h, net, m, r); }));
    return c;
  }

  // Marks the lattice nodes that lie in the copper of `it`.
  void mark(const drc::CopperItem& it, std::int8_t v) {
    const int ax = std::max(0, static_cast<int>((it.box.x0 - x0) / g)), bx = std::min(w - 1, static_cast<int>((it.box.x1 - x0) / g) + 1);
    const int ay = std::max(0, static_cast<int>((it.box.y0 - y0) / g)), by = std::min(h - 1, static_cast<int>((it.box.y1 - y0) / g) + 1);
    for (int y = ay; y <= by; ++y)
      for (int x = ax; x <= bx; ++x) {
        const Shape s = Shape::point({x0 + static_cast<Coord>(x) * g, y0 + static_cast<Coord>(y) * g}, 0);
        for (const auto& sh : it.shapes)
          if (geom::closer_than(sh, s, 1)) {
            for (int l = 0; l < nl; ++l)
              if (it.layers & model::layer_bit(l)) own[id(l, x, y)] = v;
            break;
          }
      }
  }

  // The cheapest way, or nothing. `align`: a point the lattice goes through (a pin's centre), so that a corridor with no room to spare
  // straight out of the pin is on it.
  std::vector<Node> run(const std::vector<const drc::CopperItem*>& from, const std::vector<const drc::CopperItem*>& to, const geom::Box& win, Point align) {
    g = opt.pitch;
    nl = b.copper_count();
    while (static_cast<double>(win.x1 - win.x0) / static_cast<double>(g) * static_cast<double>(win.y1 - win.y0) / static_cast<double>(g) * nl > 60e6) g += 5'000;
    x0 = align.x - (align.x - win.x0) / g * g;
    y0 = align.y - (align.y - win.y0) / g * g;
    w = static_cast<int>((win.x1 - x0) / g) + 1;
    h = static_cast<int>((win.y1 - y0) / g) + 1;
    if (w < 2 || h < 2) return {};
    const std::size_t per = z(w) * z(h), all = per * z(nl);
    cell.assign(all, -1);
    via.assign(per, -1);
    own.assign(all, 0);
    geom::Box goal;
    for (const auto* it : to) mark(*it, 2), goal.add(it->box);
    for (const auto* it : from) mark(*it, 1);
    std::vector<float> best(all, 1e30f);
    std::vector<std::int32_t> par(all, -1);
    using Q = std::pair<float, std::uint32_t>;
    std::priority_queue<Q, std::vector<Q>, std::greater<Q>> q;
    const float unit = static_cast<float>(g) * 1e-6f, via_cost = static_cast<float>(opt.via_cost_mm);
    auto heur = [&](std::size_t n) {
      const Point p = at(n);
      const double dx = static_cast<double>(std::max<Coord>({goal.x0 - p.x, p.x - goal.x1, 0})), dy = static_cast<double>(std::max<Coord>({goal.y0 - p.y, p.y - goal.y1, 0}));
      return static_cast<float>((std::max(dx, dy) + 0.41421356 * std::min(dx, dy)) * 1e-6);
    };
    for (std::size_t n = 0; n < all; ++n)
      if (own[n] == 1) best[n] = 0, q.emplace(heur(n), static_cast<std::uint32_t>(n));
    std::ptrdiff_t end = -1;
    const long limit = work + opt.work;
    std::vector<std::uint8_t> closed(all, 0);
    while (!q.empty()) {
      const std::size_t n = q.top().second;
      q.pop();
      if (closed[n]) continue;
      closed[n] = 1;
      if (own[n] == 2) {
        end = static_cast<std::ptrdiff_t>(n);
        break;
      }
      if (work > limit) {
        out_of_work = true;
        return {};
      }
      const int l = layer_of(n);
      const std::size_t k = n % per;
      const int x = static_cast<int>(k % z(w)), y = static_cast<int>(k / z(w));
      const float c0 = best[n];
      auto relax = [&](std::size_t m, float c) {
        if (closed[m] || c >= best[m] - 1e-7f) return;
        best[m] = c;
        par[m] = static_cast<std::int32_t>(n);
        q.emplace(c + heur(m), static_cast<std::uint32_t>(m));
      };
      for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
          if ((!dx && !dy) || x + dx < 0 || y + dy < 0 || x + dx >= w || y + dy >= h) continue;
          const std::size_t m = id(l, x + dx, y + dy);
          if (closed[m]) continue;
          const int st = cell_state(m);
          if (st == 2) continue;
          relax(m, c0 + unit * (dx && dy ? 1.41421356f : 1.f) * (st == 1 ? static_cast<float>(opt.soft_cost) : 1.f));
        }
      if (nl > 1 && via_d > 0) {
        // Only where the net's own copper is not already on the other layer: a through via costs the same from any layer.
        if (const int st = via_state(n); st != 2)
          for (int o = 0; o < nl; ++o)
            if (o != l && !closed[k + z(o) * per]) relax(k + z(o) * per, c0 + via_cost * (st == 1 ? static_cast<float>(opt.soft_cost) : 1.f));
      }
    }
    if (end < 0) return {};
    std::vector<Node> path;
    for (std::ptrdiff_t n = end; n >= 0; n = par[static_cast<std::size_t>(n)]) path.push_back({at(static_cast<std::size_t>(n)), layer_of(static_cast<std::size_t>(n))});
    std::reverse(path.begin(), path.end());
    return path;
  }

  bool clear(Point a, Point c, int l) {
    ++work;
    if (a == c) return true;
    const int s = obs.segment_state(a, c, l, width, net, true);
    if (s == 0) return true;
    if (s == 2 || slack <= 0) return false;
    return obs.segment_state(a, c, l, width - 2 * slack, net, false) == 0;
  }
};

// The lattice path as few tracks: every stretch between two vias is walked from its start, and each time the farthest vertex is taken that
// one straight track in one of eight directions, or two that meet at 45 degrees, reach legally.
void draw(Search& s, const std::vector<Search::Node>& path, std::vector<model::Track>& tracks, std::vector<model::Via>& vias) {
  std::vector<Search::Node> v;  // the vertices: ends, bends, layer changes
  for (std::size_t i = 0; i < path.size(); ++i) {
    if (i > 0 && i + 1 < path.size() && path[i - 1].layer == path[i].layer && path[i + 1].layer == path[i].layer &&
        path[i].p.x - path[i - 1].p.x == path[i + 1].p.x - path[i].p.x && path[i].p.y - path[i - 1].p.y == path[i + 1].p.y - path[i].p.y)
      continue;
    v.push_back(path[i]);
  }
  auto add = [&](Point a, Point c, int l) {
    if (a == c) return;
    model::Track t;
    t.a = a;
    t.b = c;
    t.width = s.width;
    t.layer = l;
    t.net = s.net;
    tracks.push_back(t);
  };
  // The bends of the ways from a to c with at most two octilinear tracks.
  auto elbows = [](Point a, Point c) {
    const Coord dx = c.x - a.x, dy = c.y - a.y, ax = std::abs(dx), ay = std::abs(dy), d = std::min(ax, ay);
    const Coord sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    std::vector<Point> r;
    if (d == 0 || ax == ay) return std::vector<Point>{c};
    r.push_back({a.x + sx * d, a.y + sy * d});                                   // 45 degrees first
    r.push_back(ax > ay ? Point{c.x - sx * d, a.y} : Point{a.x, c.y - sy * d});  // straight first
    return r;
  };
  for (std::size_t i = 0; i + 1 < v.size();) {
    if (v[i].layer != v[i + 1].layer) {
      if (vias.empty() || !(vias.back().pos == v[i].p)) {
        model::Via n;
        n.pos = v[i].p;
        n.size = s.via_d;
        n.drill = s.via_h;
        n.layer_top = 0;
        n.layer_bottom = s.nl - 1;
        n.net = s.net;
        vias.push_back(n);
      }
      ++i;
      continue;
    }
    std::size_t last = i + 1;
    while (last + 1 < v.size() && v[last + 1].layer == v[i].layer) ++last;
    std::size_t to = i + 1;
    Point bend = v[i + 1].p;
    for (std::size_t j = last; j > i + 1; --j) {
      bool ok = false;
      for (const Point e : elbows(v[i].p, v[j].p))
        if (s.clear(v[i].p, e, v[i].layer) && s.clear(e, v[j].p, v[i].layer)) {
          to = j;
          bend = e;
          ok = true;
          break;
        }
      if (ok) break;
    }
    add(v[i].p, bend, v[i].layer);
    add(bend, v[to].p, v[i].layer);
    i = to;
  }
}

}  // namespace

CloseGapsResult close_gaps(const model::Board& board, const model::DesignRules& rules, const CloseGapsOptions& opt,
                           const std::function<void(const std::string&)>& log) {
  CloseGapsResult res;
  // The working board: `cur` is a legal state at every moment; `src_t[i]` is the input's index of its track i, -1 for a new or moved one.
  model::Board cur = board;
  std::vector<int> src_t(board.tracks.size()), src_v(board.vias.size());
  for (std::size_t i = 0; i < src_t.size(); ++i) src_t[i] = static_cast<int>(i);
  for (std::size_t i = 0; i < src_v.size(); ++i) src_v[i] = static_cast<int>(i);
  auto pieces = std::make_unique<Pieces>(cur);
  res.open_before = pieces->open();
  if (res.open_before == 0) return res;
  const auto base_faults = faults(cur, rules);
  auto cur_faults = base_faults;
  const std::set<NetId> skip(opt.skip_nets.begin(), opt.skip_nets.end());

  auto movable_t = [](const model::Track& t) { return !t.locked && !t.tuning_pattern; };
  auto movable_v = [](const model::Via& v) { return !v.locked && !v.free; };

  // The obstacles of `cur`: unlocked tracks and vias as routed copper (owner = 0), the rest fixed. Rebuilt after every change.
  std::unique_ptr<model::Board> ob;
  std::unique_ptr<route::Obstacles> obs;
  auto rebuild = [&] {
    obs.reset();
    ob = std::make_unique<model::Board>(cur);
    std::erase_if(ob->tracks, movable_t);
    std::erase_if(ob->vias, movable_v);
    obs = std::make_unique<route::Obstacles>(*ob, rules);
    obs->set_soft_zones(true);
    if (opt.vias_off_pads > 0) obs->set_vias_off_pads(true, opt.vias_off_pads);
    for (const auto& t : cur.tracks)
      if (movable_t(t)) ob->tracks.push_back(t), obs->add_track(static_cast<int>(ob->tracks.size()) - 1, 0);
    for (const auto& v : cur.vias)
      if (movable_v(v)) ob->vias.push_back(v), obs->add_via(static_cast<int>(ob->vias.size()) - 1, 0);
  };
  rebuild();

  // The gaps: per net, each piece with a pad and the nearest other piece; the shortest first.
  struct Gap {
    NetId net;
    Coord dist;
    int a, b;  // copper items (of the pieces at that moment) nearest each other
  };
  auto gaps_of = [&](NetId net) {
    std::map<int, std::vector<int>> members;
    for (std::size_t i = 0; i < pieces->cm.items.size(); ++i) {
      const auto& it = pieces->cm.items[i];
      if (it.net == net && it.bare_of < 0 && it.kind != ItemKind::Zone && !it.shapes.empty()) members[pieces->con.root[i]].push_back(static_cast<int>(i));
    }
    std::vector<Gap> r;
    for (const auto& [ra, ia] : members) {
      Gap best{net, INT64_MAX, -1, -1};
      for (const auto& [rb, ib] : members) {
        if (rb == ra) continue;
        for (const int i : ia)
          for (const int k : ib) {
            const auto &p = pieces->cm.items[z(i)], &q = pieces->cm.items[z(k)];
            const Coord bx = std::max<Coord>({q.box.x0 - p.box.x1, p.box.x0 - q.box.x1, 0}), by = std::max<Coord>({q.box.y0 - p.box.y1, p.box.y0 - q.box.y1, 0});
            if (std::max(bx, by) >= best.dist) continue;
            double d = 1e30;
            for (const auto& s : p.shapes)
              for (const auto& t : q.shapes) d = std::min(d, geom::gap(s, t));
            if (static_cast<Coord>(d) < best.dist) best = {net, static_cast<Coord>(d), i, k};
          }
      }
      if (best.a >= 0) r.push_back(best);
    }
    std::stable_sort(r.begin(), r.end(), [](const Gap& p, const Gap& q) { return p.dist < q.dist; });
    return r;
  };
  std::vector<std::pair<Coord, NetId>> order;
  for (const auto& [net, g] : pieces->of_nets())
    if (g.size() > 1 && !skip.count(net))
      if (const auto gs = gaps_of(net); !gs.empty()) order.emplace_back(gs.front().dist, net);
  std::sort(order.begin(), order.end());

  // Puts the new state in place if it is no worse; returns why not.
  auto accept = [&](model::Board&& next, std::vector<int>&& nt, std::vector<int>&& nv) -> std::string {
    auto np = std::make_unique<Pieces>(next);
    if (apart(pieces->pads(cur), np->pads(next))) return "apart";
    if (np->open() >= pieces->open()) return "apart";
    auto nf = faults(next, rules);
    for (const auto& [type, n] : nf)
      if (const auto it = cur_faults.find(type); n > (it == cur_faults.end() ? 0 : it->second)) return "rules (" + type + ")";
    cur = std::move(next);
    src_t = std::move(nt);
    src_v = std::move(nv);
    pieces = std::move(np);
    cur_faults = std::move(nf);
    rebuild();
    return "";
  };

  // Moves the copper of other nets near the new tracks aside until the rules hold, all at once; false when it cannot.
  auto nudge = [&](std::vector<model::Track>& tr, std::vector<model::Via>& vi, model::Board& next, std::vector<int>& nt, std::vector<int>& nv, GapStep& step) {
    const Coord near = 1'000'000;
    std::vector<Shape> way;
    for (const auto& t : tr) way.push_back(Shape::segment(t.a, t.b, t.width / 2));
    for (const auto& v : vi) way.push_back(Shape::point(v.pos, v.size / 2));
    auto close = [&](const Shape& s) { return std::any_of(way.begin(), way.end(), [&](const Shape& u) { return geom::closer_than(s, u, near); }); };
    std::map<NetId, route::ConnRoute> of;
    model::Board rest = cur;
    rest.tracks.clear();
    rest.vias.clear();
    nt.clear();
    nv.clear();
    std::vector<int> lifted_t, lifted_v;
    const NetId net = tr.empty() ? vi.front().net : tr.front().net;
    for (std::size_t i = 0; i < cur.tracks.size(); ++i) {
      const auto& t = cur.tracks[i];
      if (t.net != net && movable_t(t) && close(Shape::segment(t.a, t.b, t.width / 2))) of[t.net].tracks.push_back(t), lifted_t.push_back(static_cast<int>(i));
      else rest.tracks.push_back(t), nt.push_back(src_t[i]);
    }
    for (std::size_t i = 0; i < cur.vias.size(); ++i) {
      const auto& v = cur.vias[i];
      if (v.net != net && movable_v(v) && close(Shape::point(v.pos, v.size / 2))) of[v.net].vias.push_back(v), lifted_v.push_back(static_cast<int>(i));
      else rest.vias.push_back(v), nv.push_back(src_v[i]);
    }
    std::vector<route::ConnRoute> routes(1);
    routes[0].tracks = tr;
    routes[0].vias = vi;
    const auto was = of;
    for (auto& [n, r] : of) routes.push_back(r);
    route::LegalizeOptions lo;
    lo.box_mm = std::clamp(3 * nm_to_mm(opt.slack), 0.05, 0.3);
    lo.margin_mm = 0.0006;  // past KiCad's 0.5 um tolerance; the default would push every tight pair near the way
    lo.subdivide_mm = 0.5;
    lo.outline = obs->outline();
    lo.hole_to_hole = obs->rules().router_hole_to_hole();
    lo.edge_clearance = obs->rules().router_edge_clearance();
    const auto lr = route::legalize_routes(rest, rules, routes, lo);
    step.max_move_mm = lr.max_move_mm;
    next = std::move(rest);
    std::size_t r = 1;
    for (const auto& [n, old] : was) {
      const auto& now = routes[r++];
      auto same_t = [](const model::Track& p, const model::Track& q) { return p.a == q.a && p.b == q.b && p.layer == q.layer; };
      for (const auto& t : now.tracks) {
        // An unmoved track keeps its identity in the file.
        int src = -1;
        for (const int i : lifted_t)
          if (cur.tracks[z(i)].net == n && same_t(cur.tracks[z(i)], t)) src = src_t[z(i)];
        next.tracks.push_back(t);
        nt.push_back(src);
        if (src < 0) ++step.moved;
      }
      for (const auto& v : now.vias) {
        int src = -1;
        for (const int i : lifted_v)
          if (cur.vias[z(i)].net == n && cur.vias[z(i)].pos == v.pos) src = src_v[z(i)];
        next.vias.push_back(v);
        nv.push_back(src);
        if (src < 0) ++step.moved;
      }
    }
    tr = routes[0].tracks;
    vi = routes[0].vias;
    for (const auto& t : tr) next.tracks.push_back(t), nt.push_back(-1);
    for (const auto& v : vi) next.vias.push_back(v), nv.push_back(-1);
  };

  for (const auto& [d0, net] : order) {
    const auto& nc = rules.class_for(cur.nets[z(net)].name);
    for (bool again = true; again;) {
      again = false;
      const auto gs = gaps_of(net);
      if (gs.empty()) break;
      std::set<std::pair<int, int>> pair_done;
      for (const auto& gap : gs) {
        const int ra = pieces->con.root[z(gap.a)], rb = pieces->con.root[z(gap.b)];
        if (!pair_done.insert(std::minmax(ra, rb)).second) continue;
        const auto &ia = pieces->cm.items[z(gap.a)], &ib = pieces->cm.items[z(gap.b)];
        GapStep step;
        step.net = net;
        step.from = item_name(cur, ia);
        step.to = item_name(cur, ib);
        if (gap.dist > opt.max_span) step.why = "far";
        else if (res.work > opt.work_total) step.why = "work";
        else {
          geom::Box win = ia.box;
          // The nearest ends, not the whole of two long tracks.
          const Point pa{std::clamp(ib.box.x0 / 2 + ib.box.x1 / 2, ia.box.x0, ia.box.x1), std::clamp(ib.box.y0 / 2 + ib.box.y1 / 2, ia.box.y0, ia.box.y1)};
          const Point pb{std::clamp(pa.x, ib.box.x0, ib.box.x1), std::clamp(pa.y, ib.box.y0, ib.box.y1)};
          win = geom::Box{};
          win.add(pa);
          win.add(pb);
          win = win.inflated(opt.window);
          const auto bd = obs->bounds();
          win.x0 = std::max(win.x0, bd.x0), win.y0 = std::max(win.y0, bd.y0), win.x1 = std::min(win.x1, bd.x1), win.y1 = std::min(win.y1, bd.y1);
          std::vector<const drc::CopperItem*> from, to;
          for (std::size_t i = 0; i < pieces->cm.items.size(); ++i) {
            const auto& it = pieces->cm.items[i];
            if (it.net != net || it.bare_of >= 0 || it.kind == ItemKind::Zone || !it.box.intersects(win)) continue;
            (pieces->con.root[i] == ra ? from : to).push_back(&it);
          }
          const Coord drill = std::max(nc.via_drill, rules.minimums.through_hole_diameter);
          const Coord via = std::max({nc.via_diameter, rules.minimums.via_diameter, drill + 2 * std::max<Coord>(rules.minimums.via_annular_width, 0)});
          Search s{cur, *obs, opt, net, std::max(nc.track_width, rules.minimums.track_width), via, drill, 0};
          for (int l = 0; l < cur.copper_count(); ++l)
            if (!(opt.no_track_layers & model::layer_bit(l)) && obs->rules().track_allowed(net, l)) s.layers |= model::layer_bit(l);
          if (!obs->rules().via_allowed(net)) s.via_d = 0;
          // The lattice through one end's centre, then through the other's: a corridor with no room to spare leaves only one of the two.
          std::string why = "no way";
          // When a way was found but its neighbours could not make room, once more with ways that need less of it.
          bool refused = false;
          for (const auto& [align, part] : {std::pair{ia.pos, 1}, {ib.pos, 1}, {ia.pos, 4}}) {
            if (part > 1 && !refused) continue;
            s.slack = opt.slack / part;
            const auto path = s.run(from, to, win, align);
            if (path.empty()) continue;
            std::vector<model::Track> tr;
            std::vector<model::Via> vi;
            draw(s, path, tr, vi);
            bool legal = true;
            for (const auto& t : tr) legal = legal && obs->segment_ok(t.a, t.b, t.layer, t.width, net);
            for (const auto& v : vi) legal = legal && obs->via_ok(v.pos, v.size, v.drill, net, 0);
            model::Board next;
            std::vector<int> nt, nv;
            if (legal) {
              next = cur;
              nt = src_t;
              nv = src_v;
              for (const auto& t : tr) next.tracks.push_back(t), nt.push_back(-1);
              for (const auto& v : vi) next.vias.push_back(v), nv.push_back(-1);
            } else {
              nudge(tr, vi, next, nt, nv, step);
              step.nudged = true;
            }
            why = accept(std::move(next), std::move(nt), std::move(nv));
            if (!why.empty()) {
              step.nudged = false;
              step.moved = 0;
              step.max_move_mm = 0;
              refused = true;
              continue;
            }
            step.closed = true;
            step.vias = static_cast<int>(vi.size());
            for (const auto& t : tr) step.length_mm += std::hypot(static_cast<double>(t.a.x - t.b.x), static_cast<double>(t.a.y - t.b.y)) * 1e-6;
            break;
          }
          if (!step.closed) step.why = s.out_of_work && why == "no way" ? "work" : why;
          step.work = s.work;
          res.work += s.work;
        }
        if (log) {
          char buf[256];
          if (step.closed)
            std::snprintf(buf, sizeof buf, "close: %s %s - %s: closed, %.1f mm, %d via%s%s", cur.nets[z(net)].name.c_str(), step.from.c_str(), step.to.c_str(), step.length_mm,
                          step.vias, step.vias == 1 ? "" : "s", step.nudged ? (", " + std::to_string(step.moved) + " tracks and vias moved").c_str() : "");
          else std::snprintf(buf, sizeof buf, "close: %s %s - %s: %s", cur.nets[z(net)].name.c_str(), step.from.c_str(), step.to.c_str(), step.why.c_str());
          log(buf);
        }
        const bool closed = step.closed;
        res.steps.push_back(std::move(step));
        if (closed) {
          again = true;  // the pieces changed
          break;
        }
      }
    }
    (void)d0;
  }

  res.open_after = pieces->open();
  std::vector<char> has_t(board.tracks.size(), 0), has_v(board.vias.size(), 0);
  for (std::size_t i = 0; i < cur.tracks.size(); ++i) {
    if (src_t[i] >= 0) has_t[z(src_t[i])] = 1;
    else res.tracks.push_back(cur.tracks[i]);
  }
  for (std::size_t i = 0; i < cur.vias.size(); ++i) {
    if (src_v[i] >= 0) has_v[z(src_v[i])] = 1;
    else res.vias.push_back(cur.vias[i]);
  }
  for (std::size_t i = 0; i < has_t.size(); ++i)
    if (!has_t[i]) res.gone_tracks.push_back(static_cast<int>(i));
  for (std::size_t i = 0; i < has_v.size(); ++i)
    if (!has_v[i]) res.gone_vias.push_back(static_cast<int>(i));
  return res;
}

}  // namespace tmk::passes
