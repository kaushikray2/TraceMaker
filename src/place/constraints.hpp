// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
#pragma once
// Placement constraints from outside (programme plan T3.1/T3.2): what the netlist does not say, written by the KiCad AI Router
// from the design intent, by a script or by hand, and read strictly (`tracemaker-place --constraints FILE`).
//
//   {
//     "version": 1,
//     "note": "free text, never acted on",
//     "ties":      [{"part": "C5", "pad": "1", "to": "U1", "to_pad": "14", "weight": 12}],   // pull this pad to that pad
//     "distances": [{"a": ["R1", "R2"], "b": ["L1"], "mm": 4, "soft": true},                 // courtyards at least this far apart, and drilled pins from courtyards
//                   {"a": ["U1"], "b": "*", "except": ["C5"], "mm": 1.5, "soft": true}],     // room round a part, for all but these
//     "rooms":     [{"refs": ["U7", "C9"], "rect": [10, 10, 40, 30]}],                       // these parts stay inside (mm, board axes)
//     "fixed":     ["J1"]                                                                    // these parts do not move
//   }
//
// Ties are objective-only pseudo-nets, as the decoupling ties of D25; a signal net weighs 10. Distances and rooms are part of
// legality. A soft distance gives way when the board is too full: full mode retries with half of every soft distance, then none.
// Without a file nothing here is active and placements are what they were. An unknown key, an unknown or ambiguous reference
// or an unknown pad is an error naming the entry: a typo must not silently drop a constraint.
#include <string>
#include <string_view>
#include <vector>

#include "core/units.hpp"
#include "geom/point.hpp"

namespace tmk::place {

using geom::Box;

struct TieSpec {
  std::string part, pad, to, to_pad, where;
  int weight = 10;
};
struct DistanceSpec {
  std::vector<std::string> a, b, except;
  bool all = false;  // "b": "*"
  Coord need = 0;
  bool soft = false;
  std::string where;
};
struct RoomSpec {
  std::vector<std::string> refs;
  Box rect;
  std::string where;
};
struct Constraints {
  std::string source, note;
  std::vector<TieSpec> ties;
  std::vector<DistanceSpec> distances;
  std::vector<RoomSpec> rooms;
  std::vector<std::string> fixed;
  bool has_soft() const;
};

Constraints parse_constraints(std::string_view json_text, const std::string& source = "constraints");
Constraints read_constraints(const std::string& path);

}  // namespace tmk::place
