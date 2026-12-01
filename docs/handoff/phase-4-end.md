---
status: current
code: []
---

# HANDOFF phase-4-end (contract: pre-v1 baseline - contract v1 lands with T3.1)

Pinned sha: a013f365683a14db9162172552e0315bb930fece (annotated tag `phase-4-end` on `main`)
Binaries: tracemaker (Linux x86-64; container build ubuntu:26.04 / GCC 15, `cmake --preset cpu-only`,
RelWithDebInfo, TM_ENABLE_CUDA=OFF) sha256 17bd40107b51d084dd4aa338d05133ff3097d77d5a3c9bba22d5b6e3214974b2

## Added since phase-2-end

### Documented flags (docs/reference/cli.md: 274 -> 285 flags, none removed)

`--clique`, `--clique-max-nets`, `--clique-variants`, `--clique-work`, `--no-clique`,
`--escape-release-open`, `--finish-rip-walls`, `--optimize-copper`, `--pair-negotiate`,
`--stitch-pair-transitions`, `--window`

### Hidden flags (registered in the empty CLI11 group; in neither cli.md nor --help)

These are contract surface exactly as registered in src/app/main.cpp; the route-batch JSON keys
(src/app/batch.cpp) are the same names in snake_case.

- `--via-search-mult` - double, range 0.0..100.0, default 1.0; batch key `via_search_mult`.
  "Multiplier on --via-cost-mm in the detailed searches only (via step, field, via drops,
  via-in-pad); the clean-up keeps its own price; 1 = the price it was"
- `--judge-via-mm` - double, default -1.0, valid values exactly -1 or 0..1000; batch key
  `judge_via_mm`. "Clean-up judge: track length (mm) one via is worth when the post-routing
  clean-up (optimize_vias, lns_vias, tidy sweep) decides whether to keep a re-route; -1 (the
  default) = the price the clean-up search itself paid (30 at the defaults); 2 = the price it
  was before the issue 67 flip"
- `--cleanup-work` - long, non-negative, default 0; batch key `cleanup_work`. "Clean-up
  allowance: work units the via clean-up (optimize_vias, lns_vias) may spend past the search
  budget once the board is completely routed (0 = none: it runs only on budget left over)"
- `--redecompose` - int, non-negative, default 0 = off; batch key `redecompose`. "Issue 68:
  re-run the spanning-tree decomposition of still-open multi-pin nets every N negotiation
  passes, at restarts, and as the live PathFinder history map grows, priced with that history
  (0 = off)"

### route.json fields (issue 26)

`vias_by_layer_pair`, `length_by_layer`, and a headline `length_mm`; every per-variant row now
carries `vias` and `length_mm`, and the winning variant's row also carries `optimized` /
`tidied`. All additions are additive; no existing field changed shape.

## Changed

- `--judge-via-mm` default 2.0 -> -1 (the clean-up judge now prices a via at the price the
  clean-up search itself paid). AI Router action: none required; expect fewer vias from
  clean-up at the shipped defaults.
- `--cleanup-work` scope (issue 94): the allowance is spent only once the board is completely
  routed (best == all connections). On an incomplete board it is inert, and the post-search
  restore no longer fires under an allowance there. **AI Router action: do not count on
  `--cleanup-work` for completion (AI Router 1.3) - it is a via-polish budget for completed
  boards only.**
- Trap A interaction: at the shipped defaults (`--judge-via-mm -1` with `--cleanup-work 0`),
  work- or time-capped runs run zero clean-up searches unless `--cleanup-work > 0` - and per
  the issue 94 scope above, that allowance now spends only on complete boards.
- Work accounting v2: route.json carries `work_accounting_version: 2`. Version 2 folds the
  pair leg checks and the via-shove / pin-rescue / via-retry work into the expansion count, so
  a budget calibrated under version 1 buys measurably less search under version 2 (about half
  the reach on the Nomad reference fixture). Recalibration hint: double the nominal `--work`
  to recover a v1-calibrated reach (20M v1 ~ 40M v2).

## Removed / deprecated

None. No flag, default (other than the two changes above) or JSON field was removed.

## Caveat (issue 70, open)

On a board with nothing to route, stitch vias can be counted in the route summary while not
written to the output .kicad_pcb. AI Router Phase 5 must not reconcile stitch-via counts
against the output board on nothing-to-route boards.

## Exit codes

0 = every connection routed; 3 = the job ran but connections remain open (see
`open_connections` in the route JSON); 1 = the job failed to run (unreadable board, refused
configuration); 2 = usage error. The 1/2 boundary is who refuses: syntax and conversion errors
from the argument parser (an unknown flag, a non-numeric value) exit 2; the binary's own
validation refusals exit 1 (e.g. `--deterministic` without a work budget, a malformed
`--window` value, an out-of-range value the parser accepts syntactically).

## Example invocations

    tracemaker route board.kicad_pcb -o out.kicad_pcb --seed 1 --threads 4 --work 60000000 --cleanup-work 20000000 --no-gpu
    tracemaker route board.kicad_pcb -o out.kicad_pcb --finish --finish-guard-walls

## Phase 4 outcome (evidence)

- Completion, identical seeded protocol (seed 1, variants 1, threads 4, work 60M; the Phase 4
  arm adds `--cleanup-work 20000000`), 92-board gate corpus, ML350: phase-4-end is identical
  to phase-3-end board-for-board - 38/38 fully routed (the same set), 30,468 routed
  connections, 0 added DRC. Records: bench/records/phase4-completion-comparison-2026-11-30.md
  (the pre-fix comparison), bench/records/phase4-cleanup-restore-fix-2026-11-30.md (the
  post-fix re-run).
- Gate verdict: the re-scoped Phase 4 criterion is NOT MET - vias on the 38
  fully-routed-in-both boards are 1,591 vs 1,699 (-6.4%) against the >=20% requirement, at
  equal completion with 0 added DRC. Gate record: bench/records/phase4a-via-gate-2026-11-29.md.
- Issue 96 (strict-rules mirror held phantom copper): fixed on this pin; the 92-board re-run
  is outcome-identical to the pre-fix build (0 of 92 boards changed; vias still 1,591 vs
  1,699). Record: bench/records/phase4-strict-mirror-96-2026-11-30.md.
- Verification at the pin (container, ubuntu:26.04 / GCC 15): full ctest 588 tests, 0 failed;
  thread_determinism, seed_determinism and deterministic_mode all Passed; tm_tests 420 passed
  / 16 skipped, 2,496,079 assertions; cli.md generation check clean.
