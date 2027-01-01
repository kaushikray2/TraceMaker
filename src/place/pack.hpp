// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
#pragma once
// Packing for full boards (docs/04-placement.md §15): the legaliser puts parts down one after another and has no way back
// when the last ones do not fit. Here all movable parts are on the board from the start, overlaps allowed, and are moved until
// none is left: always a part that is in conflict, to the best of some places drawn at random; pairs that stay in each
// other's way weigh more and more (min-conflicts with breakout weights: Minton et al., AIJ 1992; Morris, AAAI 1993).
#include "place/legality.hpp"

namespace tmk::place {

struct PackOptions {
  std::uint64_t seed = 1;
  int threads = 1;
  int starts = 16;       // independent searches; the first that succeeds (by number, not by time) is taken
  int moves = 30'000;    // per search
};

struct PackResult {
  Placement pl;
  std::vector<int> failed;   // parts left out: without them the placement is legal (empty: everything fits)
  std::vector<int> nowhere;  // of these, the parts with no legal place even among the fixed parts alone
  int start = -1;            // the search that was taken
};

// `from`: where the parts would like to be. Failed parts keep their position of `Placement::initial`.
PackResult pack(const Problem& p, const Placement& from, const PackOptions& o);

}  // namespace tmk::place
