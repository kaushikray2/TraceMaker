# Phase 3 vs Phase 4 - release A/B under the identical seeded protocol (2026-12-01)

Owner-directed re-run of the phase-3-end vs phase-4-end comparison, this time with the
Phase 4 arm running the tagged phase-4-end RELEASE binary (the 2026-11-30 runs used lane
builds of the same code). The release binary reproduces the 2026-11-30 FIXED2 run
number-for-number.

## Arms

- phase-3-end: tag phase-3-end (eb77606), ML350 build-bin/tracemaker-p3end,
  sha256 9667efde05cca1b365ebdb699e12dff0339f8f8ee7836c245445774e711a68f4
- phase-4-end: tag phase-4-end (a013f36), release binary build-bin/tracemaker-p4rel,
  sha256 17bd40107b51d084dd4aa338d05133ff3097d77d5a3c9bba22d5b6e3214974b2

## Protocol (identical both arms; the saved gate A/B test criteria - docs/programme-plan.md, T2 item 2)

- Host: ML350 (192.168.1.192), bench/run.py inside the judge container ai-router-backend:1.12.5-p3
- Corpus: the 92-board PCBench gate corpus (~/tm-gate/lists/: tierB 40, tierC 30, tierD 22)
- Budgets: --work 60000000 --threads 4 --jobs 5
- Route args: --seed 1 --variants 1 --no-gpu (both arms); the phase-4-end arm adds
  --cleanup-work 20000000, part of its shipped configuration (the flag does not exist at phase-3-end)
- Judge: untruncated KiCad DRC via run.py added_errors
- Campaign: started 2026-12-01T05:08:10Z, all six tier runs exit 0.
  Script ~/tm-gate/cmp_rel_campaign.sh, aggregator ~/tm-gate/cmp_aggregate_rel.py,
  results ~/tm-gate/bench/results/cmp-p3r-tier{B,C,D} and cmp-p4rel-tier{B,C,D} on the ML350.

## Results

| | phase-3-end | phase-4-end |
|---|---|---|
| boards | 92 | 92 |
| fully routed | 38 | 38 (identical set) |
| total routed | 30,468 / 32,248 | 30,468 / 32,248 |
| total added DRC errors | 0 | 0 |

- Per board: routed count identical on all 92 boards - no board routes fewer, none more;
  no board adds more DRC than the other arm.
- Vias on the 38 boards fully routed in BOTH arms: 1,699 -> 1,591 (-108, -6.4%).
- Vias on all 92 boards: 8,688 -> 8,579 (-109). 30 boards change via count: 27 fewer under
  phase-4-end, 3 more (avr_ledprojector_avr_ledprojection-0402 +8, kitspace_USBI2C01 +2,
  retroreflectors_SALSAFLOCK +2); 62 unchanged. The full per-board list is in the
  aggregator output of the campaign run on the ML350.

## Verdict against the saved criteria

PASS on every criterion: identical fully-routed set, zero per-board completion loss,
zero added DRC, via headline -6.4% at equal completion.
