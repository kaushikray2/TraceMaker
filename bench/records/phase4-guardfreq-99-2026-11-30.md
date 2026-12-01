# Issue 99 step 1 - guard_walls stale-price frequency measurement (2026-11-30)

Question (issue 99, step 1): on the 92-board gate corpus, how often does the refill
divergence (route stage routed == connections, refill leaves unconnected_after_refill > 0)
coincide with a kept guard-priced finish rung - creating the unproven best_walled state -
and how many keep decisions then consume that unproven price?

## Method

- Binary: tm-phase4-cpu tip 74df0bf4 plus a measurement-only patch to
  src/app/route_job.cpp (+4 lines, never committed): two log lines gated on the
  TM_GUARD_COUNT environment variable. `guardcount: stale_state_created` fires in the
  else branch that sets best_walled_proved = false on a kept rung (line ~3108);
  `guardcount: stale_price_consumed` fires at the keep-rule evaluation (line ~3072)
  whenever it runs with best_walled_proved == false. With the variable unset the build
  is behaviour-identical; the counters change no state.
- Invocation per board: `tracemaker route <fixture> --finish --finish-guard-walls
  --seed 1 --threads 4 --work 60000000 --cleanup-work 20000000 --no-gpu`,
  fixtures = the 92-board PCBench gate corpus (tiers B/C/D), host zorinbox-1,
  4 boards in parallel. Raw logs: /tmp/guardfreq/logs/ on zorinbox-1;
  per-board tallies: /tmp/guardfreq-progress.log (copies in the zorinbox tm-relay).
- Coverage check: all 92 boards ran finish rungs; 90 of 92 boards exercised
  guard-priced rung evaluations (246 guard-priced rung log lines across the corpus).

## Result

- Boards completed: 92/92. Missing fixtures: 0.
- stale_state_created total: **0** (no board above 0).
- stale_price_consumed total: **0** (no board above 0).

The divergence never coincided with a kept guard-priced rung anywhere in the corpus
under this protocol, so the stale-price state was never created and no keep decision
consumed an unproven wall price. Reachability stands on the code trace in issue 99;
frequency on this corpus is zero. The fix proposed in issue 99 (proof whenever the
post-refill open count is > 0, plus defence in depth) is NOT built - it waits for the
owner's ruling on these numbers.
