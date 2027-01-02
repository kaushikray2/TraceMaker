// SPDX-License-Identifier: GPL-3.0-or-later
#include "passes/layout_fixes.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <set>

#include "crules/names.hpp"
#include "drc/copper.hpp"
#include "drc/refill.hpp"
#include "geom/shape.hpp"
#include "route/obstacles.hpp"

namespace tmk::passes {
namespace {

double dist_pt(model::Point a, model::Point b) {
  return std::hypot(static_cast<double>(b.x - a.x), static_cast<double>(b.y - a.y));
}

int single_copper_layer(const model::Board& board, model::LayerMask mask) {
  int found = -1;
  for (int l = 0; l < board.copper_count(); ++l) {
    if (mask & model::layer_bit(l)) {
      if (found >= 0) return -1;
      found = l;
    }
  }
  return found;
}

bool point_in_any_keepout(const model::Board& board, model::Point pt) {
  for (const auto& z : board.zones) {
    if (!z.rule_area || !(z.keepout_vias || z.keepout_tracks || z.keepout_pour) || z.outline.empty()) continue;
    if (geom::point_in_polygon(pt, z.outline.front())) return true;
  }
  return false;
}

model::NetId resolve_ground_net(const model::Board& board, const std::string& preferred) {
  if (!preferred.empty()) {
    if (const auto id = board.net_by_name(preferred); id > 0) return id;
  }
  for (const auto& n : board.nets) {
    if (n.id > 0 && crules::ground_like_name(n.name)) return n.id;
  }
  return 0;
}

// A via's diameter that keeps the board's minimum and its annular ring round `drill`.
Coord via_size(Coord wanted, Coord drill, const model::DesignRules& rules) {
  return std::max({wanted, rules.minimums.via_diameter, drill + 2 * std::max<Coord>(rules.minimums.via_annular_width, 0)});
}

bool point_in_pad_rect(model::Point pt, const model::Pad& pad, Coord margin) {
  const model::Point l = geom::rotate({pt.x - pad.pos.x, pt.y - pad.pos.y}, -pad.angle);  // board -> the pad's own axes
  return std::abs(l.x) <= pad.size_x / 2 - margin && std::abs(l.y) <= pad.size_y / 2 - margin;
}

}  // namespace

DecapViaResult add_decap_gnd_vias(const model::Board& board, const model::DesignRules& rules,
                                  std::vector<model::Track>& tracks, std::vector<model::Via>& vias,
                                  const DecapViaOptions& opt) {
  DecapViaResult res;
  if (board.copper_count() < 2) return res;

  model::Board w = board;
  route::Obstacles obs(w, rules);
  obs.set_soft_zones(opt.soft_zones);
  for (const auto& t : tracks) {
    w.tracks.push_back(t);
    obs.add_track(static_cast<int>(w.tracks.size()) - 1, 0);
  }
  for (const auto& v : vias) {
    w.vias.push_back(v);
    obs.add_via(static_cast<int>(w.vias.size()) - 1, 0);
  }

  // A via helps only where it meets its net's fill on another layer: without one it is a hole that joins nothing.
  const model::Board filled = drc::refill_zones(w, rules).board;
  auto meets_plane = [](const model::Board& b, model::Point at, model::NetId net, int from) {
    for (const auto& z : b.zones) {
      if (z.rule_area || z.net != net) continue;
      for (const auto& [l, pts] : z.fills)
        if (l != from && geom::point_in_polygon(at, pts)) return true;
    }
    return false;
  };
  std::vector<int> added;  // for each via put on, the layer of its stub
  const std::size_t first_t = tracks.size(), first_v = vias.size();

  const model::LayerMask all_copper = (model::LayerMask{1} << board.copper_count()) - 1;
  constexpr int kDx[8] = {1, 0, -1, 0, 1, -1, -1, 1};
  constexpr int kDy[8] = {0, 1, 0, -1, 1, 1, -1, -1};

  for (std::size_t fi = 0; fi < board.footprints.size(); ++fi) {
    const auto& fp = board.footprints[fi];
    if (crules::ref_letters(fp.reference) != "C" || fp.pads.size() != 2) continue;
    const auto& p0 = board.pads[static_cast<std::size_t>(fp.pads[0])];
    const auto& p1 = board.pads[static_cast<std::size_t>(fp.pads[1])];
    if (p0.net <= 0 || p1.net <= 0 || p0.net == p1.net) continue;
    const std::string& n0 = board.nets[static_cast<std::size_t>(p0.net)].name;
    const std::string& n1 = board.nets[static_cast<std::size_t>(p1.net)].name;
    const model::Pad* gnd_pad = nullptr;
    if (crules::ground_like_name(n0) && crules::power_like_name(n1) && !crules::ground_like_name(n1)) gnd_pad = &p0;
    else if (crules::ground_like_name(n1) && crules::power_like_name(n0) && !crules::ground_like_name(n0)) gnd_pad = &p1;
    if (!gnd_pad) continue;

    const int layer = single_copper_layer(board, gnd_pad->copper);
    if (layer < 0) continue;  // already THT or multi-layer
    ++res.decaps_found;

    bool served = false;
    for (const auto& v : w.vias) {
      if (v.net == gnd_pad->net && dist_pt(gnd_pad->pos, v.pos) <= static_cast<double>(opt.served_radius)) {
        served = true;
        break;
      }
    }
    if (!served) {
      for (const auto& op : board.pads) {
        if (op.net == gnd_pad->net && (op.copper & all_copper) == all_copper &&
            dist_pt(gnd_pad->pos, op.pos) <= static_cast<double>(opt.served_radius)) {
          served = true;
          break;
        }
      }
    }
    if (served) {
      ++res.already_served;
      continue;
    }

    const auto& nc = rules.class_for(board.nets[static_cast<std::size_t>(gnd_pad->net)].name);
    const Coord via_dr = std::max(nc.via_drill, rules.minimums.through_hole_diameter);
    const Coord via_d = via_size(nc.via_diameter, via_dr, rules);
    const Coord clear = std::max(nc.clearance, rules.minimums.clearance);
    const Coord stub_w = std::max<Coord>(nc.track_width > 0 ? nc.track_width : 250'000, 300'000);
    const Coord base_off = std::max(gnd_pad->size_x, gnd_pad->size_y) / 2 + via_d / 2 + clear + 50'000;

    bool placed = false;
    for (Coord r = base_off; r <= opt.max_offset && !placed; r += 250'000) {
      for (int dir = 0; dir < 8 && !placed; ++dir) {
        const Coord dx = (dir < 4) ? kDx[dir] * r : static_cast<Coord>(std::llround(static_cast<double>(kDx[dir] * r) * 0.70710678));
        const Coord dy = (dir < 4) ? kDy[dir] * r : static_cast<Coord>(std::llround(static_cast<double>(kDy[dir] * r) * 0.70710678));
        const model::Point cand{gnd_pad->pos.x + dx, gnd_pad->pos.y + dy};
        if (point_in_any_keepout(board, cand)) continue;
        if (!meets_plane(filled, cand, gnd_pad->net, layer)) continue;
        if (!obs.via_ok(cand, via_d, via_dr, gnd_pad->net, 0)) continue;
        if (!obs.segment_ok(gnd_pad->pos, cand, layer, stub_w, gnd_pad->net)) continue;

        model::Via nv;
        nv.pos = cand;
        nv.size = via_d;
        nv.drill = via_dr;
        nv.layer_top = 0;
        nv.layer_bottom = board.copper_count() - 1;
        nv.type = model::ViaType::Through;
        nv.net = gnd_pad->net;
        w.vias.push_back(nv);
        obs.add_via(static_cast<int>(w.vias.size()) - 1, 0);
        vias.push_back(nv);
        ++res.vias_added;

        model::Track st;
        st.a = gnd_pad->pos;
        st.b = cand;
        st.width = stub_w;
        st.layer = layer;
        st.net = gnd_pad->net;
        w.tracks.push_back(st);
        obs.add_track(static_cast<int>(w.tracks.size()) - 1, 0);
        tracks.push_back(st);
        ++res.stubs_added;
        added.push_back(layer);
        placed = true;
      }
    }
  }
  // The stubs and vias themselves cut other fills: those left without their plane go again, with their stub.
  while (!added.empty()) {
    model::Board now = board;
    now.tracks.insert(now.tracks.end(), tracks.begin(), tracks.end());
    now.vias.insert(now.vias.end(), vias.begin(), vias.end());
    now = drc::refill_zones(now, rules).board;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < added.size(); ++i) {
      if (!meets_plane(now, vias[first_v + i].pos, vias[first_v + i].net, added[i])) continue;
      vias[first_v + kept] = vias[first_v + i];
      tracks[first_t + kept] = tracks[first_t + i];
      added[kept++] = added[i];
    }
    if (kept == added.size()) break;
    added.resize(kept);
    vias.resize(first_v + kept);
    tracks.resize(first_t + kept);
  }
  res.vias_added = res.stubs_added = static_cast<int>(added.size());
  return res;
}

EdgeFenceResult add_edge_via_fence(const model::Board& board, const model::DesignRules& rules,
                                   const std::vector<model::Track>& tracks, std::vector<model::Via>& vias,
                                   const EdgeFenceOptions& opt) {
  EdgeFenceResult res;
  if (board.copper_count() < 2 || opt.pitch <= 0) return res;
  const model::NetId gnd_net = resolve_ground_net(board, opt.net_name);
  if (gnd_net <= 0) return res;

  const auto eb = board.edge_bbox();
  if (eb.empty()) return res;
  const model::Point centroid{(eb.x0 + eb.x1) / 2, (eb.y0 + eb.y1) / 2};

  model::Board w = board;
  route::Obstacles obs(w, rules);
  obs.set_soft_zones(opt.soft_zones);
  for (const auto& t : tracks) {
    w.tracks.push_back(t);
    obs.add_track(static_cast<int>(w.tracks.size()) - 1, 0);
  }
  for (const auto& v : vias) {
    w.vias.push_back(v);
    obs.add_via(static_cast<int>(w.vias.size()) - 1, 0);
  }

  const auto& nc = rules.class_for(board.nets[static_cast<std::size_t>(gnd_net)].name);
  const Coord via_dr = std::max(nc.via_drill, rules.minimums.through_hole_diameter);
  const Coord via_d = via_size(nc.via_diameter, via_dr, rules);
  const Coord eff_setback = std::max(opt.setback, rules.minimums.copper_edge_clearance + via_d / 2 + 50'000);
  const double min_spacing = static_cast<double>(opt.pitch) * 0.5;

  // The straight pieces of the outline: lines, and the sides of rectangles and polygons.
  struct EdgeLine { model::Point a, b; };
  std::vector<EdgeLine> sides;
  for (const auto& g : board.graphics) {
    if (g.layer != "Edge.Cuts") continue;
    if (g.kind == model::Graphic::Kind::Line) sides.push_back({g.a, g.b});
    else if (g.kind == model::Graphic::Kind::Rect || g.kind == model::Graphic::Kind::Poly)
      for (std::size_t k = 0; k < g.pts.size(); ++k) sides.push_back({g.pts[k], g.pts[(k + 1) % g.pts.size()]});
  }
  for (const auto& g : sides) {
    const double dx = static_cast<double>(g.b.x - g.a.x);
    const double dy = static_cast<double>(g.b.y - g.a.y);
    const double len = std::hypot(dx, dy);
    if (len < 2.0 * static_cast<double>(eff_setback)) continue;

    // Two unit normals; pick the one pointing toward board centroid.
    double nx = -dy / len, ny = dx / len;
    const double midx = 0.5 * static_cast<double>(g.a.x + g.b.x);
    const double midy = 0.5 * static_cast<double>(g.a.y + g.b.y);
    if ((static_cast<double>(centroid.x) - midx) * nx + (static_cast<double>(centroid.y) - midy) * ny < 0.0) {
      nx = -nx;
      ny = -ny;
    }

    const int n_steps = std::max(1, static_cast<int>(std::floor((len - 2.0 * static_cast<double>(eff_setback)) / static_cast<double>(opt.pitch))) + 1);
    for (int s = 0; s < n_steps; ++s) {
      const double along = static_cast<double>(eff_setback) + static_cast<double>(s) * static_cast<double>(opt.pitch);
      if (along > len - static_cast<double>(eff_setback)) break;
      const model::Point cand{
          g.a.x + static_cast<Coord>(std::llround((dx / len) * along + nx * static_cast<double>(eff_setback))),
          g.a.y + static_cast<Coord>(std::llround((dy / len) * along + ny * static_cast<double>(eff_setback))),
      };
      ++res.sites_tried;
      if (point_in_any_keepout(board, cand)) {
        ++res.skipped_keepout;
        continue;
      }
      bool too_close = false;
      for (const auto& ev : w.vias) {
        if (ev.net == gnd_net && dist_pt(cand, ev.pos) < min_spacing) {
          too_close = true;
          break;
        }
      }
      if (too_close) continue;
      if (!obs.via_ok(cand, via_d, via_dr, gnd_net, 0)) {
        ++res.skipped_drc;
        continue;
      }

      model::Via nv;
      nv.pos = cand;
      nv.size = via_d;
      nv.drill = via_dr;
      nv.layer_top = 0;
      nv.layer_bottom = board.copper_count() - 1;
      nv.type = model::ViaType::Through;
      nv.net = gnd_net;
      nv.free = true;
      w.vias.push_back(nv);
      obs.add_via(static_cast<int>(w.vias.size()) - 1, 0);
      vias.push_back(nv);
      ++res.vias_added;
    }
  }
  return res;
}

int drop_untied_vias(const model::Board& board, const model::DesignRules& rules, const std::vector<model::Track>& tracks,
                     std::vector<model::Via>& vias, std::size_t first) {
  int dropped = 0;
  while (vias.size() > first) {
    model::Board w = board;
    w.tracks.insert(w.tracks.end(), tracks.begin(), tracks.end());
    w.vias.insert(w.vias.end(), vias.begin(), vias.end());
    const model::Board filled = drc::refill_zones(w, rules).board;
    auto untied = [&](const model::Via& v) {
      model::LayerMask in = 0;
      for (const auto& z : filled.zones) {
        if (z.rule_area || z.net != v.net) continue;
        for (const auto& [layer, pts] : z.fills)
          if (layer >= v.layer_top && layer <= v.layer_bottom && !(in & model::layer_bit(layer)) && geom::point_in_polygon(v.pos, pts))
            in |= model::layer_bit(layer);
      }
      return std::popcount(in) < 2;
    };
    const auto keep = std::stable_partition(vias.begin() + static_cast<std::ptrdiff_t>(first), vias.end(), [&](const model::Via& v) { return !untied(v); });
    const auto n = std::distance(keep, vias.end());
    if (n == 0) break;
    vias.erase(keep, vias.end());
    dropped += static_cast<int>(n);
  }
  return dropped;
}

ThermalViaResult add_thermal_via_arrays(const model::Board& board, const model::DesignRules& rules,
                                        const std::vector<model::Track>& tracks, std::vector<model::Via>& vias,
                                        const ThermalViaOptions& opt) {
  ThermalViaResult res;
  if (board.copper_count() < 2) return res;

  model::Board w = board;
  route::Obstacles obs(w, rules);
  obs.set_soft_zones(opt.soft_zones);
  for (const auto& t : tracks) {
    w.tracks.push_back(t);
    obs.add_track(static_cast<int>(w.tracks.size()) - 1, 0);
  }
  for (const auto& v : vias) {
    w.vias.push_back(v);
    obs.add_via(static_cast<int>(w.vias.size()) - 1, 0);
  }

  const Coord via_dr = std::max(opt.via_drill, rules.minimums.through_hole_diameter);
  const Coord via_d = via_size(opt.via_size, via_dr, rules);
  const Coord margin = std::max(opt.edge_margin, via_d / 2 + 50'000);

  for (std::size_t pi = 0; pi < board.pads.size(); ++pi) {
    const auto& pad = board.pads[pi];
    if (!drc::exposed_thermal_pad(board, pad, opt.pad_min_size)) continue;
    ++res.pads_found;

    int existing = 0;
    for (const auto& v : w.vias) {
      if ((v.net == pad.net || pad.net == 0 || v.net == 0) && point_in_pad_rect(v.pos, pad, 0)) ++existing;
    }
    if (existing >= opt.min_existing_vias) continue;

    const Coord span_x = pad.size_x - 2 * margin;
    const Coord span_y = pad.size_y - 2 * margin;
    if (span_x < 0 || span_y < 0) continue;

    const int nx = std::max(1, static_cast<int>(span_x / opt.pitch) + 1);
    const int ny = std::max(1, static_cast<int>(span_y / opt.pitch) + 1);
    const Coord x_start = -((nx - 1) * opt.pitch) / 2;
    const Coord y_start = -((ny - 1) * opt.pitch) / 2;

    int added_here = 0;
    for (int ix = 0; ix < nx; ++ix) {
      for (int iy = 0; iy < ny; ++iy) {
        const Coord lx = x_start + ix * opt.pitch;
        const Coord ly = y_start + iy * opt.pitch;
        const model::Point off = geom::rotate({lx, ly}, pad.angle);
        const model::Point cand{pad.pos.x + off.x, pad.pos.y + off.y};
        if (point_in_any_keepout(board, cand)) continue;
        // Exact DRC check against everything (including other nets & existing vias); same-net pad overlap is legal!
        if (!obs.via_ok(cand, via_d, via_dr, pad.net, 0)) continue;

        model::Via nv;
        nv.pos = cand;
        nv.size = via_d;
        nv.drill = via_dr;
        nv.layer_top = 0;
        nv.layer_bottom = board.copper_count() - 1;
        nv.type = model::ViaType::Through;
        nv.net = pad.net;
        w.vias.push_back(nv);
        obs.add_via(static_cast<int>(w.vias.size()) - 1, 0);
        vias.push_back(nv);
        ++res.vias_added;
        ++added_here;
      }
    }
    if (added_here > 0) ++res.pads_augmented;
  }
  return res;
}

}  // namespace tmk::passes
