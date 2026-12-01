# Phase 4 completion comparison: phase-4-end vs phase-3-end (2026-11-30)

Owner pre-tag condition (2026-11-30): report completion of phase-4-end
(shipped defaults) vs phase-3-end under the IDENTICAL seeded protocol on
the 92-board gate corpus; if phase-4-end loses completion anywhere, stop
before tagging.

## Protocol

- bench/run.py on the ML350 (container ai-router-backend:1.12.5-p3),
  tiers B (40) / C (30) / D (22) = 92 boards, --jobs 5 per tier.
- Both arms: --work 60000000 --threads 4, route args
  --seed 1 --variants 1 --no-gpu. The phase-4 arm adds
  --cleanup-work 20000000 (the flag does not exist at phase-3-end; it is
  part of the Phase 4 measurement protocol used by every Phase 4 A/B).
- Judge: run.py's KiCad DRC judge, untruncated (added_errors per board).
- Binaries (RelWithDebInfo, built on zorinbox-1, sha256 verified onto
  the ML350): phase-3-end eb77606 =
  9667efde05cca1b365ebdb699e12dff0339f8f8ee7836c245445774e711a68f4;
  phase-4-end 6f3764b =
  a760cb01d72bcbe639e1d723cc19c381c56e51041217bec7b539487d97d42085.
- Runs: ~/tm-gate/bench/results/cmp-p3-tier{B,C,D} and
  cmp-p4-tier{B,C,D} on the ML350; aggregator ~/tm-gate/cmp_aggregate.py;
  driver ~/tm-gate/cmp_campaign.sh.

## Integrity

The phase-4 arm reproduces the 2026-11-29 gate campaign
(gate-measure-tier{B,C,D}, binary built from 4b0db5d) on all 92 boards
for routed connections AND vias: 0 mismatches. 6f3764b differs from
4b0db5d only in docs/records and the --redecompose CLI validator.

## Results

| metric | phase-3-end | phase-4-end |
|---|---|---|
| fully routed boards | 38 | 38 |
| total routed connections (of 32,248) | 30,468 | 30,463 |
| total added DRC errors | 0 | 0 |

Fully routed by only one side:
- only phase-3-end: AmpOne_dev-AmpOne, bumps_bumps
- only phase-4-end: Hardware_Playground_multisensor_cr2032,
  rxadc_14_rxadc_14

Boards where phase-4-end routes FEWER connections (12):
Hardware_Playground_E3_Pcb_rev0.3 315->310 (-5), m2-electronics_m2fc
718->714 (-4), motor-high-current-sensors_CurrentSensorPCB_line
460->457 (-3), mini_mass_prog_bench_prog_rig 946->943 (-3),
DronPi_dronPi 339->337 (-2), PCIE-to-MXM-Adapter_PCIEx1toMXM3.0
157->155 (-2), bumps_bumps 330->329 (-1), AmpOne_dev-AmpOne 321->320
(-1), kitspace_ardfpga 193->192 (-1), kitspace_test-jig 259->258 (-1),
TCKB_Kicad_TCKB 562->561 (-1), MonApollo_analog-board 1088->1087 (-1).

Boards where phase-4-end routes MORE (9): kitspace_teensy-fx +4,
motor-3xdrv8833-hw_ver1 +4, EtherCAT_shield_v1 +3,
CoreOne-xCORE200-Original +3, MicroMaple +2, and +1 on
rxadc_14_rxadc_14, kitspace_OtterPill,
Hardware_Playground_multisensor_cr2032,
Hardware_Playground_sd_wav_pcm5100.

## Vias at equal completion

On the 36 boards fully routed in BOTH arms: phase-3-end 1,531 vias,
phase-4-end 1,390 vias (-141, -9.2%). (All-92 totals, where completion
differs per board: 8,688 vs 7,986.) The T1.3 gate criterion (>=20% via
reduction at equal completion, 0 added DRC) is NOT met on this framing
either; against the human reference on the gate record's set it was
-1.0% (bench/records/phase4a-via-gate-2026-11-29.md). 0 added DRC
holds on every board in both arms.

## Verdict and disposition

FAIL under the owner's condition: phase-4-end loses completion on 12
boards. Tagging held. Mechanism: at shipped defaults the only
routing-behaviour differences from phase-3-end are the judge flip
(--judge-via-mm default -1) and the #84-#86 clean-up changes; a
clean-up trade whose re-search fails can leave a ripped connection
open (issue #94).

Owner ruling 2026-11-30 (option 2): fix the clean-up restore - a
re-search that fails must restore the pre-trade state unconditionally -
then re-run this identical comparison. Pass bar, set before the
re-run: zero completion loss on every board vs phase-3-end; report
vias on the fully-routed-in-both set; name every board whose result
changes vs 6f3764b and explain why; ship a fail-before/pass-after
regression test; full ctest and both determinism gates green.
