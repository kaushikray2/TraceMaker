// Copyright (C) 2026 SiliconBrane Inc.
//
// This file is part of TraceMaker (SiliconBrane fork).
//
// TraceMaker is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// TraceMaker is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with TraceMaker. If not, see <https://www.gnu.org/licenses/>.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <functional>
#include <string>

namespace tmk::app {

// --judge-via-mm (issue 83): the value is exactly -1 (the clean-up judges at the price its own
// search paid) or a non-negative price up to 1000 mm. Any other negative silently selected the
// aligned price in judge_via_nm(), while both surfaces validated a plain -1..1000 range. The
// CLI flag and the batch manifest key validate through this one predicate so the two cannot
// drift apart again.
inline bool judge_via_mm_valid(double v) { return v == -1.0 || (v >= 0.0 && v <= 1000.0); }

// route-batch (issue #22): route every board of a JSON manifest in this process, through
// one global thread pool bounded by one thread cap for the whole batch. The manifest:
//
//   {"threads": 16,                       // optional batch-wide defaults
//    "options": {"seed": 42, "work": 3000000},
//    "jobs": [{"input": "a.kicad_pcb", "output": "a_routed.kicad_pcb",
//              "json": "a.json",          // optional; default: the output with a .json extension
//              "options": {"seed": 7}},   // per-board overrides of the batch options
//             ...]}
//
// Option keys mirror the route flags in snake_case, each validated to its flag's range and
// defaulting exactly as the flag does when a manifest omits it. The Phase 4 options are
// included (issue #80): "redecompose", "optimize_copper", "via_search_mult", "judge_via_mm"
// and "stitch_pair_transitions", and "cleanup_work" (issue #85), and "layer_aware_mst"
// (issue #67) - plus
// "stitch_vias"/"stitch_returns", the stitch pass's
// enabling options, without which the pass (and so pair-transition stitching) can never run
// in a batch job. (Explicit pair nets have no manifest form: pair nets are net ids the job
// resolves from the loaded board, and named pairs already reach batch jobs on their own.)
// The batch summary totals the jobs' banked redecomp counters (job_redecomp_rounds /
// job_redecomp_changed, issue #74) across all jobs.
//
// Paths are resolved against the manifest's directory. Each board writes the same result
// JSON a single `route --json` run writes; a board that fails (unreadable, bad option,
// route error) gets an error result JSON instead and never stops the batch. The return
// value is the batch exit code: 0 every board complete, 3 some board left connections
// open, 1 some board failed to run, 2 the manifest itself is unusable. Log lines are
// delivered through `log`, already prefixed per board.
int run_batch(const std::string& manifest_path, int threads_override, const std::string& summary_out,
              const std::function<void(const std::string&)>& log);

}  // namespace tmk::app
