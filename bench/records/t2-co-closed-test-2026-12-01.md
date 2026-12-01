# co_closed unit test - the T2 item 3 prerequisite, and a correction to 5c3db9b's evidence claim (2026-12-01)

## The gap

Phase 1 commit 5c3db9b (tm-phase1) described the chains co_closed reporting as resting on
source + unit evidence. The Phase 1 review loop found that no test in tests/ mentioned
co_closed - not at phase-1-end (91fd302) and not at the tip (grep-verified 2026-11-30).
The sweep logic itself was source-verified sound; the unit-evidence half of the claim was
not backed when it was made. This record corrects that claim. History stays: 5c3db9b is
not rewritten.

## The test (commit 898cdac1, branch tm-co-closed-test)

tests/test_fit_rules.cpp, case [chains][co_closed]: "chains --apply: a blocker's own open
connection closed by the joint run is reported co_closed" (16 assertions).

Fixture: two walls run edge to edge on both copper layers - net B's wall at x=8 (its pads
west of it, joined by stubs) and net W's wall at x=20 (pads on the wall). Net T's pads sit
on opposite sides of both walls, so the baseline leaves T open; B's third pad sits east of
W's wall, so the baseline leaves that B connection open too (baseline open = 2, asserted).
T's chain lifts B and W near its route and the joint run routes all three nets together;
B's re-route joins its third pad as a side effect. Assertions: the tally counts exactly
one closed_joint (T) and one co_closed; T's row is closed + joint with no co_closed key;
B's row is closed with co_closed true (the count and the net the owner asked for); the
applied block reports chains_closed 2, open 2 -> 0, written; the written board re-measures
at 0 open connections. Budgets: baseline_work = work = 2,000,000, threads 1, apply mode.

## Discrimination (mutation check)

With the co_closed assignment in src/app/chains.cpp suppressed, the case FAILS (tally and
B-row assertions, exit 42). Restored, it passes. The test is not vacuous, and it shows
co_closed is set by the production path, with the right count on the right net - the
stop-and-report condition (co_closed wrong or never set) does not arise, so T2 item 3 is
unblocked once this lands.

## Verification

- Host (zorinbox-1, RelWithDebInfo): [co_closed] 16 assertions pass; [chains] 30
  assertions in 2 cases pass.
- Container (ubuntu:26.04, gcc-15 recipe): full ctest 589 tests, 100% passed, 0 failed -
  the new case passed in 6.64 s; thread_determinism Passed (23.55 s), seed_determinism
  Passed (549.78 s), deterministic_mode Passed (548.51 s). tm_tests 422 passed /
  15 skipped, 2,496,102 assertions.
- No engine code changes: the lane is tests + this record + the plan status only.
