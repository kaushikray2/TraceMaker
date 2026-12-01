# Issue #96 - the #94 strict-rules mirror held more than the live copper set (2026-11-30)

Owner audit of tm-phase4-cpu @ 74df0bf4 (the #94 merge), from a code read: the strict-rules
legality mirror built for the clean-up passes in relaxed (clearance-ramp) rounds does not hold
the live copper set. Phase 4 was held (no merge to development/main, no phase-4-end tag, no
Handoff Note) until this was measured, fixed if real, and re-run. This record is the outcome.

## The claim, verified in code

- `strict_begin` (src/route/router.cpp) builds the mirror as `Obstacles(b, *opt.strict_rules)`.
  The Obstacles constructor loads `drc::build_copper(b)`, which walks ALL of b.pads, b.tracks
  and b.vias as fixed copper (owner -1). The board arrays are append-only, so that base holds
  every live routed item PLUS every ripped item the searches ever appended - the mirror's
  construction has no access to the live model's removed flags.
- On top of that base, strict_begin ADDED a second copy of every live routed item
  (add_track/add_via), and `strict_mirror_remove` removes only the added copy. A lifted
  connection's old copper therefore stayed in the mirror for the rest of the pass, and every
  accepted trade left its old copper behind as phantom fixed copper.

## Measurement (instrumented build, TM_STRICT_COUNT at strict_begin, gate protocol)

Protocol: seed 1, variants 1, threads 4, work 60000000, --cleanup-work 20000000, ML350/zorinbox-1
host builds of 74df0bf4. surplus = mirror items - live items = duplication (live routed items
held twice) + dead (ripped items still in b).

| board | mirror | live | live routed | surplus | duplicated | dead |
|---|---|---|---|---|---|---|
| Hardware_Playground_E3_Pcb_rev0.3 | 2875 | 1442 | 1433 | 1433 | 1433 | 0 |
| MonApollo_analog-board (1) | 8104 | 4052 | 4052 | 4052 | 4052 | 0 |
| MonApollo_analog-board (2) | 9815 | 3509 | 3509 | 6306 | 3509 | 2797 |
| MonApollo_analog-board (3) | 10600 | 3589 | 3589 | 7011 | 3589 | 3422 |
| m2-electronics_m2fc (1) | 9399 | 3152 | 3152 | 6247 | 3152 | 3095 |
| m2-electronics_m2fc (2) | 4880 | 2440 | 2440 | 2440 | 2440 | 0 |
| m2-electronics_m2fc (3) | 6363 | 2146 | 2146 | 4217 | 2146 | 2071 |
| kitspace_d20_tri_r0.3 | 4167 | 2085 | 2082 | 2082 | 2082 | 0 |

CONFIRMED: the mirror holds 2.0x-3.0x the live set. Two refinements to the audit's framing:
the duplicated copies alone are verdict-neutral (same geometry; for via probes the owner -1
base copy charges exactly the via_fixed_clearance_extra the state recheck itself charges
routed copper). The harm channels are the stale ones: a lifted connection's base copy
survives its lift, and accepted trades accumulate phantom copper through the pass, so later
trades - lns_vias groups most - are judged against copper that is not on the board. The dead
term is 0 at a run's first strict_begin and grows to thousands of items later in the run.

## The fix (tm-phase4-96-mirror @ d338f20c, on 74df0bf4)

strict_begin now CLAIMS the base copy of each live routed item as its mirrored copy (no second
copy is added), removes every base track/via no live item references (the ripped copper), and
strict_mirror_add adds fresh copies as fixed (owner -1, the recheck's own treatment). The
mirror holds fixed board copper plus the live set only, one copy of each item, so a lift
removes the item outright. One file: src/route/router.cpp (+53/-5).

## Verification

- Surplus after the fix: 0 at every strict_begin - the 4 measurement boards (8 samples), and a
  full-corpus classification sweep under the same protocol: 58 of 92 boards build a mirror at
  least once; every one reads surplus 0. The 34 remaining boards never build a mirror.
- Byte-identity where the mirror never builds: outputs of the fixed build are byte-identical
  to the 74df0bf4 build on jadonk_PocketBone (sha256 3274afc3727571f2...) and kitspace_PSLab
  (aee17d335339a48b...). The counting instrumentation is env-gated and proven inert: fixed
  builds with and without it produce byte-identical outputs on E3 (561ba18907877e83...) and
  MonApollo (3f1fcab860b120c7...).
- Tests: host tm_tests 420 passed / 16 skipped, 2,496,079 assertions; container verification
  (ubuntu:26.04, GCC 15) all exits 0, tm_tests 420/16 with the same assertion count; container
  FULL ctest 588 tests, 0 failed, with thread_determinism (23.75 s), seed_determinism
  (538.35 s) and deterministic_mode (532.53 s) all Passed. No new unit test: the ramp +
  clean-up combination is not constructible through the public fixtures (same limitation as
  recorded for issue #77); the corpus measurement above is the discriminating evidence.

## The identical comparison re-run (ML350, same protocol, corpus and judge as the #94 re-run)

Fixed2 binary: container build of d338f20c, sha256 a581188a01fde664f617b4786a53bfa9c7c295e5b6514c0582b2011e5a8fbbb6.
Results: ~/tm-gate/bench/results/cmp-p4fix2-tier{B,C,D} (aggregator cmp_aggregate_fix2.py;
ramp split from the classification sweep, ~/tm-gate/ramp-boards.txt).

| arm | fully routed | total routed | added DRC |
|---|---|---|---|
| phase-3-end eb77606 | 38 | 30,468 | 0 |
| phase-4 6f3764b | 38 | 30,463 | 0 |
| phase-4 #94 fix (buggy mirror) | 38 | 30,468 | 0 |
| phase-4 #96 fix (this record) | 38 | 30,468 | 0 |

- Pass bar (zero completion loss on every board vs phase-3-end): MET - completion is
  board-for-board identical (no board routes more or fewer connections; the fully-routed
  sets are the same 38 boards).
- Vias on the 38 boards fully routed in both arms: phase-3-end 1,699 vs #96 fix 1,591
  (-108, -6.4%) - identical to the buggy-mirror #94 build. The T1.3 criterion (>=20%)
  stays NOT MET, as ruled.
- Ramp/non-ramp split of that via figure: RAMP 6 boards - 524 vs 524 (0.0%) in BOTH mirror
  versions; NON-RAMP 32 boards - 1,175 vs 1,067 (-9.2%), also identical in both. The whole
  -6.4% comes from non-ramp boards (the #94 allowance scope and the aligned judge); among
  fully routed boards the mirror's trades move no via counts either way.
- Boards whose result changed vs the buggy-mirror #94 build: 0 of 92 (routed, vias, DRC).

## Verdict

The defect was real and is fixed: the mirror provably holds the live set only (surplus 0 on
all 58 ramp boards). Under the gate protocol it was outcome-inert - every trade the phantom
copper rejected was also rejected on cost grounds or recovered by a later pass on every one
of the 92 boards - so the audit's "understated via savings" did not materialise at this
protocol, and the phase-4-end numbers the owner confirmed (38/38, 30,468, 0 added DRC;
1,591 vs 1,699, -6.4%, criterion NOT MET) are unchanged by the fix. Landing d338f20c into
tm-phase4-cpu is recommended: it removes a live defect from the pin at zero measured cost.
Merge to development/main, the phase-4-end tag and the Handoff Note remain held for the
owner's post-#96 confirmation.
