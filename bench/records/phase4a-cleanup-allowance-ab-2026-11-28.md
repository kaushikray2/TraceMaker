# Phase 4A - Trap A clean-up allowance + judge A/B re-run (issue #81)

Implementation: commit 8d3678c3 on tm-phase4-cleanup-allowance.
RouterOptions::cleanup_work / --cleanup-work (hidden group): the via
clean-up (optimize_vias rounds + lns_vias) gets a work allowance of its
own past the search budget, on the recouple pattern (D175):
budget_scale is raised via allowance_scale() while the passes run and
restored after. Default 0 = no allowance - the passes run only on
budget left over, exactly as before. Judged rows:
phase4a-cleanup-allowance-ab-judged-{j2,jaln}.json
(bench/judge_outputs.py output). Predecessor A/B (no allowance):
bench/records/phase4a-judge-align-ab-2026-11-28.md.

## Allowance value: 20,000,000 work units per route() run

The recouple precedent (2,000,000) prices re-coupling a handful of
split pairs; a via clean-up re-routes every via-carrying connection
for up to four rounds plus the LNS pass - a far larger job. The only
measured full via clean-up in the programme is PSLab's ~15.2M
expansions in the slice-3 A/B, where it ran on leftover budget.
20M is ~1.3x that - at least a PSLab-scale clean-up for every run of
every board - and one third of the 60M routing budget, so the
allowance stays a minority of any run's total work. The allowance is
per route() run: a route job chains several runs (plain, rescue
rounds, ramp stages), each with its own allowance, so job-level
clean-up totals exceed 20M (see the counters note under Findings).

## Protocol (seeded; identical to slice 3 plus the allowance)

  tracemaker route <fixture>/unrouted.kicad_pcb --seed 1 --variants 1
    --threads 4 --no-gpu --work 60000000 --time 3600 (safety net only)
    --cleanup-work 20000000 --judge-via-mm <arm>

fixtures ~/tm-gate3/fix, binary at 8d3678c3 (this branch). The only
difference between arms is --judge-via-mm: J2 = 2 (today's default
judge price), ALN = -1 (each pass judges at its own search's price -
30 mm/via in optimize_vias/lns_vias). The clean-up is default-on in
both arms. Every route summary: deterministic true, time_limited
false, kb_used false. DRC judged with bench/judge_outputs.py
(kicad-cli 10.0.6 through scripts/, drc_judge added_errors against
each fixture's own input). Wirelength is bench/quality.py length_mm.
Clean-up activity is the job-level work.cleanup counters
(summary key work_all_variants - see Findings, note 2).

## Results

| board | ref vias | J2 routed/open | J2 vias (ratio) | J2 len mm | ALN routed/open | ALN vias (ratio) | ALN len mm | d vias | d len | cleanup srch/com J2 -> ALN (job) | added err | clean | wall s J2/ALN |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| LeeChee_1800 (D) | 94 | 1103/57 | 266 (2.83) | 13443.1 | 1103/57 | 254 (2.70) | 13535.0 | -12 | +91.9 | 485/397 -> 397/321 | 0 / 0 * | F / F | 403 / 399 |
| MonApollo_analog-board (D) | 225 | 1088/102 | 431 (1.92) | 8477.8 | 1088/102 | 423 (1.88) | 8535.6 | -8 | +57.8 | 443/407 -> 352/329 | 0 / 0 | F / F | 331 / 331 |
| tiny-8088_Computer (C) | 47 | 255/29 | 85 (1.81) | 4767.8 | 255/29 | 81 (1.72) | 4785.7 | -4 | +17.9 | 78/6 -> 78/6 | 0 / 0 | F / F | 352 / 361 |
| mechkeys_MF68+10 (C) | 97 | 375/40 | 108 (1.11) | 8388.9 | 375/40 | 97 (1.00) | 8485.0 | -11 | +96.1 | 96/71 -> 62/47 | 0 / 0 | F / F | 270 / 259 |
| rvi_v2x_hardware_V2X (C) | 205 | 457/22 | 302 (1.47) | 3357.4 | 457/22 | 294 (1.43) | 3404.9 | -8 | +47.5 | 336/292 -> 316/274 | 0 / 0 | F / F | 251 / 267 |
| kitspace_PSLab (C, control) | 174 | 339/0 | 201 (1.16) | 2601.1 | 339/0 | 188 (1.08) | 2699.4 | -13 | +98.3 | 176/172 -> 192/188 | 0 / 0 | T / T | 61 / 63 |
| jadonk_PocketBone (C, control) | 78 | 201/1 | 100 (1.28) | 1359.2 | 201/1 | 98 (1.26) | 1365.2 | -2 | +6.0 | 265/250 -> 310/295 | 0 / 0 | F / F | 293 / 318 |
| **total / median** | 920 | 3818/251 | **1493 (median 1.47)** | 42395.3 | 3818/251 | **1435 (median 1.43)** | 42810.8 | **-58 (-3.9%)** | **+415.5 (+0.98%)** | | **0 / 0** | | 1961 / 1998 |

*LeeChee error_gate is "unknown" in BOTH arms (KiCad per-type DRC cap
saturation, the same masking as slices 1-3); added_errors counts 0
and is identical across arms.

## Findings

1. **Trap A is closed: the clean-up now runs on every board.** Job
   clean-up searches per board: 62-397 in the ALN arm, 78-485 in the
   J2 arm - against the slice-3 A/B, where the winning stage's
   clean-up recorded 0 searches on 6 of 7 boards and both arms'
   outputs were byte-identical there. Nothing in this A/B is inert:
   the arms differ on all seven boards.
2. **Counter scope note (read the table's clean-up column as job
   totals).** The route summary's "work" key is the WINNING stage's
   profile only (winner-scoped, cf. issue #74); the table uses
   work_all_variants, the whole job's counters. On MonApollo,
   MF68+10 and rvi_v2x the winning stage is a ramp stage whose own
   clean-up ran no searches - the job's clean-up ran in the earlier
   stages (MonApollo stage 1: 959 connections improved at J2, 964 at
   ALN). The slice-3 record's "0 searches" boards were read off the
   winner profile; their stage-1 clean-ups were budget-starved in
   fact (byte-identical outputs), but the winner profile alone would
   not have proved it.
3. **The question this re-run answers: with the clean-up actually
   running, the aligned judge beats the 2 mm judge on vias at
   identical completion on 7 of 7 boards.** Routed/open is identical
   between arms on every board (3818/251 in total, also identical to
   slice 3). Vias fall on every board: -2 to -13 per board, -58 in
   total (-3.9%); the median ratio improves 1.47 -> 1.43. Zero added
   DRC errors in both arms on all seven boards. Against slice 3's
   no-allowance ALN arm, the allowance improves every board further
   (e.g. MF68+10 108 -> 97 vias, MonApollo 431 -> 423, PSLab
   192 -> 188).
4. **The length price is +415.5 mm (+0.98% of the set), ~7.2 mm of
   track per via saved** - inside the 30 mm/via the aligned judge is
   allowed to spend, and larger in absolute terms than slice 3's
   PSLab-only +85.5 mm because the trade now happens on all seven
   boards. Per board the worst is PSLab +98.3 mm (+3.78%) and
   MF68+10 +96.1 mm (+1.15%).
5. **At the 2 mm judge the allowance alone changes almost nothing:**
   the J2 arm reproduces slice 3's no-allowance DEF arm's via counts
   on 6 of 7 boards (PocketBone 101 -> 100 the exception; PSLab
   length 2602.7 -> 2601.1 at the same 201 vias, from a longer
   clean-up: 176 searches against 161). The 2 mm judge refuses most
   of what the extra searches find, as slice 3's design predicted -
   the allowance's value is that it makes the judge question
   measurable, and (at ALN) payable, on the hard boards.
6. **tiny-8088 accounting quirk (observed, not caused by this
   change):** its winning stage's profile shows the SAME 30 searches
   / 45,360,021 expansions under both negotiation and cleanup, in
   both arms - a ramp-stage work-accounting duplication. Its job
   clean-up committed only 6 of 78 searches in either arm: most
   clean-up re-routes on this board fail outright at the dear search
   price, and its -4 vias arrive through the stage chain (stage-1
   clean-up and the tidy sweep), not the winning stage.
7. **Trap B is still untested.** None of the seven fixtures carries
   length/delay rules (slice 3, finding 3), so this A/B still says
   nothing about the aligned judge on ruled nets. That gap is
   unchanged by the allowance and remains part of the evidence a
   default-flip decision has to weigh.

## Verdict (data only - the default flip is the owner's decision)

- On the slice-3 gate terms the aligned judge now passes SET-WIDE,
  not just on the one control board: equal completion on all seven
  boards, fewer vias on all seven, zero added DRC errors in both
  arms.
- The cost side, stated plainly: +0.98% total wirelength (~7.2 mm
  per via saved), clean-up wall time roughly +0-8% per board, and
  the Trap B ruled-net case (finding 7) still uncovered.
- No default was changed by this work: --judge-via-mm still defaults
  to 2 and --cleanup-work to 0.
