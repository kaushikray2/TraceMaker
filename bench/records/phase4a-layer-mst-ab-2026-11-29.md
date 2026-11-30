# Phase 4A - layer-aware MST A/B (issue #67)

Slice: `--layer-aware-mst` (default off) adds a via-priced penalty to the Prim edge
weights in `Router::Impl::plan()` and in `redecompose()`: an edge whose endpoints'
copper layer sets are disjoint costs an extra `via_cost_mm * 1e6` nm (3 mm at the
default via price). An endpoint that is a contracted cluster (pads joined by existing
copper) carries the union of its member pads' copper masks, so a cluster already
spanning both sides is never charged for bridging; through-hole pads carry every
copper layer and are never disjoint. In `redecompose()` the penalty is added outside
`edge_weight`, so the history sample stays capped at 10% of the geometric base.
Commit c9ad9bae on tm-phase4-layer-mst (base 4b0db5d).

## Protocol

Seeded protocol, identical to the Phase 4 gate campaign except for the arm flag:
`bench/run.py --boards <the 10 boards below> --work 60000000 --threads 4 --jobs 5`,
route args `--seed 1 --variants 1 --no-gpu --cleanup-work 20000000`; the ON arm adds
`--layer-aware-mst`. `--judge-via-mm` was not passed anywhere (shipped default -1).
Host: zorinbox-1; binary built there from c9ad9bae (RelWithDebInfo); run.py and the
KiCad judging ran in the ai-router-backend:1.10.2 container (KiCad 10.0.8 - the same
judge version as the gate campaign's image). Run ids lamst-off / lamst-on.

The OFF arm reproduces the gate campaign (bench/records/phase4a-via-gate-2026-11-29.json)
exactly: routed/open identical on all 10 boards, and DSP-ADAU1452's 218 vias identical -
the option is inert when off and the measurement base is the gate's own.

## Results

| board | off routed/open | on routed/open | off vias | on vias | added DRC off/on |
|---|---|---|---|---|---|
| DSP-ADAU1452_DSP-ADAU1452 | 742/0 | 742/0 | 218 | 139 | 0/0 |
| kitspace_PSLab | 339/0 | 339/0 | 188 | 154 | 0/0 |
| MonApollo_analog-board | 1087/103 | 1095/95 | 421 | 381 | 0/0 |
| rvi_v2x_hardware_V2X | 457/22 | 450/29 | 292 | 231 | 0/0 |
| kitspace_d20_tri_r0.3 | 386/167 | 382/171 | 364 | 341 | 0/0 |
| jadonk_PocketBone | 201/1 | 201/1 | 98 | 94 | 0/0 |
| LeeChee_1800 | 1103/57 | 1103/57 | 254 | 254 | 0/0 |
| m2-electronics_m2fc | 714/10 | 714/10 | 214 | 214 | 0/0 |
| mechkeys_MF68+10 | 375/40 | 375/40 | 96 | 96 | 0/0 |
| tiny-8088_Computer | 255/29 | 255/29 | 81 | 81 | 0/0 |
| **total** | **5659 routed / 429 open** | **5656 routed / 432 open** | **2226** | **1985** | **0/0** |

Supplement (DSP-ADAU1452 with `--redecompose 1` in both arms, run ids lamst-off-rd /
lamst-on-rd): off 742/0 with 218 vias, on 742/0 with 139 vias - identical to the
non-redecompose pair; on this board the plan-side penalty accounts for the whole
effect and redecompose changed neither arm.

The harness does not expose the initial plan's pairing, so no cross-side plan-edge
counts are reported here; the pairing claim rests on the unit tests
(tests/test_layer_mst.cpp: on a synthetic alternating two-sided net the layer-blind
plan interleaves sides with 5 cross-side edges and 5 routed vias, the layer-aware
plan pairs same-side pads with exactly 1 cross-side edge and 1 via; a through-hole
net's pairing is unchanged; a pre-bridged cluster is not charged for bridging).
Full ctest at the slice tip: 589 tests, 100% passed (seed_determinism and
deterministic_mode included), plus a seeded two-run identity check with the option
on in the unit suite.

## Verdict (owner's guardrail, applied literally)

**The slice FAILS as designed.** The guardrail from slice 2 is that any completion
loss anywhere fails the slice, and there are two: kitspace_d20_tri_r0.3 routed
382 against 386 off (-4), and rvi_v2x_hardware_V2X routed 450 against 457 off (-7).
That verdict stands however the via numbers read - and they read well: -241 vias
in aggregate (-10.8%), with the wins concentrated exactly where the slice aimed,
the two-sided multi-pin boards (DSP-ADAU1452 -79 vias / -36% at full completion;
PSLab -34 / -18% at full completion; MonApollo -40 vias and +8 routed). Zero added
DRC errors on every board in both arms. The mechanism works; at this penalty
(via_cost_mm = one via) the re-paired trees leave a small number of connections
harder to close on two boards, and under the guardrail that is decisive.

No default-flip recommendation is made.
