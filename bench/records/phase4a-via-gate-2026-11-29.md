# Phase 4A via-ratio gate measurement at shipped defaults (2026-11-29)

Issue #67. Measured on the Phase 3 gate corpus (tiers B/C/D, 92 boards) with the shipped
tree tm-phase4-cpu @ 724781e - the tree where --judge-via-mm defaults to -1 (aligned clean-up
judge) behind the #86 rules-aware keep guard. Per-board data: phase4a-via-gate-2026-11-29.json
alongside this record. Baseline: bench/records/phase4a-via-baseline-gate3.json (gate3 runs at
eb77606) and phase4a-via-baseline-2026-11-28.md.

## Bottom line

On the baseline's own methodology (matched 83 boards with a human via count), the median
per-board via ratio fell from **1.667x to 1.310x** and the aggregate from
12070 to 7713 TraceMaker vias against the same 7245 human vias (1.666x -> 1.065x).
Boards above 1.0x: 69 -> 55; at or below human parity: 14 -> 28. **Zero added DRC
errors on all 92 boards.** The exit-gate criterion - median below 1.0x at equal-or-better
completion - is **not met**: the median is still 1.31x, completion under this measurement
protocol is lower than under the gate protocol (see the completion section), and on the
boards fully routed in both runs the median ratio is flat (1.737x -> 1.746x,
n=32). The remaining gap is a search-side via-economics problem, not a clean-up problem.

## Protocol

Campaign (this record): `bench/run.py --board-list <~/tm-gate3 tier list> --work 60000000
--threads 4 --jobs 5` per tier, three tiers concurrent, route args
`--seed 1 --variants 1 --no-gpu --cleanup-work 20000000`; --time defaults to 3600 s as a
safety stop with --work (no board hit it: time_limited is false on all 92). --judge-via-mm
was **not passed anywhere**: the shipped default (-1) is what ran. Host: ML350, Docker image
ai-router-backend:1.12.5-p3 (KiCad 10.0.8 judging), staging ~/tm-gate, run ids
gate-measure-tier{B,C,D}. Binary sha256 d72bb7fca37bf98a147dd71d6840799d5f886791263a1da8ddd429d1674a2d14
(built on zorinbox-1 from 724781e, RelWithDebInfo; hash verified identical on both hosts).

Baseline protocol (gate3, from phase4a-via-baseline-2026-11-28.md): bare `route`, 120 s
wall-clock limit, 8 threads (the full 8-variant portfolio), no route args, no work budget,
binary at eb77606. Deltas from the baseline run, all deliberate:

1. Binary eb77606 -> 724781e (Phases 4A-4C and the #71-#91 fix programme - the change under measurement).
2. Budget: 120 s wall-clock -> a deterministic 60,000,000 work units per board (the seeded
   measurement protocol every Phase 4 A/B since slice 2 has used; unseeded comparisons are
   not measurements under the programme rule, because the rescue stage races outside the
   deterministic contract).
3. Portfolio: 8 variants racing -> --variants 1, --threads 4.
4. --cleanup-work 20000000 added (the #81 clean-up allowance, in protocol for every Phase 4
   measurement since; without it budget-exhausted boards run zero clean-up searches).
5. Clean-up judge: the option did not exist at the baseline (hardcoded 2 mm); it now runs at
   its shipped default of -1 behind the #86 guard.
6. No refill in either run. Human reference (style_ref) is measured by the harness from each
   fixture's processed.kicad_pcb with the same counter in both runs; the router's own via
   count (route.json) agreed with the style counter on all 92 boards.

### The shipped default is what ran - functional proof

Before the campaign, tiny-8088_Computer was run three times at the campaign protocol in the
same container (run ids gate-check-*): with no --judge-via-mm flag, with --judge-via-mm -1,
and with --judge-via-mm 2. No-flag and -1 produced byte-identical output boards (md5
74a537a976e085d472f25325ae7309bf, 81 vias, 255/284 routed, 0 added errors); the 2 mm arm
produced a different board (85 vias). The default the campaign measured is the aligned judge.

## Headline results

Full measured set: 92 boards, 85 with a human via count; median ratio
1.2872; totals 7986/7504 vias; 56 above 1.0x.
(The full set adds dorkyboard_keyboard and mini_mass_prog_bench_prog_rig, which produced no
record in the gate3 runs and run cleanly here - ratios 0.764x and 1.059x, 0 added errors.
They are excluded from every matched comparison below.)

| set (matched to baseline) | boards (ref>0) | median ratio | baseline median | TM / human vias | baseline TM | above 1.0x | baseline |
|---|---|---|---|---|---|---|---|
| Tier B | 36 | 1.324 | 1.659 | 1781 / 1587 | 2254 | 25 | 29 |
| Tier C | 28 | 1.118 | 1.396 | 2945 / 2543 | 3977 | 16 | 21 |
| Tier D | 19 | 1.542 | 1.981 | 2987 / 3115 | 5839 | 14 | 19 |
| **All** | **83** | **1.310** | **1.667** | **7713 / 7245** | **12070** | **55** | **69** |

Per-board, 56 of the 83 ratios improved, 16 worsened, the rest unchanged.

## The equal-completion lens (read before quoting the headline)

A partially routed board carries fewer vias simply because it has less copper, so a via
comparison across two budget regimes flatters whichever run routed less. On the boards that
are fully routed in **both** runs (n=32 of the ratio set), the median ratio is
**1.746x now vs 1.737x at the baseline**, and totals are 1470 vs
1485 vias against 843 human - a 1.0% cut, inside the -3.9% the aligned
judge alone measured at fixed protocol in the #81 A/B. Sensitivity: restricting the matched
83 to boards at >= 0.9 completion in this run (n=67) gives a median of 1.381x.
Only one ratio-set board fell below 0.5 completion here (Aleste-520EX_aleste, 0.126; its
0.085x 'ratio' is an artefact of an almost-empty board and is named as such in the data).
Conclusion: at equal completion the shipped tree's via counts are essentially where the
baseline left them; the headline movement is the completion regime, plus large real gains
on specific heavy boards at the completions the seeded protocol reaches (LeeChee_1800:
673 -> 254 vias at 1103/1160 routed; MonApollo_analog-board: 697 -> 421 at 1087/1190).
Closing the rest needs via economics inside the search (layer assignment, via price during
search, dear-via portfolio variants), as the baseline record already warned.

## Completion vs the baseline run

Matched 90 boards: fully routed 38 (baseline 64); mean completion
0.9476 (baseline 0.9762); 51 boards lower, 0 higher,
the rest unchanged. This delta is the budget-regime change of delta 2/3 above, not an
engine regression at fixed budget: every board that overlaps a prior seeded run reproduces
that run's routed/open counts exactly (LeeChee_1800 1103/57, MonApollo_analog-board
1087/103, tiny-8088_Computer 255/29, mechkeys_MF68+10 375/40, rvi_v2x_hardware_V2X 457/22 -
all identical to the #81 A/B and the flip lane's bench at the same 60M seeded budget, and
the flipped tree reproduced its pre-flip base exactly there). At fixed seeded budget,
completion did not move; the gate protocol simply spends more search per board.

Boards whose KiCad completion fell vs the baseline run (baseline -> new):

- 96boards-robomezzi_96boards-robomezzi: 0.9929 -> 0.9752
- Aleste-520EX_aleste: 0.6513 -> 0.1263
- AmpOne_dev-AmpOne: 1.0000 -> 0.9969
- Apple-M0110-BT_Apple M0110: 1.0000 -> 0.9909
- CoreOne-xCORE200-Original_CoreOne: 0.9619 -> 0.8918
- DronPi_dronPi: 0.9688 -> 0.9574
- EUC-VESC_electronics_sept: 1.0000 -> 0.9940
- ErgodoneWithHole_ErgoDone: 0.9944 -> 0.9831
- EtherCAT_shield_v1_EtherCAT_shield_v1: 0.9081 -> 0.8860
- Hardware_Playground_E3_Pcb_rev0.3: 0.9848 -> 0.9451
- Hardware_Playground_sd_wav_pcm5100: 0.9949 -> 0.9899
- Hardware_Playground_serial_gw_ATMEGA328P: 1.0000 -> 0.9942
- Horticulture_Light_EQ_3-Band_light: 1.0000 -> 0.9787
- Keyboard_PCB_Keyboard: 1.0000 -> 0.9379
- KiCad-Library_Teensy_test_layout: 0.9880 -> 0.8898
- LeeChee_1800: 1.0000 -> 0.8858
- MicroMaple_MicroMaple: 0.9459 -> 0.9189
- Microdox-PCB_Microdox: 1.0000 -> 0.9910
- Microdox-PCB_Microdox-topMCU: 1.0000 -> 0.9907
- MonApollo_analog-board: 0.9198 -> 0.7936
- P8000_WDC_Emulator_P8000_WDC_Emulator: 0.9446 -> 0.8643
- PCIE-to-MXM-Adapter_PCIEx1toMXM3.0: 0.8404 -> 0.8245
- TCKB_Kicad_TCKB: 0.9579 -> 0.9279
- TOBS_HybridChargeController: 1.0000 -> 0.9952
- bumps_bumps: 1.0000 -> 0.9970
- digital_clock_led_clock_3_and_4_digit: 1.0000 -> 0.9842
- front-end-modules_LimeSDR_Sony: 0.9980 -> 0.9639
- jadonk_PocketBone: 1.0000 -> 0.9950
- kitspace_40-channel-hv-switching-board: 1.0000 -> 0.9659
- kitspace_OtterPill: 0.9343 -> 0.9124
- kitspace_ardfpga: 1.0000 -> 0.8972
- kitspace_d20_tri_r0.3: 0.7275 -> 0.6653
- kitspace_dropbot_control_board: 1.0000 -> 0.9902
- kitspace_sympetrum-v2%20FF1.1: 1.0000 -> 0.9863
- kitspace_teensy-fx: 0.9898 -> 0.9235
- kitspace_test-jig: 0.8904 -> 0.8836
- m2-electronics_m2fc: 1.0000 -> 0.9800
- mechkeys_58r-mxalps: 1.0000 -> 0.9501
- mechkeys_LFK78: 0.9359 -> 0.8477
- mechkeys_MF68+10: 1.0000 -> 0.9036
- memsarray_mems_array: 1.0000 -> 0.9184
- memsarray_mems_modules: 0.9000 -> 0.7000
- motor-3xdrv8833-hw_ver1: 1.0000 -> 0.9795
- motor-high-current-sensors_CurrentSensorPCB_line: 0.9936 -> 0.9746
- newer-motor-controllers_busparts: 1.0000 -> 0.9968
- newer-motor-controllers_si31-3: 1.0000 -> 0.9968
- poncho_fpga_fpga-dongle: 0.9225 -> 0.8789
- rvi_v2x_hardware_V2X: 0.9812 -> 0.9541
- tiny-8088_Computer: 1.0000 -> 0.8979
- wavegen_wavegen: 1.0000 -> 0.9929
- zx-sizif-512-ext_sizif512ext: 0.9116 -> 0.7992

## DRC

Zero added DRC errors in total - every one of the 92 boards judged with an empty added-error
set (KiCad 10.0.8, drc_judge, no refill), matching the baseline run's zero-added-errors
property on the same corpus.

## Top remaining excess (TraceMaker - human vias, full set)

| board | tier | TM | human | excess | baseline TM (excess) | completion |
|---|---|---|---|---|---|---|
| MonApollo_analog-board | D | 421 | 225 | +196 | 697 (+472) | 0.794 |
| DSP-ADAU1452_DSP-ADAU1452 | D | 218 | 55 | +163 | 220 (+165) | 1.000 |
| LeeChee_1800 | D | 254 | 94 | +160 | 673 (+579) | 0.886 |
| kitspace_d20_tri_r0.3 | C | 364 | 242 | +122 | 304 (+62) | 0.665 |
| m2-electronics_m2fc | D | 214 | 97 | +117 | 270 (+173) | 0.980 |
| draco_draco | C | 223 | 128 | +95 | 223 (+95) | 1.000 |
| rvi_v2x_hardware_V2X | C | 292 | 205 | +87 | 411 (+206) | 0.954 |
| poncho_fpga_fpga-dongle | B | 163 | 85 | +78 | 211 (+126) | 0.879 |
| front-end-modules_LimeSDR_Sony | D | 165 | 107 | +58 | 212 (+105) | 0.964 |
| memsarray_mems_array | D | 123 | 73 | +50 | 178 (+105) | 0.918 |

The baseline's top board (LeeChee_1800, +579) is now third at +160; MonApollo_analog-board
remains first (+472 -> +196). DSP-ADAU1452_DSP-ADAU1452 is fully routed in both runs and
essentially unchanged (220 -> 218 vias against a 55-via human routing) - the clearest
remaining specimen of the equal-completion problem.

## Corpus notes

- All 92 listed boards produced complete records; none is excluded silently. The two boards
  the gate3 runs never recorded (dorkyboard_keyboard, mini_mass_prog_bench_prog_rig) ran
  cleanly and are in the full-set numbers only.
- Seven boards have a 0-via human routing (same seven as the baseline); TraceMaker used
  vias on six: fifogfx_c64cart 7, royer_royer 4, perfplusplus_Ard-perf++ 4,
  KiCad-Like-a-Pro-Tutorial_rf24-breakout-v1 2, PCB_small_halogen_replacement 2,
  wordclock_ledboard2 1, Paperino_HW_paperino_breakout 0.
- No board hit the 3600 s wall (time_limited false throughout); the 60M work budget was the
  binding limit, as the seeded protocol intends.

## Reproducibility

Run outputs: ML350 ~/tm-gate/bench/results/gate-measure-tier{B,C,D}/ (boards.jsonl,
summary.json, per-board outputs and route.json), copied to ~/tm-gate-wt/bench/results/ on
zorinbox-1. Wall clock 2026-11-29 23:16:08Z -> 23:37:07Z for all three tiers (B 16.4 min,
D 19.8 min, C 21.0 min, concurrent, --jobs 5 each); total router CPU 15,466 s. Aggregation:
bench/via_baseline.py-compatible extraction plus the matched-set cuts in this record.

## Errata (2026-11-30, owner audit)

- The aggregate totals quoted in this record are sums over different board subsets: total_tm_vias = 7713 sums the 83 matched boards with ref_vias > 0 (all 90 matched boards sum to 7733), while baseline_total_tm_vias = 12070 sums all matched boards (the 83 ref_vias > 0 boards sum to 12045). Every median (1.310x / 1.667x; equal-completion 1.746x / 1.737x), the 1470 vs 1485 equal-completion totals, the 38 vs 64 fully-routed counts and the 0 added DRC verdict were independently recomputed from the JSON companion and are unaffected.
