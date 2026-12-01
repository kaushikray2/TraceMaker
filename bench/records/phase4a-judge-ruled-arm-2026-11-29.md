# Phase 4A - ruled-board arm for the --judge-via-mm default decision (issue #67, Trap B)

Question: does the aligned clean-up judge (--judge-via-mm -1, 30 mm/via in
 optimize_vias/lns_vias) break length/delay/skew-ruled nets? The via passes run
before tune_lengths/tune_skew/tune_delays, the tuners can only lengthen (never
shorten), and lns_vias prices a lifted group by its summed cost, so a via saving
on one net can be paid for with detour length on a ruled bystander net, past a
ceiling KiCad DRC cannot see unless a rule makes it visible. The unruled 7-board
A/B (bench/records/phase4a-cleanup-allowance-ab-2026-11-28.md) showed the
aligned judge winning 7/7 on vias at identical completion; this arm runs the
same protocol on boards that carry rules. Binary: tm-phase4-cpu at 7ab45e8,
canonical build (RelWithDebInfo verified in CMakeCache.txt). No default was
changed by this work.

## Protocol

Primary (identical to the #81 A/B, seeded; the only difference between arms is
--judge-via-mm: J2 = 2, ALN = -1):

  TM_BINARY=<build>/src/app/tracemaker bench/run.py --fixtures <ruled fixtures>
    --boards <board> --work 60000000 --time 3600 --threads 4 --jobs 2
    --route-args="--seed 1 --variants 1 --no-gpu --cleanup-work 20000000
                  --judge-via-mm <arm>"

Every route summary: deterministic true, time_limited false, kb_used false.

Supplement (labelled, not a replacement): the two demo-derived boards route
through zones, and the repo's own ruled-board record (bench/records/m21-b2)
routes them with --soft-zones. Without it RoyalBlue54L-Feather-delay routes
6/146 here (the search gives up boxed-in against hard zone copper, 0.67M
expansions of the 60M budget) and interf_u-delay 120/164, against 119/147 and
145/164 in the B2 record at 3M work with --soft-zones. A 3M-work spot check
confirmed the cause (99/147 with --soft-zones). So interf_u-delay and
RoyalBlue54L-Feather-delay were ALSO run with --soft-zones added to both arms
(route args otherwise identical), as runs phase4a-ruled-arm-sz-{j2,jaln}. The
primary-protocol rows for those two boards stand as measured; the supplement
is the only place their ruled pairs carry copper.

## Boards and rules

The PCBench corpus itself carries no rules the engine consumes: the fetched
sets (bench/data pcbench + freerouting fixtures) were scanned - no .kicad_dru
contains a length or skew constraint (exactly one .kicad_dru exists in the
sets and it holds no such rule), and no .kicad_pro carries a tuning profile
with constraints. The ruled boards therefore come from the repo's own fixture
tooling, identified by their .kicad_dru constraints and .kicad_pro tuning
profiles (the same data wants_tuning() reads):

| board | provenance | rules (from its .kicad_dru) | ruled nets |
|---|---|---|---|
| ddr8 | bench/make_delay_boards.py, this tree | BYTE0 class, DDR profile 5.9 ps/mm outer / 6.8 inner, via 7 ps/mm: length window 205-215 ps; skew <= 3 ps; DQS pair skew <= 0.5 ps within pair | /DQ0-7, /DM0, /DQS0_P/N (11) |
| interf_u-delay | KiCad demo interf_u (kicad 10.0 @ 7a7d0267, sparse clone) via bench/prepare_demos.py + bench/records/m21-b2/make_fixtures.py | MEMDATA class, BUS profile 6.0/6.4 ps/mm, via 7 ps/mm: length window 245-260 ps; skew <= 3 ps | /MD1-4 |
| RoyalBlue54L-Feather-delay | KiCad demo royalblue54L_feather (same pin) via the same two tools | USB_DIFF class, USB90 profile: skew <= 0.5 ps within diff pairs (no length window) | /Debugger/D+-, /USB/D+- |
| skewrule | bench/make_bus_boards.py, this tree | BUS class: skew <= 0.8 mm (no profile; skew in mm of length) | /DQ0-7 (8) |
| hbridge-in2 | PCBench kitspace_hbridge_driver unrouted board (freerouting set) + the .kicad_dru of tests/integration/length_tuning.py verbatim | net IN2: length 34-36 mm (opt 35) | IN2 |

Rule classes covered: delay window in ps (ddr8, interf_u), length window in mm
(hbridge-in2), class skew in ps and in mm (ddr8, interf_u, skewrule), pair skew
(ddr8 DQS, RoyalBlue USB_DIFF). Ruled-net membership: from the fixtures'
netclass assignments where they declare them (interf_u, RoyalBlue, hbridge);
for the two generated boards the assignments are pattern-based, so membership
is the probe-measured participant set (below), which matches the generators'
documented lane lists.

## Measurement

Compliance is measured on each arm's output board with the fixture's real
rules by two judges - the engine's own DRC (tracemaker drc) and KiCad 10.0.6
(scripts/kicad-cli, bench/drc_judge.py's JUDGE_FLAGS) - plus probe rules
derived from the real ones (condition kept, constraint replaced by a bound no
net can meet), which make the engine report every ruled net's actual
delay/length and every skew group's per-net skew. Tooling:
bench/ruled_arm_compliance.py (committed with this record). The two judges
agreed on every length/skew verdict - counts and actuals - on every board and
arm in both protocols. Headline routed/vias/length are bench/run.py's rows and
bench/quality.py length_mm, as in the #81 record.

Two judging caveats, both verified in the code and the data:
- run.py's added_errors (drc_judge) is not a compliance measure: it counts a
  rule violation only when the violation's items are routed copper (a skew
  reported on a via counts; a length violation itemised by its endpoint pads
  does not). Below, "added" is run.py's figure as recorded, and rule
  violations are always reported separately from the compliance pass.
- Soft-zone outputs judged without zone refill report hundreds of track-to-
  zone-fill "clearance" violations that are not copper clearances. The
  supplement's interf_u rows were therefore re-judged with --refill-zones
  (the B2 record's judging mode); both judgings are reported.

## Results - primary protocol

| board | J2 routed/open | J2 vias | J2 len mm | ALN routed/open | ALN vias | ALN len mm | d vias | d len | rule violations J2 | rule violations ALN | added (run.py) J2 / ALN | cleanup searches/commits J2 -> ALN | wall s J2/ALN |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| ddr8 | 17/0 | 17 | 529.3 | 17/0 | 15 | 545.7 | -2 | +16.4 | L1 S1 | none | {skew 1} / {} | 109/109 -> 105/105 | 26 / 20 |
| skewrule | 16/0 | 20 | 350.4 | 16/0 | 8 | 519.3 | -12 | +168.9 | S6 | S7 | {skew 6} / {skew 7} | 108/100 -> 34/34 | 42 / 15 |
| hbridge-in2 | 61/0 | 0 | 589.6 | 61/0 | 0 | 595.8 | 0 | +6.2 | none | none | {} / {} | 12/12 -> 2/2 | 2 / 2 |
| interf_u-delay | 120/44 | 6 | 2264.8 | 120/44 | 6 | 2264.8 | 0 | 0 | L1 | L1 | {} / {} | 442/230 -> 442/230 | 346 / 342 |
| RoyalBlue54L-Feather-delay | 6/140 | 0 | 6.5 | 6/140 | 0 | 6.5 | 0 | 0 | none | none | {} / {} | 0/0 -> 0/0 | 478 / 468 |

Completion is identical between arms on all five boards. No physical DRC
errors were added in either arm on any board (every added entry above is a
rule violation, not a copper error). interf_u-delay's and RoyalBlue's output
boards are byte-identical across arms (sha256-verified): on those two boards
the judge price changed no kept clean-up trade in the winning stages.

### Compliance detail (real rules; probe-measured values)

ddr8 (window 205-215 ps, skew <= 3 ps, pair <= 0.5 ps). J2 leaves /DQ3 at
167.83 ps - 37.17 ps below the window minimum - and its skew against the
group target (/DQ0, 213.60 ps) is -45.77 ps: 1 length + 1 skew violation.
ALN brings /DQ3 to 213.26 ps (skew -0.34 ps): zero violations. The only other
nets that move are the strobe pair (/DQS0_P 214.95 -> 213.21 ps, /DQS0_N
214.89 -> 213.27; pair skew 0.06 ps in both arms). No net exceeds the 215 ps
maximum in either arm (J2's highest is 214.95). All other BYTE0 nets are
identical to 0.01 ps.

skewrule (skew <= 0.8 mm). J2: the group sits at 28.12-28.95 mm; six nets are
over the limit by 0.0008-0.026 mm (worst /DQ3, -0.8262 mm against target
/DQ2 28.947 mm) - marginal. ALN: four ruled nets grow by double-digit mm -
/DQ6 +51.70 (28.12 -> 79.82 mm), /DQ1 +30.77, /DQ4 +30.37, /DQ0 +16.27 - and
the skew tuner, chasing the new longest net, lengthens three of them partway
but cannot close: seven violations, -20.91 to -51.68 mm, the worst excess
50.88 mm over the 0.8 mm limit (/DQ2). Board length +168.9 mm (+48%) bought
the -12 vias. Full per-net values in the findings table below.

hbridge-in2 (IN2 window 34-36 mm). IN2: J2 35.845 mm, ALN 35.609 mm - inside
the window in both arms, slightly shorter under ALN. No violations.

interf_u-delay (window 245-260 ps, skew <= 3 ps). Identical outputs: /MD1
260.26 ps in both arms, +0.26 ps over the maximum; /MD2-4 at 259.86-259.89;
skews -0.38/-0.40/-0.38 ps. The overshoot is arm-invariant (see findings).

RoyalBlue54L-Feather-delay: 6/146 routed, neither USB_DIFF pair carries
measurable copper; zero violations in both arms. Vacuous under this protocol;
the supplement below is this board's measurement.

## Results - soft-zones supplement (interf_u-delay, RoyalBlue54L-Feather-delay)

| board | J2 routed/open | J2 vias | J2 len mm | ALN routed/open | ALN vias | ALN len mm | rule violations J2 | rule violations ALN | added (run.py, unrefilled) J2 / ALN | cleanup searches/commits J2 -> ALN | wall s J2/ALN |
|---|---|---|---|---|---|---|---|---|---|---|---|
| interf_u-delay | 156/8 | 65 | 4028.5 | 159/5 | 76 | 4351.4 | none | none | {clearance 267} / {clearance 324, starved_thermal 1} | 172/142 -> 201/165 | 377 / 627 |
| RoyalBlue54L-Feather-delay | 127/20 | 92 | 811.1 | 127/20 | 92 | 811.1 | S1 | S1 | {skew 1} / {skew 1} | 1222/994 -> 1221/991 | 465 / 463 |

interf_u-delay: the ruled nets are untouched by the arm difference - /MD1-4
measure 254.10/255.19/254.82/254.84 ps at J2 and 254.10/255.19/254.81/254.84
at ALN (window 245-260), skews at most 1.10 ps against the 3 ps limit, zero
violations in both arms. The arms differ elsewhere: ALN routes 3 more
connections at +11 vias and +322.9 mm of (unruled) copper. The unrefilled
clearance counts are the zone-fill artefact described above: re-judged with
--refill-zones, added errors are {starved_thermal 1} at J2 and
{starved_thermal 3} at ALN - every clearance in both arms is gone, and the
residual arm difference is two more thermally starved zone pads under ALN.

RoyalBlue54L-Feather-delay: output boards are byte-identical across arms
again. The /Debugger pair is routed in both: D+ 71.02 ps, D- 68.57 ps, a
-2.45 ps pair skew against the 0.5 ps limit - one violation in both arms,
identical to 0.01 ps. The /USB pair is unrouted in both arms at this budget
(the B2 record notes the same at 3M work). run.py's error_gate is "unknown"
for this board in both arms (KiCad per-type DRC cap saturation, the same
masking the #81 record notes for LeeChee); the compliance pass reads the
violations directly and is not affected by the cap.

## Findings

1. **Trap B is real on the skew class (skewrule, primary protocol).** The
   only input difference between arms is the clean-up judge price. At 2 mm
   the clean-up refuses the trades that would unbalance the BUS group and
   the group lands at 28.12-28.95 mm with six marginal skew violations
   (worst excess 0.026 mm over the 0.8 mm limit). At 30 mm the same passes
   keep trades that dump length onto ruled nets - per-net growth J2 -> ALN:

   | net | J2 mm | ALN mm | growth |
   |---|---|---|---|
   | /DQ6 | 28.12 | 79.82 | +51.70 |
   | /DQ1 | 28.14 | 58.92 | +30.77 |
   | /DQ4 | 28.14 | 58.51 | +30.37 |
   | /DQ0 | 28.15 | 44.41 | +16.27 |
   | /DQ3 | 28.12 | 28.18 | +0.05 |
   | /DQ5 | 28.14 | 28.17 | +0.03 |
   | /DQ7 | 28.17 | 28.17 | 0.00 |
   | /DQ2 | 28.95 | 28.14 | -0.80 |

   The skew tuner runs after the clean-up and can only lengthen: it chases
   /DQ6 partway (the +16 to +31 mm on /DQ0/1/4 is consistent with tuner
   lengthening toward the new target) and still leaves seven violations of
   -20.91 to -51.68 mm. Nothing in KiCad's ordinary DRC flags the cause -
   the +168.9 mm is legal copper; only the skew rule makes the damage
   visible, and the tuner cannot undo it because it cannot shorten /DQ6.
2. **No Trap B event on any length/delay window measured.** hbridge-in2's
   IN2 stays in its mm window in both arms (and shortens slightly under
   ALN); ddr8's eleven window nets never exceed the 215 ps maximum in
   either arm; interf_u's /MD nets are arm-identical (primary) or differ by
   at most 0.01 ps (supplement). A net pushed above a window maximum by
   the clean-up - the tuner could not have shortened it back - did not
   occur on these boards.
3. **ddr8 goes the other way: ALN is strictly better.** Violations 2 -> 0
   and vias 17 -> 15, because the aligned clean-up's different kept set
   leaves /DQ3 in a state the length tuner can fix (167.83 -> 213.26 ps).
   The aligned price is not uniformly worse for ruled nets; on this board
   the 2 mm judge's refusals were what stranded the net.
4. **Three of the seven board/protocol runs are judge-invariant**: the
   outputs are byte-identical across arms (interf_u primary, RoyalBlue
   primary and supplement). On those boards the flip changes nothing at
   all, in either direction. RoyalBlue's one supplement violation
   (/Debugger pair skew -2.45 ps) and interf_u primary's /MD1 overshoot
   (+0.26 ps over its 260 ps maximum) exist identically under both judges
   - they are tuner/budget artefacts, not clean-up effects, and no judge
   choice fixes or causes them.
5. **Supplement interf_u: ALN's differences are all off the ruled nets** -
   +3 routed connections, +11 vias, +322.9 mm, +2 starved-thermal pads
   after refill judging; the ruled /MD nets move by at most 0.01 ps. The
   unrefilled clearance delta (267 -> 324) does not survive refill judging
   and is not a copper regression.
6. **Judge independence**: the engine DRC and KiCad 10.0.6 agreed on every
   length/skew verdict (counts and actual values) on every board and arm
   measured, extending the m21-b2 parity result to these runs.

## What this measurement cannot show

- Whether a lengths_no_worse-style guard inside optimize_vias/lns_vias
  (the #75 guard covers --optimize-copper only) would keep skewrule's via
  win (-12) without its skew damage. The guard does not exist; nothing
  here measures it.
- The mm-window class is represented by a single net (IN2) with no group
  interactions; group behaviour under an mm ceiling is inferred from the
  ps-window boards, not measured.
- RoyalBlue's /USB pair routed in no arm, so pair-skew evidence rests on
  the /Debugger pair (arm-identical) and ddr8's DQS pair (0.06 ps, both
  arms).
- skewrule's and ddr8's J2 baselines are not compliant boards (six
  marginal skew violations; one stranded net). The ALN deltas are measured
  against those baselines. No ruled board in the obtainable set starts
  fully compliant at J2 except hbridge-in2 and the supplement boards.
- One seed (1) and one work budget (60M) per protocol, as in the #81 A/B:
  seeded runs are deterministic, so the arm differences are exact at this
  protocol point, but other seeds and budgets were not sampled.

## Bottom line (data only - the default flip is the owner's decision)

- On the unruled set (#81) the aligned judge won 7/7 boards on vias at
  identical completion. On ruled boards the outcome splits by rule class:
  delay/length windows - no harm observed on four boards, one board
  (ddr8) strictly better; skew groups - the one board whose group the
  clean-up could move (skewrule) went from marginal to gross violation
  (worst ruled-net growth +51.70 mm; worst skew excess 0.026 mm -> 50.88 mm
  over the limit), bought with the largest via win of the arm (-12).
- Completion never differed between arms except in the supplement, where
  ALN routed more (interf_u 159 vs 156). Physical DRC errors added: zero
  in both arms under the primary protocol; under the supplement, zero
  after refill judging except starved-thermal pads (1 at J2, 3 at ALN).
- If a default flip ships without a guard, the exposed class on this
  evidence is skew-ruled groups; the window classes show no measured
  harm. This record makes no recommendation.

## Errata (2026-11-30)

- The sentence attributing skewrule's growth on /DQ0, /DQ1, /DQ4 to the skew tuner is mechanistically wrong: no tuner runs on skewrule's rule class (tune_delays needs time-domain rules, tune_skew is diff-pair-only, tune_bus_skew needs --buses; skewrule ran without --buses). All growth came from clean-up trades in optimize_vias / lns_vias under the unguarded aligned judge (~14.1 mm per via saved on average). The data and the Trap B conclusion stand; the corrected mechanism strengthens them. (First posted on #67, 2026-11-29.)
