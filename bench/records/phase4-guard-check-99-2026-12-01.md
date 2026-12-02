# Issue 99 - guard-only check: build and acceptance record (2026-12-01)

The defence-in-depth check from the owner ruling of 2026-11-30 (the full fix stays PARKED
as measured-zero; frequency record: bench/records/phase4-guardfreq-99-2026-11-30.md).
Branch tm-phase4-99-guard, implementation commit a977f5fc on main 3bfe2af.

## What was built

src/app/route_job.cpp (+13 lines, purely additive): at the finish-ladder keep decision,
when guard_walls is on and the decision is about to price against a best_walled that was
never proved (best_walled_proved false) while the kept board still has connections open
(best_open > 0), the ladder increments a counter and logs a structured warning naming the
rung, the board, best_open and the stale best_walled. The keep decision itself is
unchanged. The final route summary gains one additive field, finish.guard_unproven,
emitted on guard_walls runs; no existing field changes shape. The field is documented in
docs/20-complete-routing.md and is noted for the Handoff Note of the release that carries
the check (the phase-4-end pin does not have the field).

Unit test (tests/test_fit_rules.cpp, [guard], 12 assertions): a fixture whose route stage
completes but whose zone refill drops a connection, so no why-open proof runs, forces the
stale state. It asserts the rung reports open_after 1, the counter is 1, exactly one
warning is logged, and that the same fixture with guard_walls off keeps the same rung and
writes a byte-identical board. Fail-before verified: without the route_job.cpp change the
case fails at the missing counter.

The same commit folds in the owner-directed plan correction: the T1 status line names the
protocol behind each via figure and records the -6.4% seeded-protocol figure (1,591 vs
1,699) as the result of record.

## Verification

- Container (ubuntu:26.04, gcc-15 recipe) on the final lane tree: full ctest 589 tests,
  100% passed, 0 failed; thread_determinism, seed_determinism (553.30 s) and
  deterministic_mode (532.63 s) all Passed; tm_tests 421 passed / 16 skipped,
  2,496,091 assertions; cli.md generation check exit 0 (no flag changes).
- Byte-identity campaign (zorinbox-1; finish ladder + --finish-guard-walls; seed 1,
  threads 4, work 60000000, cleanup-work 20000000): the unmodified build
  (sha256 c53872175f6dfde70ae0823ca393ff67a1748b6d09f05edccc9b962ca) against the lane
  build (sha256 7e7a88a839c93934d381e28c2bc55bd44f7b06a0e4ddf8bf39c442e8ab4d7c65;
  its src/ is the final lane tree's src/). Routed boards byte-identical on all 92 gate
  boards; finish.guard_unproven = 0 on all 92 boards.
- dorkyboard_keyboard exception, explained: its new-arm run was OOM-killed twice under
  parallel campaign load (exit 137, no output written). Measured peak RSS of the board's
  finish run is 14.3 GB, which the 24 GB build box cannot sustain alongside four
  campaign slots. Re-run solo on an idle box it completes (exit 3) and its output is
  byte-identical to the unmodified build's output (sha256 7964c3db5f1e15ffcfa8009dffffb3ecc0d03bcfcc64ec95ce99d97ae20595d0,
  reproduced by the unmodified build in two separate runs), with guard_unproven 0.

## State

Acceptance met on every leg. The branch is held for the owner's merge word; issue 99
stays open (guard-only). Re-measure trigger unchanged: after T3.3 or T3.4 lands, or if
guard_unproven is ever non-zero in a gate run - build the full fix then.
