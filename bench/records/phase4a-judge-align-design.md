# Phase 4A slice 3 design: align the clean-up judge with its search price (issue #67)

Owner ruling 2026-11-28: build the clean-up judge alignment slice, the next
lever named by slice 2. Slice 2 record: bench/records/phase4a-via-econ-ab-2026-11-28.md;
inventory: bench/records/phase4a-via-econ-inventory.md §5.

## The judge sites (all in src/route/router.cpp, Router::Impl)

Three cost lambdas carry the identical hardcoded expression
`len + 2e6 * vias` (total track length in nm + 2 mm per via):

1. tidy_sweep, cost_of (line 6247). Searches at the routing multiplier
   (via_cost_mult = opt.via_search_mult; 3.0 mm/via at defaults). Runs only
   when opt.tidy > 0 (default 0 = off), inside the negotiation loop.
2. optimize_vias, cost_of (line 6305). Searches at via_cost_mult = 10.0
   (set at line 6289), i.e. 30 mm/via at the default via_cost_mm 3.0.
   Runs up to 4 rounds at the end of a run (opt.optimize, default on).
3. lns_vias, conn_cost (line 6380). Searches at via_cost_mult = 10.0
   (line 6364), 30 mm/via at defaults. Runs once, lns_vias(400), after
   optimize_vias. The judge sums conn_cost over the lifted group
   (up to 8 connections).

The two passes the slice names (optimize_vias, lns_vias) judge identically;
tidy_sweep is a third site with the same expression and is wired to the
same option for coherence (its aligned price differs - see below).

## The acceptance rule (basis of the completion-safety claim)

All three passes share one transaction shape:

- The candidate is produced by search_and_commit on lifted connections
  (one connection in tidy_sweep / optimize_vias; a group in lns_vias).
  search_and_commit commits only a complete pad-to-pad path.
- Keep iff EVERY lifted connection was re-routed (ok) AND the judged cost
  strictly fell: cost(new) < cost(old) - 1e3 (nm).
- On any search failure or judge rejection, the exact saved copper is
  restored: the saved (kind, board index) items are re-added with
  obs->add_track / obs->add_via, so the board returns to the identical
  copper, not an approximation of it. In lns_vias a single failed member
  restores the whole group.

Consequence: these passes cannot change WHICH connections are routed,
only which copper routes them. Raising the judge price can accept longer
replacement copper, but a candidate that leaves any lifted connection
unrouted is rejected by the ok gate before the price is ever consulted
(new_cost is computed only when ok). Slice 3 test (c) proves this gate
with a starved-budget re-route at extreme judge prices.

## The option

RouterOptions::judge_via_mm (double, default 2.0), CLI --judge-via-mm
(hidden group, like --via-search-mult / --redecompose).

- Meaning: the via price, in mm of track per via, used by the three
  clean-up judge expressions above.
- Default 2.0 is exactly today's hardcoded 2e6 nm: at default every
  judge computation is numerically identical, so behaviour is
  byte-identical.
- Aligned setting: -1 = "the price the producing search paid", derived
  at runtime by an Impl helper judge_via_nm():
  opt.via_cost_mm * via_cost_mult (the Impl member in effect while the
  pass runs) * 1e6 nm. In optimize_vias / lns_vias via_cost_mult is
  10.0 for the duration of the pass, so the aligned judge price is
  3.0 * 10 = 30 mm at defaults; in tidy_sweep it is the routing price
  (3.0 * via_search_mult, 3 mm at defaults) - in each pass, exactly its
  own search's price.
- Why runtime derivation, not a hardcoded 30: both factors are already
  in scope at every judge site (opt.via_cost_mm; the pass's own
  via_cost_mult assignment), and a literal 30 would silently go stale
  if via_cost_mm or the clean-up multiplier is ever retuned - and
  would be wrong for tidy_sweep, whose search never pays 30.
- Implementation: the three lambdas become len + judge_via_nm() * vias.
  The 1e3 keep-epsilon and the clean-up SEARCH price (mult 10) are
  unchanged (the search price is out of scope for this slice).

## Tests (tests/test_judge_align.cpp, [route][judge_align])

(a) Inertness: breakout board, clean-up on; default vs explicit 2.0 ->
    identical routed / tracks / vias / expansions. Plus the field
    default is 2.0.
(b) Steering: the slice-2 wall chicane. Main routing dips (2 vias;
    detour +9 mm). Clean-up on: judge 2.0 refuses the -2-via / +9 mm
    trade (final vias >= 2); judge -1 (aligned, 30 mm) accepts it
    (final vias 0). Routed 1 and DRC-clean in both arms.
(c) Safety: a geometrically forced re-route failure cannot be built -
    the lifted state is strictly freer than the state the connection
    routed in, so its old path is always in the search space; failure
    is a search-budget phenomenon. So (i) the breakout board with the
    work budget starved to the routing consumption + 5k, at judge -1
    and at an extreme explicit 1000 mm: the clean-up keeps strictly
    fewer improvements than unstarved at the same price and its via
    gains vanish, while routed stays identical to the clean-up-off
    run and DRC errors stay 0 - failed or cut-off re-routes are
    rejected by the ok gate at any price, never reaching the price
    comparison. (ii) Breakout board at judge 1000 unstarved: routed
    identical to clean-up off / judge default, zero added DRC
    errors - completion is invariant under a price that would accept
    nearly anything. Plus thread invariance (1 vs 4 threads) at
    judge -1.

## Measurement

Slice 2's seeded protocol exactly (--seed 1 --variants 1 --threads 4
--no-gpu --work 60000000, fixtures ~/tm-gate3/fix), same 7 boards
(LeeChee_1800, MonApollo, tiny-8088, MF68+10, rvi_v2x, PSLab,
PocketBone). Arms: --judge-via-mm 2 (default) vs --judge-via-mm -1
(aligned, 30 mm). The clean-up is default-on in both arms; the judge
price is the only difference. Metrics per board: vias + ratio vs
style_ref, routed/open (ON >= OFF per board is the design claim),
clean, added DRC errors (bench/judge_outputs.py), total wirelength
(aggregate and worst per-board growth - the expected cost), wall.
