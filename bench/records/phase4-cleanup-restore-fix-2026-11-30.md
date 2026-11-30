# Phase 4 clean-up restore fix (issue #94) - re-run of the completion comparison

Date: 2026-11-30. Branch `tm-phase4-cleanup-restore`; fix commit fd0ca2f7 on
top of 6f3764b (record commit b84e06fd). Owner ruling 2026-11-30 (option 2:
fix first) reopened Phase 4 after the identical-protocol comparison in
bench/records/phase4-completion-comparison-2026-11-30.md showed the
6f3764b build losing completion on 12 boards vs phase-3-end.

## The defect, as diagnosed (corrects the first framing)

The clean-up passes restore a lifted connection exactly on any rejection;
a failed re-search never orphans its own connection. The loss came from
the `--cleanup-work` allowance acting on INCOMPLETE boards:

1. The issue-84 restore fired whenever an allowance was present, so a run
   ending away from its best state restored it and ran the funded clean-up,
   changing the state the later rounds and the route_job rescue inherit.
2. Funded trades kept in relaxed (clearance-ramp) rounds could be legal
   only under the relaxed rules; the legalising round dropped them and
   does not search (Hardware_Playground_E3_Pcb_rev0.3: Z_DIR and FAN_PWM
   taken over "2 not legal under these rules").
3. Funded trades reshaped copper the rescue rounds build on.

Measured on E3 under the gate protocol: 315 routed with the allowance
off, 310 with it spent in every round; legalising-round takeovers went
from 315/0-not-legal (allowance off) to 313/2-not-legal (allowance on).

## The fix (fd0ca2f7)

- The allowance is spent only on a completely routed board: the budget
  raise in the clean-up block and the issue-84 restore-for-clean-up both
  require best_routed == connections. An incomplete board behaves exactly
  as if cleanup_work were 0 (the passes run only on budget left over), so
  its search trajectory is untouched.
- A trade kept in a relaxed round must also be legal under the board's
  own rules: the after-route passes mirror the board in a second
  Obstacles built on the strict rules (RouterOptions::strict_rules, set
  for ramp variants where state_recheck is set) and reject a trade whose
  new copper the state recheck would drop; the old copper is restored
  exactly. With no ramp the mirror never builds.
- tidy_sweep unchanged. --cleanup-work help and the field comment state
  the complete-board scope (contract-visible; goes in the Handoff Note).
- Tests: the issue-84 / issue-89 cases (test_cleanup_allowance) and the
  issue-85 case (test_batch_p4) were built on the allowance acting on an
  incomplete board and are reworked with the supersession recorded in
  their comments; the incomplete-board constructions now assert the
  allowance is inert (fail on the pre-change code, pass now). The funded
  path on complete boards keeps its coverage.

## Re-run (identical protocol, ML350)

bench/run.py, tiers B/C/D (40/30/22 = 92 boards), --work 60000000,
--threads 4, --jobs 5, route args `--seed 1 --variants 1 --no-gpu
--cleanup-work 20000000`, untruncated KiCad 10.0.8 judge (image
ai-router-backend:1.12.5-p3). Phase-3 arm: the stored cmp-p3 results
(eb77606, binary 9667efde...). Fixed arm: cmp-p4fix, binary
tracemaker-p4fix sha256 efffed3f1fafe571e363374241e2d1ec45e10bab6ff504fdbf3f95d3fbf75e2f
(container build of fd0ca2f7, ubuntu:26.04 / GCC 15, RelWithDebInfo).
All three tier runs exit 0. Aggregator: ~/tm-gate/cmp_aggregate_fix.py.

| | phase-3-end | phase-4 FIXED |
|---|---|---|
| fully routed | 38 | 38 (identical set) |
| total routed | 30,468 / 32,248 | 30,468 / 32,248 |
| added DRC errors | 0 | 0 |
| nonzero exits | 54 | 54 |

**Pass bar (owner condition 1): MET.** No board routes fewer connections
than phase-3-end - in fact no board differs from phase-3-end in routed
count at all; the completion is board-for-board identical on all 92.

**Vias at equal completion (owner condition 2):** on the 38 boards fully
routed in both arms, phase-3-end 1,699 vias vs FIXED 1,591 vias
(-108, -6.4%), 0 added DRC. The T1.3 gate criterion (>=20% via reduction
at equal completion) is still NOT MET, as ruled on 2026-11-30; Phase 4
closes on the honest record.

**Changes vs 6f3764b (owner condition 3):** 54 of 92 boards changed;
every change is the allowance no longer acting on incomplete boards.
The 12 boards that lost at 6f3764b all recovered to their phase-3-end
counts: E3_Pcb_rev0.3 310->315, m2-electronics_m2fc 714->718,
MonApollo_analog-board 1087->1088, bumps_bumps 329->330 (fully routed),
AmpOne_dev-AmpOne 320->321 (fully routed), DronPi_dronPi 337->339,
PCIE-to-MXM-Adapter 155->157, TCKB_Kicad_TCKB 561->562,
kitspace_ardfpga 192->193, kitspace_test-jig 258->259,
mini_mass_prog_bench_prog_rig 943->946,
motor-high-current-sensors_CurrentSensorPCB_line 457->460.
The 9 boards that gained at 6f3764b returned to their phase-3-end
counts (the gains came from the same allowance trajectory):
EtherCAT_shield_v1 239->236, kitspace_teensy-fx 181->177,
motor-3xdrv8833-hw_ver1 191->187, CoreOne-xCORE200-Original 753->750,
MicroMaple 102->100, Hardware_Playground_multisensor_cr2032 205->204,
Hardware_Playground_sd_wav_pcm5100 392->391, kitspace_OtterPill 125->124,
rxadc_14_rxadc_14 124->123. The remaining 33 changed boards have identical
routed counts; only vias moved (up on incomplete boards, where the funded
clean-up no longer runs - e.g. Aleste-520EX 88->134 vias at 1180 routed;
slight moves on complete boards, where it still runs). No board's added
DRC changed (0 throughout).

## Verification

- Host (zorinbox-1, RelWithDebInfo): full tm_tests 421 passed / 15
  skipped, 2,496,086 assertions; full ctest 588 - thread_determinism,
  seed_determinism (577 s) and deterministic_mode all Passed; the sole
  failure was the issue-85 batch case before its rework ([batch_p4] and
  [cleanup_allowance] pass in full after it).
- Container (ubuntu:26.04, GCC 15) at fd0ca2f7: build, cli.md gen --check,
  tm_tests 420 passed / 16 skipped, 2,496,079 assertions - all exits 0;
  full ctest with the PCBench corpus mounted: 588 tests, 0 failed (560 passed, 28 standing tool/fixture skips); thread_determinism, seed_determinism (550 s) and deterministic_mode (552 s) all Passed.
- Fail-before/pass-after: with the fix stashed, the two reworked
  allowance cases fail (7 assertions) and the two preserved cases pass;
  with the fix, all pass.

Status: the re-run passes and is reported to the owner. Per the ruling,
no merge to development/main, no phase-4-end tag and no Handoff Note
until he confirms.
