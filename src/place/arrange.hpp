// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
#pragma once
// Arrangements of the big parts (doc 04 §14): full mode starts every annealing run from the same global placement, and the
// annealer's moves cannot carry a big chip across a board full of small parts, so every seed ends in the same arrangement of the
// big chips. Here the big movable parts are arranged first, alone, from many random starts by simulated annealing (Kirkpatrick,
// Gelatt, Vecchi, Science 1983) on the wires between them and the fixed parts; the distinct good ones are ranked, and the caller
// places everything else round the one it asks for. Which of them routes best only a route can tell.
#include <cstdint>
#include <vector>

#include "place/legality.hpp"

namespace tmk::place {

struct ArrangeOptions {
  std::uint64_t seed = 1;
  int threads = 1;                      // never changes the result
  int starts = 480;                     // random starts
  int moves = 6000;                     // annealing moves per start
  double alpha_cross_mm = 2.0;          // one crossing weighs as much as this much wire, in the ranking
  Coord gap = 2'000'000;                // free space between two big parts, unless the constraints ask for more
  Coord pin_row_gap = 8'000'000;        // free space in front of a fixed part with many pins (a connector), at most 15 % of the board's short side
  int pin_row_pins = 16;                // "many"
  Coord apart = 8'000'000;              // two arrangements are different when a part is turned, or this far away
};

struct Arrangement {
  std::vector<int> parts;               // the big parts, largest first
  std::vector<Point> pos;
  std::vector<std::uint8_t> rot;        // quarter turns; the side never changes
  std::int64_t hpwl = 0, crossings = 0; // of the signal nets between big and fixed parts
};

// The movable parts whose courtyard box covers at least 1.2 % of the board's box, largest first, at most eight. Where fewer than
// two are that big: the four largest of at least 0.4 %.
std::vector<int> big_parts(const Problem& p);

// At most 64 distinct legal arrangements, best first (empty without big parts, or when none fits). Deterministic for a seed.
std::vector<Arrangement> chip_arrangements(const Problem& p, const ArrangeOptions& o = {});

}  // namespace tmk::place
