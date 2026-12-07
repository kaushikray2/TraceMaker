# T2 item 1 - untruncated DRC judge (2026-12-02)

Branch `tm-t2-drc-judge`; judge code version `instance-v5-pad-refined`.
Judge runs: bench/run.py + bench/drc_judge.py in the ML350 judge container
(ai-router-backend:1.12.5-p3, KiCad 10.0.8), over the release A/B board
pairs (bench/results/cmp-p4rel-tier{B,C,D} against the PCBench fixtures) -
the same 92-board gate corpus as bench/records/phase3-vs-phase4-release-ab-2026-12-01.md.

## The problem

KiCad 10.0.x caps each DRC type's report (199, or 499 for clearance and
unconnected_items; DRC_ENGINE's ERROR_LIMIT / EXTENDED_ERROR_LIMIT) and
keeps the survivors in a bounded heap, so a capped type's listed instances
are an arbitrary subset and differencing them is unsound. The old judge
therefore reported the gate as "unknown" whenever a capped type could
gate. On the release A/B boards that was 15 of 92 boards for the routing
gate (tier B 2, C 6, D 7) and 6 of those for the placement gate.

Routes eliminated by measurement before building this (ML350 probes,
2026-12-02): no kicad-cli flag raises the limits; splitting the run by
severity or by report format keeps the same caps (the cap is in the
engine, not the writer); kicad-cli pcb drc does not read the .kicad_pro
for a bare board path at all (project rule severities and DRC exclusions
are unreachable through the stock CLI - four probes, including a
byte-preserving severity flip and a garbage .kicad_pro, all produced
byte-identical reports).

## What the judge does now (bench/drc_judge.py, bench/run.py)

1. A capped type that a refinement has already counted exactly is no
   longer treated as truncated in added_errors; it differences normally
   (per side - if only one side is refined, the other side's cap still
   forces "unknown"). invalid_outline never forces "unknown": its
   provider only names Edge.Cuts graphic items, which routing never
   creates, moves or deletes.
2. Item covering splits: DRC runs over board copies that keep only some
   groups of the splittable items (footprints, tracks, vias, zones),
   groups dealt balanced by weight (pad count for footprints) so the two
   heaviest groups cannot cluster the capped mass into one run. Ladder
   (4,2) ... (24,2); a type is harvested from the first rung whose every
   run reports it below its cap, and instances merge across runs by
   maximum multiplicity per judge signature - sound for the pairwise and
   single-item checks that can gate, because such an instance is reported
   by every run containing its items, always with its true multiplicity.
3. Pad-level covering splits (fallback when item splits cannot uncap a
   type): every footprint stays on the board carrying only some
   subgroups of its pads, the routed items split by group as before, and
   the two group sets form one covering design, so every pad pair,
   pad-item pair and item pair is still judged together somewhere.
   Ladder (8,4), (12,6), (16,8). This is what uncaps boards whose capped
   mass lives inside one dense footprint.
4. Solder-mask bridges difference by aperture-pair presence when a
   refinement supplied either side. KiCad unions neighbouring mask
   apertures before checking the web, so one pair's violation count
   depends on which other apertures a split run included - measured on
   PCIE-to-MXM-Adapter: merged counts 110 / 98 / 71 for the same board
   side under three coverings, while the bridge-pair sets are identical
   (33 pairs under all three, both sides, differences 0). Multiplicity
   for this type is segmentation noise; presence is the stable physical
   quantity. Unrefined comparisons keep the historical multiplicity
   semantics.
5. run.py drc() refines transparently and caches the refined report
   under the board's existing cache key (JUDGE_CODE_VERSION bumped to
   instance-v5-pad-refined). A refinement that cannot uncap a type
   returns None and drc() returns None: a loud judge failure, never a
   score computed on truncated data. Connectivity (unconnected_items)
   is global, not pairwise, and is never refined; it stays under its own
   connectivity_capped disclosure (19 boards).

## Results on the gate corpus

Before (old judge, release campaign data): routing gate unknown 15 of 92
(B 2, C 6, D 7); placement gate unknown on 6 of those boards.

After (this judge, full re-judgement of all 92 pairs):

- 91 of 92 boards judged exactly. Routing-gate unknown 15 -> 0;
  placement-gate unknown -> 0. Every judged board: both gates pass,
  added DRC errors 0. The Phase 4 "zero added DRC" verdict, previously
  computed on truncated data for the capped types, now rests on exact
  counts for every board that can be judged.
- 14 boards needed refinement (all on both sides): solder_mask_bridge
  on poncho_fpga_fpga-dongle, kitspace_test-jig, Microdox-PCB_Microdox,
  Microdox-PCB_Microdox-topMCU, ErgodoneWithHole_ErgoDone, LeeChee_1800,
  badge2016_Badge_init, mini_mass_prog_bench_prog_rig (item splits);
  annular_width on Hardware_Playground_sd_wav_pcm5100,
  wordclock_ledboard2, Hardware_Playground_heater_actuator_node (the
  last also pth_inside_courtyard); drill_out_of_range on
  mechkeys_LFK78; solder_mask_bridge by pad splits on
  PCIE-to-MXM-Adapter_PCIEx1toMXM3.0 and front-end-modules_LimeSDR_Sony
  (exact bridge instances 117 -> 115 raw, presence difference 0;
  LimeSDR 265 before and 265 after).
- Consistency: on LimeSDR both sides, three independent pad coverings
  (the default ladder, (12,6) only, (16,8) only) produce identical
  instance multisets (265). On PCIE both sides the coverings agree on
  the bridge-pair presence sets (33) and on a zero difference, while
  their raw multiplicities differ - the measurement behind rule 4.

## The one board the judge cannot judge: perfplusplus_Ard-perf++ (tier D)

Its four capped types (clearance 499, hole_clearance, shorting_items,
solder_mask_bridge) are dominated by instances pairing a PTH pad with a
no-net graphic segment inside the SAME jumper footprint - every listed
instance on every probe is such a pair (457 footprints of this kind).
The mass scales linearly with the number of pads present (a 17-module
split still reports 199 bridges), because each pad brings its own
graphic partners; no item covering split and no pad covering split can
push a run below the cap, and both ladders return None, so drc() fails
loudly on this board. These instances are a fixed property of the
placed library footprints - routing cannot add or remove them - but the
judge cannot prove a zero difference for the unlisted tail with this
KiCad version, so it does not score the board. Closing this board needs
a different harvest (per-footprint isolated judging) or an owner ruling
accepting the exception; neither is in this item's scope.

## Verification

- bench/test_drc_judge.py: 33 tests, all pass on the host - the 21
  pre-existing gate tests plus split-refinement tests (partition,
  covering merge, escalation, loud failure, refined differencing), pad
  tests (partition, balance, shell preservation, giant-footprint pair
  recovery against a cap-emulating fake), and the mask-bridge presence
  tests (drift is not an addition; a new pair is; unrefined comparisons
  keep multiplicity).
- Container (ubuntu:26.04, the CI image recipe): full ctest 590 tests,
  100% passed, 0 failed - thread_determinism, seed_determinism and
  deterministic_mode all Passed; benchmark_drc_judge Passed. tm_tests
  438 cases, 423 passed / 15 skipped, 2,496,114 assertions.
  docs_check.py on the host for this tree: 45 pages, 0 errors (the
  in-container docs step fails on git access to the bind-mounted
  worktree, as in earlier lanes; the host run is the authority).
- The bench files verified on the ML350 are byte-identical to this
  branch's (sha256 drc_judge.py 40d08674..., run.py 7b20c738...).

## Cost note

Refinement is paid once per board side and cached; boards that climb
the ladders take minutes to tens of minutes of kicad-cli runs on first
judgement (the pad-refined and (24,2)-deep boards are the expensive
ones). Campaigns that re-judge the corpus inherit the cache.

## Hold round (2026-12-07): allowlist, stable signatures, control, re-judgement

The owner held this PR for two changes and ruled on the exception.

**Refinable-types allowlist.** Refinement is now restricted to an explicit
allowlist of single-item or pairwise geometric checks: clearance,
hole_clearance, hole_to_hole, shorting_items, solder_mask_bridge,
copper_edge_clearance, courtyards_overlap, pth_inside_courtyard,
npth_inside_courtyard, annular_width (one pad or via ring),
drill_out_of_range (one hole against the allowed drill range),
malformed_courtyard (one footprint courtyard polygon) and tracks_crossing
(a pair of tracks). Context-dependent and net-level types are never
refined; when a capped gate-evaluated type falls outside the allowlist,
refinement refuses and drc() returns None, a loud judge failure rather
than a silent exclusion. A scan of every cached corpus report found no
capped, gate-evaluated, non-allowlisted type anywhere in the 92-board
corpus, so the rule changes no corpus judgement by itself. The refined
types of the 14 refined boards, read back from the judgement cache for
both sides of every board (identical on both sides), are all allowlisted,
so no board needed re-judging for the allowlist: solder_mask_bridge on
kitspace_test-jig, poncho_fpga_fpga-dongle, Microdox-PCB_Microdox,
Microdox-PCB_Microdox-topMCU, ErgodoneWithHole_ErgoDone, LeeChee_1800,
badge2016_Badge_init and mini_mass_prog_bench_prog_rig (item splits) and
on PCIE-to-MXM-Adapter_PCIEx1toMXM3.0 and front-end-modules_LimeSDR_Sony
(pad splits); annular_width on Hardware_Playground_sd_wav_pcm5100 and
wordclock_ledboard2; annular_width and pth_inside_courtyard on
Hardware_Playground_heater_actuator_node; drill_out_of_range on
mechkeys_LFK78.

**Stable-party signatures.** The ground-truth control (below) first ran
8 of 10 and exposed a KiCad behaviour that matters beyond refinement:
on boards whose file stores no UUIDs - the whole PCBench corpus is
KiCad 5 module format - KiCad regenerates item UUIDs at every load, and
some violations name an attributed party that is not a stable identity.
An annular_width violation names its pad plus one footprint chosen per
load from a bank of identical footprints (the full board attributed all
76 pads of Hardware_Playground_serial_gw_ATMEGA328P to one footprint,
a split run to another); the same instability names the courtyard party
of pth_inside_courtyard and courtyards_overlap instances where identical
courtyards overlap the same pads. Under the old signature the merged
refinement of serial_gw reported 172 annular instances against the full
board's 76, and ordinary before/after differencing is exposed to the
same pick (one phantom addition plus one phantom removal). A corpus-wide
scan of cached reports confirmed the marker: the attributed footprint
party carries the nil UUID (15,893 annular_width items), while stable
parties carry a real UUID, including KiCad's synthesised mask polygons
(5,520 items, all real). The signature now drops nil-UUID items, keeping
the stable parties; one signature function serves the refinement merge
and ordinary differencing. A unit test guards against over-merging: two
violations that differ in a stable party and share only the dropped item
stay two, and differencing reports the change. Refined
courtyards_overlap instances are differenced by pair presence, like
solder_mask_bridge, because KiCad's own count for overlaps among
identical courtyards is not subset-stable (13 full-board vs 12 merged on
serial_gw); the class is placement-only, so the routing gate is
unaffected. JUDGE_CODE_VERSION is now instance-v7-stable-signatures.

**Ground-truth control.** Ten gate boards with no capped type were
force-refined and the merged instance set compared with the full-board
set, plus two more boards from the same sweep (all twelve are legacy
module-format boards, as is the whole corpus). Pass criterion: exact
multisets for every type, presence equality for solder_mask_bridge and
courtyards_overlap. Result: 12 of 12 pass, and every non-forced type
also matched on every board. Per board (tier; forced types, full =
merged counts; presence types give pair counts): TPS63001-Breakout (B;
copper_edge_clearance 1; courtyards_overlap 10 pairs; solder_mask_bridge
10 pairs). APM-RPi-Shield (B; copper_edge_clearance 8; courtyards_overlap
9 pairs). Hardware_Playground_serial_gw_ATMEGA328P (B; annular_width 76;
pth_inside_courtyard 5; courtyards_overlap 12 pairs; solder_mask_bridge
140 pairs). MicroMaple (B; annular_width 2; courtyards_overlap 4 pairs;
solder_mask_bridge 47 pairs). Hardware_Playground_multisensor_cr2032
(C; annular_width 105; clearance 20; copper_edge_clearance 6;
pth_inside_courtyard 87; courtyards_overlap 3 pairs; solder_mask_bridge
95 pairs). DronPi (C; clearance 4; courtyards_overlap 5 pairs;
solder_mask_bridge 150 pairs). jadonk_PocketBone (C;
copper_edge_clearance 2; courtyards_overlap 1 pair).
EUC-VESC_electronics_sept (D; clearance 3; pth_inside_courtyard 170;
courtyards_overlap 2 pairs). memsarray_mems_array (D;
malformed_courtyard 4; solder_mask_bridge 103 pairs).
Hardware_Playground_E3_Pcb_rev0.3 (B; shorting_items 1;
solder_mask_bridge 1 pair). EtherCAT_shield_v1 (B; clearance 4;
courtyards_overlap 1 pair; solder_mask_bridge 151 pairs).
WemosLoraTracker (B; annular_width 1; copper_edge_clearance 4;
courtyards_overlap 2 pairs; solder_mask_bridge 23 pairs). One such board
is also a unit test in bench/test_drc_judge.py. Control log:
~/tm-gate/logs/control2.log on the ML350 bench.

**Re-judgement of the release A/B pairs.** All 92 phase-3-end vs
phase-4-end pairs were re-judged under the v7 signature and compared
with the v5 judgement above: 91 boards judged, every one pass on both
gates with zero added DRC errors, and zero boards changed added count
or gate verdict. perfplusplus_Ard-perf++ is the one unjudged board
(below). All 92 corpus boards are legacy module-format boards. Log:
~/tm-gate/logs/rejudge2.log on the ML350 bench.

**perfplusplus_Ard-perf++: ruling (a), implemented.** The owner accepted
the board as the named exception: campaigns report it as unjudged, never
as a pass; it is excluded from the DRC totals with a disclosure line and
kept in the completion metrics; the item is revisited if a newer KiCad
lifts the report cap; no per-footprint harvest. bench/run.py now does
exactly this: when a side cannot be un-truncated, the row records judge
and error_gate as unjudged with the raw unconnected counts and the
completion, the summary lists the board under unjudged_boards with
judge_failures unaffected, and report.md carries the disclosure line.
Exercised end to end in a one-board campaign with the phase-4-end
release binary (bench/results/unjudged-perf on the ML350 bench): the
board routed 886 of 886 connections (unconnected 499 capped before, 0
after), its row reads judge unjudged with completion 1.0, the summary
shows boards 0, judge_failures 0, unjudged_boards naming the board and
completion 1.0, and report.md prints: Unjudged boards (capped DRC types
this KiCad cannot un-truncate; excluded from the DRC totals, kept in
completion): perfplusplus_Ard-perf++.

**Verification of the hold round.** bench/test_drc_judge.py: 42 tests,
all pass (33 at the PR's first push, plus the allowlist, control,
signature-normalisation, over-merging-guard and courtyard-presence
tests). Container verification of the branch tree: full ctest 590
tests, 100% passed, including thread_determinism, seed_determinism and
deterministic_mode; tm_tests 438 cases, 423 passed and 15 skipped,
2,496,114 assertions; host docs_check 45 pages, 0 errors. The bench
files exercised on the ML350 are byte-identical to the branch's.
