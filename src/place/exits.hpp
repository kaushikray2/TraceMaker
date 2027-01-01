// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
#pragma once
// Ways out of a chip's pins (design doc 04 §16): the strip straight out from each surface-mount signal pin on the rim of a part
// with many pads. Another part's copper in it stands in the way of the track or of the via the pin needs, and costs more the nearer
// it is to the pin. Part of the annealer's cost when Problem::exit_weight > 0.
#include <cstdint>
#include <vector>

#include "place/wirelength.hpp"

namespace tmk::place {

inline constexpr Coord kExitLength = 3'500'000;  // of the strip, from the outer end of the pad
inline constexpr Coord kExitMargin = 100'000;    // on each side of the pad
inline constexpr int kExitPads = 12;             // surface-mount pads a part has to have

// Fills Part::board_nets and PartGeom::exits, and sets exit_weight. Parts turned by an odd angle get none.
void add_exits(Problem& p, const model::Board& b, const std::vector<int>& part_of_fp, double weight);

// What parts a and b block of each other's ways out (nm): for each way the part of its width that is covered times the length left
// behind the nearest copper. A part that has the pin's own net blocks nothing.
std::int64_t exits_blocked(const Problem& p, int a, Point pa, int ra, int b, Point pb, int rb);
// Over all pairs of parts (reference path).
std::int64_t exits_blocked(const Problem& p, const Placement& pl);

}  // namespace tmk::place
