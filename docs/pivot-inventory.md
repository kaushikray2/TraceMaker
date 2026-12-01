---
status: historical
code: []
---

# Pivot inventory — implemented work preserved at the 2026-11-29 pivot (T0.5)

Pivot base: `tm-phase4-cpu` @ `4b0db5d`, tagged `pivot-2026-11-29`. `main` @ `cbd07bb`
(= phase-3-end + close-out + README). Plan of record: `docs/programme-plan.md`.
Every row names where the work lives and the tests that prove it. Dispositions are
the pivot plan's; nothing in this inventory is deleted or rewritten by the pivot.

| Feature (implemented) | Branch / tag | Where it lives | Proving tests | Disposition |
|---|---|---|---|---|
| Phase 1-2 core: paged/tiled NodeStore, radix heap, flat maps, `--deterministic`, `--route-open-only`, bystander-safe `--reroute-window` / `--reroute-net`, structured exit codes + `exit_reason`, heartbeat, `route-batch` | main / `phase-2-end` | `src/route/router.cpp`, `src/app/route_job.cpp`, `src/app/batch.cpp`, `src/app/main.cpp` | ctest gates `seed_determinism`, `deterministic_mode`; `tests/test_batch_p4.cpp` | **Kept, core contract** |
| Phase 3: escape proofs + `--finish-rip-walls` v2, `--escape-plan` / `--escape-release-open` / `--escape-stubs` (opt-in), chains clique solver, per-layer widths (#37), `--pair-negotiate` (#38), work accounting v2 | main / `phase-3-end` | `src/route/router.cpp`, `src/passes/`, `src/crules/` | `tests/test_escape.cpp`, `tests/test_escape_proof.cpp`, `tests/test_diff_pair.cpp`, `tests/test_layer_dir.cpp`, `tests/test_layer_limits.cpp`, `tests/test_rule_layer_context.cpp` | **Kept**; completion value re-measured in T2 |
| 4A: `--optimize-copper`, `--via-search-mult`, `--judge-via-mm` (default -1 since 724781e), `--cleanup-work`, rules-aware keep guard (#86) | `tm-phase4-cpu` | `src/route/router.cpp` (tidy_sweep / optimize_vias / lns_vias, `judge_via_nm`), flags in `src/app/main.cpp` | `tests/test_via_econ.cpp`, `tests/test_judge_align.cpp`, `tests/test_cleanup_allowance.cpp`, `tests/test_cleanup_guard.cpp` | **Kept** (merged at T1); no further via-polish slices |
| 4B: `--redecompose` (live MST re-decomposition, history-capped) | `tm-phase4-cpu` | `src/route/router.cpp` | `tests/test_redecomp.cpp` | **Kept, opt-in**; no further slices unless T2's tally shows topology opens |
| 4C: `--stitch-pair-transitions` (pair-transition return stitching) | `tm-phase4-cpu` | `src/passes/stitch.cpp` | tm_tests `[stitch]` cases | **Kept**; consumed by AI Router Phase 5 |
| #26 reporting half: `vias_by_layer_pair`, `length_by_layer`, headline `length_mm`, per-variant `vias` / `length_mm` in route.json | `tm-phase4-26-reporting` @ 4a5770e4, tag `archive/tm-phase4-26-reporting` | `src/app/route_job.cpp` / `.hpp`, `src/route/router.hpp` / `.cpp` | `tests/test_cost_report.cpp` (`[cost_report]`); lane ctest 588/588, output boards byte-identical on the proof boards | **Merged in T1** (694eb17) |
| `--layer-aware-mst` (disjoint-layer penalty in plan() + redecompose()) | `tm-phase4-layer-mst` @ aff9067e, tag `archive/tm-phase4-layer-mst` at the implementation commit c9ad9bae | `src/route/router.cpp` (`layer_penalty`), flag in `src/app/main.cpp`, batch key in `src/app/batch.cpp` | `tests/test_layer_mst.cpp` (`[layer_mst]`); A/B record `bench/records/phase4a-layer-mst-ab-2026-11-29.md` on the lane branch | **A/B finished 2026-11-29: FAILS its guardrail** (zero completion loss required; kitspace_d20 -4 routed, rvi_v2x -7 routed, vias -10.8% overall). Per plan T1.2 it merged only if it passed; **KILLED by owner ruling 2026-11-29** (not merged; preserved by the archive tag); re-measurement as a portfolio variant is T2 item 5 |
| Placer (`tracemaker-place`: full / routable / refine / eco / closure, `--scratch`, `--flip`, decap ties) | main | `src/place/` | tm_place_tests (ctest) | **Kept; consumed by AI Router Phase 3** via the adapter |
| Session server / daemon (doc 19) | main | `src/server/`, `src/session/` | `tests/test_session.cpp`, tm_server_tests | **Kept; hardened in T3** for the AI Router finisher |
| Audits (`return-paths`, `pairs`, `buses`, `escape`, `walled`, `causes`, `chains`, `footprint-check`, `fit-rules`, `cuts`) | main | `src/analysis/`, `src/app/` | tm_tests audit cases | **Kept; consumed by AI Router Phases 2/4/6** |
| crules (193 rules, impedance), generated pours, grid/return stitching, `--widen-power` / `-net` | main | `src/crules/`, `src/passes/` | tm_crules_tests, `tests/test_pour.cpp` | **Kept; consumed by AI Router Phases 2/5** |
| GPU / CUDA / Metal code | in tree, dormant | `src/gpu/` | n/a | **Abandoned** (2026-11-26); leave dormant, no work |

Programme notes (the cited source of most measured values) are archived in this
repo at `bench/records/notes/tracemaker-programme-notes.md`.
