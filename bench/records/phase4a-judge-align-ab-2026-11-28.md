# Phase 4A slice 3 A/B - --judge-via-mm -1 (clean-up judge alignment) (issue #67)

Design: bench/records/phase4a-judge-align-design.md. Inventory:
bench/records/phase4a-via-econ-inventory.md. Judged rows:
phase4a-judge-align-ab-judged-{def,aln}.json (bench/judge_outputs.py output).

## Slice verification (binary 9123516c)

Full ctest: 550/550 passed, 0 failed. Determinism gates: seed_determinism
PASSED (561.3 s) and deterministic_mode PASSED (510.9 s) at default (in
ctest), and both PASSED with --judge-via-mm -1 (script-copy variants with
the flag added to their MIX / route helper, exit 0). [judge_align] unit
tests: 5 cases / 32 assertions pass (inertness at default, chicane
steering, budget-phenomenon safety at -1 and at 1000, extreme-price
completion invariance, thread invariance at aligned).

## Protocol (seeded; same stated deviation as slice 2)

  tracemaker route <fixture>/unrouted.kicad_pcb --seed 1 --variants 1
    --threads 4 --no-gpu --work 60000000 --time 3600 (safety net only)

fixtures ~/tm-gate3/fix, binary at 9123516c (this branch). The only
difference between arms is --judge-via-mm: DEF = 2 (today's hardcoded
judge price), ALN = -1 (each pass judges at its own search's price -
30 mm/via in optimize_vias/lns_vias). The clean-up is default-on in both
arms. Every route summary: deterministic true, time_limited false,
kb_used false. DRC judged with bench/judge_outputs.py (kicad-cli 10.0.6
through scripts/, drc_judge added_errors against each fixture's own
input). Wirelength is bench/quality.py length_mm (the house style
counter), cross-checked by an independent per-net parse of the output
boards - totals agree to 0.1 mm on every board. Clean-up activity is
each summary's work.cleanup counters (searches/commits/expansions);
res.optimized is not emitted in the summary JSON, and searches = 0 is
unambiguous: no clean-up re-route search ran.

## Results

| board | ref vias | DEF routed/open | DEF vias (ratio) | DEF len mm | ALN routed/open | ALN vias (ratio) | ALN len mm | d vias | d len | cleanup srch/com DEF->ALN | added err | clean | wall s DEF/ALN |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| LeeChee_1800 (D) | 94 | 1103/57 | 266 (2.83) | 13443.1 | 1103/57 | 266 (2.83) | 13443.1 | 0 | 0 | 0/0 -> 0/0 | 0 / 0 * | F / F | 246 / 249 |
| MonApollo_analog-board (D) | 225 | 1088/102 | 431 (1.92) | 8477.8 | 1088/102 | 431 (1.92) | 8477.8 | 0 | 0 | 0/0 -> 0/0 | 0 / 0 | F / F | 254 / 254 |
| tiny-8088_Computer (C) | 47 | 255/29 | 85 (1.81) | 4767.8 | 255/29 | 85 (1.81) | 4767.8 | 0 | 0 | 0/0 -> 0/0 | 0 / 0 | F / F | 213 / 215 |
| mechkeys_MF68+10 (C) | 97 | 375/40 | 108 (1.11) | 8388.9 | 375/40 | 108 (1.11) | 8388.9 | 0 | 0 | 0/0 -> 0/0 | 0 / 0 | F / F | 199 / 199 |
| rvi_v2x_hardware_V2X (C) | 205 | 457/22 | 302 (1.47) | 3357.4 | 457/22 | 302 (1.47) | 3357.4 | 0 | 0 | 0/0 -> 0/0 | 0 / 0 | F / F | 191 / 192 |
| kitspace_PSLab (C, control) | 174 | 339/0 | 201 (1.16) | 2602.7 | 339/0 | 192 (1.10) | 2688.2 | -9 (-4.5%) | +85.5 (+3.28%) | 161/158 -> 150/147 | 0 / 0 | T / T | 62 / 61 |
| jadonk_PocketBone (C, control) | 78 | 201/1 | 101 (1.29) | 1360.5 | 201/1 | 101 (1.29) | 1360.5 | 0 | 0 | 0/0 -> 0/0 | 0 / 0 | F / F | 197 / 200 |
| **total / median** | 920 | 3818/251 | **1494 (median 1.47)** | 42398.2 | 3818/251 | **1485 (median 1.47)** | 42483.7 | **-9 (-0.6%)** | **+85.5 (+0.20%)** | | **0 / 0** | | 1362 / 1370 |

*LeeChee error_gate is "unknown" in BOTH arms (KiCad per-type DRC cap
saturation, the same masking as slices 1-2); added_errors counts 0 and
is identical across arms.

The DEF arm reproduces slice 2's OFF arm exactly on all seven boards
(routed and vias identical per board) - the default judge price is
inert end-to-end, as designed. The six boards whose clean-up never ran
are BYTE-IDENTICAL between arms (md5-verified).

## Findings

1. **Trap A dominates the set: on 6 of 7 boards the via clean-up never
   ran, in either arm.** work.cleanup is 0 searches / 0 commits /
   0 expansions on LeeChee, MonApollo, tiny-8088, MF68+10, rvi_v2x and
   PocketBone in both arms. The Cleanup phase gates the optimize_vias
   rounds and lns_vias on !out_of_budget() (router.cpp, WorkPhase::
   Cleanup); under this fixed-work protocol every unfinished board
   enters Cleanup out of budget, so there was nothing for the judge -
   at either price - to judge. The pair recouple in the same phase has
   its own budget allowance for exactly this reason (D175,
   --recouple-work); the via passes have none. On those six boards this
   A/B measures NOTHING about judge alignment, and the identical arms
   must not be read as "alignment has no effect" - the effect was
   never given the chance to exist.
2. **Where the clean-up runs, alignment works exactly as designed.**
   PSLab is the only board that finishes inside the budget (339/339,
   budget to spare), and the only one whose clean-up is active
   (161 searches DEF, 150 ALN). Aligned judge: vias 201 -> 192
   (-9, -4.5%; ratio 1.16 -> 1.10) at IDENTICAL completion (339/339),
   clean in both arms, zero added DRC errors. The length price is
   +85.5 mm (+3.28% of the board, +0.20% of the set) - about 9.5 mm of
   track per via saved, well inside the 30 mm the judge is allowed to
   spend. The clean-up itself is not cheap: ~15.2M expansions on
   PSLab, ~27% of that run's total work.
3. **Trap B - open design question (recorded, not fixed).** lns_vias
   judges groups of nets by summed len + J x vias; at J = 30 a 2-via
   group save can justify ~+59 mm of detour across the group, and
   tune_lengths() can only ADD length - it can never pull a net back
   under a max_length/delay rule. Measured shape on PSLab: 9 of 114
   nets grew, worst Net-(C16-Pad1) +27.3 mm (30.9 -> 58.2), then SCL
   +17.2 mm. None of the seven fixtures carries length/delay rules
   (no delay or max_length markers in any fixture file), so the
   ruled-net case is UNTESTED by this A/B: had the +27.3 mm landed on
   a ruled net past its limit, nothing in the tuning phase could have
   undone it. A judge guard for ruled nets - or at minimum a
   ruled-board arm (the corpus delay board) - is required before a
   default flip can be considered safe for ruled boards.

## Verdict

- On the only measurable board, the slice PASSES the gate terms:
  equal completion, lower via ratio, zero added DRC errors, with the
  length price stated above (+3.28% on that board).
- Set-wide the A/B is NOT EVALUABLE: 6 of 7 boards were inert in both
  arms (Trap A). The set totals (-9 vias) are one control board's
  result and are reported as such, not as a set effect.
- **Default flip: NOT recommended on this evidence.** (a) Coverage is
  one early-finishing control board - the opposite population from
  the via-heavy boards the phase exists for, which never ran the
  clean-up at all. (b) Trap B is untested on ruled nets. Path to a
  flip decision: (1) give the via clean-up a budget allowance of its
  own (the recouple D175 pattern) so the hard boards can be measured;
  (2) re-run this A/B - the judge should become measurable on the
  five worst boards; (3) cover the ruled-net case (guard or ruled
  arm). Until then --judge-via-mm -1 stays an opt-in that pays on
  boards which finish within budget.
