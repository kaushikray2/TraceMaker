// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
#pragma once
// Closing the last gaps (doc 05 §88): a finished board's open connections once more, on a lattice so fine (20 um) that a way with no
// room to spare is found. The router's lattice is about a quarter of width plus clearance (0.1 mm on a usual board), so a gap between two
// fine-pitch tracks that is legal but only a few um wider than it must be is invisible to it, and such a connection stays open on a board
// that has a legal way for it.
//
// Every open connection is searched near its two ends with the router's exact checks. When no legal way exists but one that misses the
// rules by at most `slack` to unlocked tracks and vias, that copper is moved aside by a little (route/legalize.hpp). A connection is
// kept only when no pads that were joined come apart and the DRC finds no fault it did not find before (rule 4).
#include <functional>
#include <string>
#include <vector>

#include "model/board.hpp"
#include "model/rules.hpp"

namespace tmk::passes {

struct CloseGapsOptions {
  Coord pitch = 20'000;         // lattice pitch
  Coord slack = 100'000;        // how far a way may miss the rules to copper that can be moved (0 = legal ways only)
  Coord window = 4'000'000;     // the search stays this far around the box of the two ends
  Coord max_span = 200'000'000;  // connections whose ends are further apart are left alone
  double via_cost_mm = 1.5;     // cost of a via, mm of track
  double soft_cost = 5;         // a step over a place that needs copper moved costs this many steps
  long work = 1'500'000;        // legality checks per attempt (rule 5: work decides, not time)
  long work_total = 20'000'000;   // and of the whole pass
  Coord vias_off_pads = 2'000'000;  // vias keep clear of SMD pads narrower than this (0 = off)
  model::LayerMask no_track_layers = 0;
  std::vector<model::NetId> skip_nets;
};

struct GapStep {
  model::NetId net = 0;
  std::string from, to;  // "R5.1", "track", "via"
  bool closed = false;
  bool nudged = false;   // copper of other nets was moved
  int moved = 0;         // tracks and vias moved
  double max_move_mm = 0, length_mm = 0;
  int vias = 0;
  std::string why;       // when not closed: "no way", "work", "far", "rules", "apart"
  long work = 0;
};

struct CloseGapsResult {
  std::vector<GapStep> steps;
  // What changes: tracks and vias of the board given that go (indices, ascending) and the new ones.
  std::vector<int> gone_tracks, gone_vias;
  std::vector<model::Track> tracks;
  std::vector<model::Via> vias;
  int open_before = 0, open_after = 0;  // pieces of copper with a pad, per net, less one
  long work = 0;
  bool changed() const { return !tracks.empty() || !vias.empty() || !gone_tracks.empty() || !gone_vias.empty(); }
};

// Zone fills are ignored as obstacles (KiCad refills them) and count as copper that joins their net's items. Deterministic.
CloseGapsResult close_gaps(const model::Board& board, const model::DesignRules& rules, const CloseGapsOptions& opt = {},
                           const std::function<void(const std::string&)>& log = {});

}  // namespace tmk::passes
