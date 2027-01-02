---
status: current
code: []
---

# TraceMaker (fork) — Pivot Plan: the engine for the KiCad AI Router

**Drafted:** 2026-11-29. **Pivot base:** `tm-phase4-cpu` @ `4b0db5d`. `main` is at `cbd07bb` (= phase-3-end + close-out + a README commit).
**Supersedes:** the master-plan Phases 4–8 sequence (Docmost). Phases 1–3 stay as recorded history.
**Role:** TraceMaker is the routing and placement **engine** that the KiCad AI Router pins and drives. Its roadmap is set by what the AI Router needs (see `ai-router-pivot-plan.md`), not by an independent product goal. Work the AI Router does not consume is parked.

## Rules
1. **The customer is the AI Router.** Every item names the AI Router phase that consumes it. No consumer means parked.
2. **Measure the premise first.** A cause tally, an oracle or a baseline on the gate corpus comes before any build.
3. **One deterministic gate protocol for both gates and A/Bs:** seeded, 8 variants, a work budget calibrated so the median wall is about 120 s on the gate box, judged by the untruncated KiCad DRC judge.
4. **Contract stability.** The CLI/JSON surface the AI Router uses is versioned. A breaking change needs a version bump and an AI Router PR in the same release window.
5. **Unchanged:** byte-identity and determinism gates; GPU/CUDA/Metal abandoned (2026-11-26); ML parked.

---

## T0 — Pivot freeze & preservation (1 day)

### T0.1 Push local-only work first (owner, from zorinbox-1)
These lanes are implemented but unpushed:
- `tm-phase4-26-reporting` @ `4a5770e4` — #26 reporting half: `vias_by_layer_pair`, `length_by_layer`, per-variant rows. Lane-verified; boards byte-identical.
- `tm-phase4-layer-mst` @ `c9ad9bae` — `--layer-aware-mst`, A/B still running.

```
git push origin tm-phase4-26-reporting tm-phase4-layer-mst
```
Also copy `~/workspace/tracemaker-programme-notes.md` into `bench/records/notes/` (or an archive). It is cited as the source of most measured values.

Status (2026-11-29): DONE - both branches pushed and ls-remote verified (tm-phase4-26-reporting @ 4a5770e4; tm-phase4-layer-mst @ aff9067e, the implementation commit c9ad9bae plus its A/B record commit); the notes are archived in bench/records/notes/ via PR #92.

### T0.2 Tags (annotated, pushed)
```
git tag -a pivot-2026-11-29        4b0db5d -m "TraceMaker pivot: tm-phase4-cpu before the engine-service plan"
git tag -a phase-1-end             91fd302 -m "Phase 1 tip (tm-phase1; upstream PR DingoOz/TraceMaker#96)"
git tag -a archive/tm-phase4-26-reporting 4a5770e4 -m "#26 reporting half, unmerged at pivot"
git tag -a archive/tm-phase4-layer-mst    c9ad9bae -m "--layer-aware-mst slice, A/B running at pivot"
git push origin --tags
```

Status (2026-11-29): DONE - 24 annotated tags pushed and ls-remote verified (pivot-2026-11-29, phase-1-end, 22 archive/*).

### T0.3 Branch cleanup (after tags)
Verified at pivot: every `tm-phase4*` sub-branch, `tm-phase2-cpu`, `tm-phase3-cpu`, `tm-fix-*` and `tm-copyright-headers` has 0 commits not in `tm-phase4-cpu`. They can be deleted once their tips are tagged:
```
for b in tm-phase4-84-85 tm-phase4-86-guard tm-phase4-audit2-fixes tm-phase4-batch-options \
         tm-phase4-cleanup-allowance tm-phase4-flip-87-91 tm-phase4-gate-measure tm-phase4-ruled-arm \
         tm-phase4-viewer-identity tm-phase4a-fixes tm-phase4a-judge-align tm-phase4a-optimize \
         tm-phase4a-via-econ tm-phase4b-fixes tm-phase4b-topology tm-phase4c-fixes tm-phase4c-si \
         tm-fix-cli-reference tm-fix-gcc15-optional tm-copyright-headers; do
  git tag -a "archive/$b" "origin/$b" -m "merged into tm-phase4-cpu; archived at pivot"; done
git push origin --tags   # then delete the branches on GitHub
```
- Keep `tm-phase1` until PR #96 resolves; it is tagged `phase-1-end`.
- `tm-phase2-cpu` and `tm-phase3-cpu` are covered by `phase-2-end` / `phase-3-end`.

Status (2026-11-29): DONE - containment verified for all 20 listed branches (0 commits not in tm-phase4-cpu) and every archive tag pushed; the branch deletions themselves await the owner's explicit "yes".

### T0.4 Backup
`git bundle create tracemaker-pivot-2026-11-29.bundle --all`. Store it off-host and record the sha here.

Recorded: sha256 d63e58652c36650f8a259a7d1e399a42514d857ff13b3c1e6a9f746bebe21c29 (69.6 MB; `git bundle verify`: complete history), stored at ~/Documents/workspace/agent-runs/tm-relay/tracemaker-pivot-2026-11-29.bundle on the zorinbox.

Status (2026-11-29): DONE.

### T0.5 Feature preservation inventory (`docs/pivot-inventory.md`)

| Feature (implemented) | Branch / tag | Disposition |
|---|---|---|
| Phase 1–2: paged/tiled NodeStore, radix heap, flat maps, determinism contract (`--deterministic`), `--route-open-only`, bystander-safe `--reroute-window/-net`, exit codes + `exit_reason`, heartbeat, `route-batch` | main / phase-2-end | **Kept, core contract** |
| Phase 3: escape proofs + `--finish-rip-walls` v2, `--escape-plan` / `--escape-release-open` / `--escape-stubs` (opt-in), chains clique, per-layer widths (#37), `--pair-negotiate` (#38), versioned work accounting | main / phase-3-end | **Kept**; completion value measured in T2 |
| 4A: `--optimize-copper`, `--via-search-mult`, `--judge-via-mm` (default −1), `--cleanup-work`, rules-aware keep guard (#86) | tm-phase4-cpu | **Kept** (merged at T1); no further via-polish slices |
| 4B: `--redecompose` | tm-phase4-cpu | **Kept, opt-in**; no further slices unless T2's tally shows topology opens |
| 4C: `--stitch-pair-transitions` | tm-phase4-cpu | **Kept**; consumed by AI Router Phase 5 |
| #26 reporting half | tm-phase4-26-reporting | **Merge in T1** |
| `--layer-aware-mst` | tm-phase4-layer-mst | **Finish its A/B in T1**; merge only if it meets its own guardrail |
| Placer (`tracemaker-place`: full / routable / refine / eco / closure, `--scratch`, `--flip`, decap ties) | main | **Kept; consumed by AI Router Phase 3** via the adapter |
| Session server / daemon (doc 19) | main | **Kept; hardened in T3** for the AI Router finisher |
| Audits (`return-paths`, `pairs`, `buses`, `escape`, `walled`, `causes`, `chains`, `footprint-check`, `fit-rules`, `cuts`) | main | **Kept; consumed by AI Router Phases 2/4/6** |
| crules (193 rules, impedance), generated pours, grid/return stitching, `--widen-power/-net` | main | **Kept; consumed by AI Router Phases 2/5** |
| GPU / CUDA / Metal code | in tree, dormant | **Abandoned**; leave dormant, no work |

Status (2026-11-29): DONE - inventory written to docs/pivot-inventory.md (paths and proving tests verified against the tree at 4b0db5d); landed via PR #92, merged into tm-phase4-cpu at bbc96e0.

---

## T1 — Close Phase 4 & cut a release the AI Router can pin (1 week)

1. Merge `main`'s README commit (`cbd07bb`) and `tm-phase4-26-reporting` into `tm-phase4-cpu`.
   Status (2026-11-29): DONE - merged at 694eb17 (PR #92 at bbc96e0, main at 64ed9c9, #26 reporting at 694eb17) and pushed, ls-remote verified. Container verification fully green: build + cli.md check exit 0; tm_tests 420 passed / 16 skipped, 2,496,074 assertions; full ctest 588 tests, 0 failed (560 passed, 28 standing tool/fixture skips); thread_determinism, seed_determinism and deterministic_mode all Passed. Byte-identity: routed boards from 694eb17 vs 4b0db5d are identical on the #26 proof boards (kitspace_PSLab sha256 aee17d33..., jadonk_PocketBone sha256 136ae8ec...) under the seeded protocol - the #26 reporting merge does not change routing.
2. Finish the `--layer-aware-mst` A/B (seeded; guardrail is zero completion loss). Merge only if it passes; otherwise keep the archive tag.
   Status (2026-11-29): KILLED (guardrail failed, not merged; preserved by archive/tm-phase4-layer-mst) - A/B on 10 boards under the seeded protocol (seed 1, variants 1, threads 4, work 60000000, cleanup-work 20000000; OFF arm reproduces the Phase 4 gate campaign exactly): completion 5659 routed / 429 open -> 5656 / 432 (losses kitspace_d20_tri_r0.3 -4 routed and rvi_v2x -7; MonApollo +8); vias 2226 -> 1985 (-241, -10.8%); 0 added DRC in both arms on all 10 boards. Record: bench/records/phase4a-layer-mst-ab-2026-11-29.md on tm-phase4-layer-mst @ aff9067e.
3. **Re-scope the Phase 4 gate** (owner ruling). Proposal:
   Status (2026-11-30): DONE - owner ruling 2026-11-30: adopt the re-scoped gate wording and close Phase 4 on the honest record (the >=20% criterion is NOT met on the fully-routed-in-both set: -1.0% vias, totals 1470 vs 1485; 0 added DRC on all 92 boards; median headline 1.310x). Protocol note (2026-12-01): the -1.0% compares the Phase 4 gate campaign (seeded protocol) with the Phase 4 baseline campaign (gate3 protocol) on the 32 boards fully routed in both campaigns; the result of record for the Phase 4 via change is -6.4% (1,591 vs 1,699) on the 38 boards fully routed by both phase-3-end and phase-4-end under the identical seeded protocol (bench/records/phase4-completion-comparison-2026-11-30.md; confirmed on the release binary, bench/records/phase3-vs-phase4-release-ab-2026-12-01.md). The --layer-aware-mst record (-10.8% vias, 0 added DRC) is cited as the measured path toward the criterion, not counted as achieved; its portfolio-variant re-measurement is T2 item 5.
   - ≥ 20% via reduction at equal completion vs the phase-3-end baseline on the fully-routed-in-both set, with 0 added DRC;
   - the crosstalk criterion deferred until a report-only crosstalk audit exists.
   - Record the measured state (median 1.31× headline, flat 1.746× at equal completion) as the honest close.
4. Merge `tm-phase4-cpu` → `development` → `main`. Tag `phase-4-end`.
   Status (2026-11-30): DONE - the identical-protocol completion comparison (bench/records/phase4-completion-comparison-2026-11-30.md) showed phase-4-end (6f3764b) losing completion on 12 boards vs phase-3-end (fully routed 38 vs 38, different boards; routed connections 30,463 vs 30,468; 0 added DRC). Owner ruling 2026-11-30 (option 2): Phase 4 REOPENED for one fix (issue #94); the fix landed as fd0ca2f7 on tm-phase4-cleanup-restore (the --cleanup-work allowance is spent only on a completely routed board, and a trade kept in a relaxed round must be legal under the board rules) and the identical re-run PASSES the bar: completion board-for-board identical to phase-3-end on all 92 boards (38 fully routed, the same set; 30,468 routed both; 0 added DRC), vias on the 38 fully-routed-in-both boards 1,591 vs 1,699 (-6.4%; the T1.3 >=20% criterion stays NOT MET, as ruled). Record: bench/records/phase4-cleanup-restore-fix-2026-11-30.md. Merge, tag and Handoff Note now await the owner confirmation the ruling requires. The owner audit of 2026-11-30 (issue #96) then held that confirmation: the #94 strict-rules mirror held 2.0x-3.0x the live copper set (measured at strict_begin). The mirror fix is on tm-phase4-96-mirror @ d338f20c (the mirror claims the base copy of each live item and drops ripped copper, so it holds the live set only - surplus 0 on all 58 ramp boards under the protocol) and is verified outcome-identical to the #94 build on all 92 boards: 0 boards changed, the pass bar vs phase-3-end still met, vias still 1,591 vs 1,699 (-6.4%; ramp 6 boards 524 vs 524, non-ramp 32 boards 1,175 vs 1,067). Record: bench/records/phase4-strict-mirror-96-2026-11-30.md. Owner confirmation 2026-11-30: LANDED. PR #100 merged tm-phase4-96-mirror into tm-phase4-cpu (f181577f) after both CI checks went green; tm-phase4-cpu merged into development (1cfc4f8) and development into main (a013f36; trees identical); annotated tag phase-4-end on a013f36, ls-remote verified. Container verification at the main tip fully green: full ctest 588 tests, 0 failed; thread_determinism, seed_determinism and deterministic_mode all Passed; tm_tests 420 passed / 16 skipped, 2,496,079 assertions. Release binary sha256 17bd40107b51d084dd4aa338d05133ff3097d77d5a3c9bba22d5b6e3214974b2. The landing also carried the self-calibrating rewrite of the time-stopped clean-up allowance test (ccaf25c5, refs #94: the fixed 1 s construction was machine-speed dependent and failed on CI; the case now measures the untimed completion time t on the machine and stops at t/10 - t = 10.19 s on zorinbox-1, ~3.0 s derived on CI) and the Docs-check fixes (YAML headers 6bd92f74; not_in_nav bdcff28e), which return the Docs workflow to green for the first time since 06fed43. Phase 4 status: CLOSED (gate NOT MET, as ruled).
5. **AI Router handoff note:** flags added since phase-2-end, defaults changed (`--judge-via-mm -1`), work accounting v2, new JSON fields.
   Status (2026-11-30): DONE - docs/handoff/phase-4-end.md, written on main after the phase-4-end tag: pinned sha + binary sha256; the flags added since phase-2-end (documented and hidden, verbatim, with ranges, defaults and route-batch keys); the changed defaults (--judge-via-mm -1; --cleanup-work spent only on complete boards, with the Trap A interaction); work accounting v2 with the recalibration hint; the issue 26 JSON fields; exit codes; the issue 70 caveat; the completion comparison and the NOT MET gate verdict. Filing it in the AI Router repo (its Phase 1 item 3) is the owner relay step.

**Exit:** `phase-4-end` tagged with full ctest and both determinism gates green; the handoff note is filed in the AI Router repo (its Phase 1, item 3).

**Phase 4 close-out (owner, 2026-12-01): CLOSED.** Verdict: the re-scoped gate is NOT MET - vias on the fully-routed-in-both boards 1,591 vs 1,699 (-6.4%) against the >=20% target, at equal completion (38/38 fully routed, the same set; 30,468 routed connections; 0 added DRC). Gate record: bench/records/phase4a-via-gate-2026-11-29.md; completion records: bench/records/phase4-completion-comparison-2026-11-30.md and bench/records/phase4-cleanup-restore-fix-2026-11-30.md. Issues #67, #68 and #69 are closed as not planned with Phase 4; #94, #96 and #97 are closed as fixed; #98 is closed as a duplicate of #99.

- **4A (issue #67) - via economics.** Landed: --optimize-copper, --via-search-mult, the clean-up judge alignment (--judge-via-mm, default flipped to -1), --cleanup-work, the rules-aware clean-up guard, and the issue #94 complete-board scope with the strict legality mirror. Not delivered: the >=20% via reduction (closed at -6.4%); layer-aware MST killed as a default (item 5 of T2 re-measures it as a portfolio variant).
- **4B (issue #68) - topology.** Landed: --redecompose (history-priced re-decomposition of still-open multi-pin nets). Not delivered: pin/gate swapping - the free-assignment oracle moved opens only 982 -> 978 across 20 failing boards, so it was closed by evidence; carried into T2 as a named line.
- **4C (issue #69) - signal integrity.** Landed: --stitch-pair-transitions and --pair-negotiate. Not delivered: the online crosstalk budget (no crosstalk model exists in the engine; the crules catalogue's spacings have no consumer) and corridor meanders; both carried into T2 as named lines.

**Open-issue map (2026-12-01).** #99 (the guard-only check) is next in the queue, then the co_closed unit test, then T2. #93 (the two issue #26 reporting edge cases) homes in T2/T3. #70 (stitch vias counted in the summary but not written to the output board on a nothing-to-route board) homes in T2. #26 (the reporting half is done; the search-heuristic half is not) homes in T2.

---

**Issue 99 step 1 — guard_walls stale-price frequency (measured 2026-11-30):** 0 occurrences on the 92-board corpus under finish + guard-walls (0 stale states created, 0 keep decisions consuming an unproven price; guard pricing exercised on 90 of 92 boards, 246 priced rungs). Record: bench/records/phase4-guardfreq-99-2026-11-30.md. Owner ruling 2026-11-30: the full fix is PARKED as measured-zero; build only the defence-in-depth check (structured warning + additive "guard_unproven" summary counter at the keep decision, no change to the decision itself), sequenced AFTER the issue 96 merge / phase-4-end work. Acceptance: byte-identical routed boards on all 92 gate boards, full ctest + both determinism gates green, a unit test forcing the stale state. Re-measure trigger: after T3.3 or T3.4 lands, or if guard_unproven is ever non-zero in a gate run - build the full fix then. Issue 99 stays open (guard-only). Status (2026-12-01): the guard-only check is BUILT on tm-phase4-99-guard (implementation a977f5fc) - acceptance met: container full ctest 589/589 with both determinism gates, routed boards byte-identical on all 92 gate boards, guard_unproven 0 on all 92 (record: bench/records/phase4-guard-check-99-2026-12-01.md). Held for the owner merge word.

**Issues 99, 93 and 70 (owner, 2027-01-01).** #99: the re-measure trigger fired - `guard_unproven` was not zero on 4 of 21 development boards, probably because saved zone fills are soft by default since PR 105 - so the full fix is built: every rung that leaves a connection open is proved, the refill's connections included. #93: both reporting faults fixed; an invalid via layer crashed the report. #70: not reproducible, also not at the commit it was reported on; closed. Status: DONE, not merged - branch `fix-99-93`. Record: bench/records/issue-99-93-2027-01-01.md. #26 stays open for the search-heuristic half.

**Fork review (owner, 2027-01-02): DONE, not merged.** Branch `fix-review-findings`, on `fix-99-93`. Nine faults with a wrong result and a group of smaller ones are fixed; the board runs found one more, a zone fill that could cover a custom pad on the back, which is also in the held v1.0.0. Routing on 21 boards: no connection lost, 2 more routed with `--relax`, 6 fewer vias per mode, no new DRC errors. Placement from scratch over 3 seeds: 2 more routed, 16 more open; no gain claimed. Record: bench/records/review-fixes-2027-01-02.md

## T2 — Measurement first: protocol and cause tally (1–2 weeks)

1. **Untruncated DRC judge** (Phase 2 Step 6 Lane A, still open): zero "unknown" boards.
2. **Deterministic gate protocol** (rule 3). Re-baseline phase-4-end on tiers B/C/D. This replaces both the 120 s unseeded gate and the 60M 1-variant A/B protocol. The protocol fixes the clean-up allowance explicitly - `--cleanup-work 20000000`, the seeded A/B protocol's reference value, until T2 calibrates its own: a work-capped run without the allowance hits Trap A and skips clean-up entirely.
   Saved A/B test criteria (owner-directed, 2026-12-01; the criteria the phase-3-end vs phase-4-end release A/B was judged against - record: bench/records/phase3-vs-phase4-release-ab-2026-12-01.md): corpus = the 92-board PCBench gate corpus (tiers B/C/D); host = the ML350 bench (bench/run.py in the judge container); budgets --work 60000000, --threads 4, --jobs 5; route args --seed 1 --variants 1 --no-gpu for both arms, an arm adding only flags that are part of its shipped configuration (phase-4-end: --cleanup-work 20000000); judge = untruncated KiCad DRC (added_errors). PASS requires: (1) fully-routed count equal AND the fully-routed set identical; (2) no board routes fewer connections than the reference arm; (3) total added DRC = 0 and no board adds more than the reference arm. Via reporting: headline = vias over the boards fully routed in BOTH arms, with the delta %; context = all-boards via totals plus the per-board change list. The protocol is deterministic: a re-run must reproduce routed counts board-for-board, and any mismatch invalidates the run.
3. **Residual cause tally** over the whole gate corpus via `causes` / `chains --causes`: boxed_in / walled / no_path_bare / too_deep / modelling, per tier.
   Prerequisite (owner ruling 2026-11-30, from the Phase 1 review loop): a unit test in which a chains --apply run produces a real side-effect closure and the row reports co_closed - the tally keys on co_closed, and at both 91fd302 and the current tip no test in tests/ mentions it, so 5c3db9b's evidence claim stands unbacked. The claim is corrected in a record when the test lands (history stays). Sequenced after the issue 96 fix lands, before T2 starts. Status (2026-12-01): DONE on tm-co-closed-test (test 898cdac1) - the test exists, passes host + container (589/589, both determinism gates), and is mutation-checked; the evidence-claim correction is recorded in bench/records/t2-co-closed-test-2026-12-01.md. Held for the owner merge word; T2 item 3 is unblocked once merged.
4. **Measure Phase 3 machinery under the new protocol:** rip-walls v2, escape-plan as a per-board variant, escape-stubs, clique, pair-negotiate. Park the ones that do nothing.
5. **Layer-aware MST as a portfolio variant** (measurement only, no code change; the slice stays KILLED as a default per T1.2): re-measure `--layer-aware-mst` under the deterministic gate protocol as a portfolio variant the gate picks per board. First measure seed noise on the OFF arm for kitspace_d20_tri_r0.3, rvi_v2x and MonApollo (seeds 1-5), so the T1 A/B deltas (-4 / -7 / +8 routed) can be judged against the noise band. Kill criterion for the portfolio arm: any added DRC, or no via reduction on the boards where it wins. T1 A/B record: bench/records/phase4a-layer-mst-ab-2026-11-29.md (-10.8% vias, 0 added DRC).
6. **Funded-on-incomplete clean-up as a portfolio variant** (measurement only, no code change; the behaviour stays out of the default per issue #94): re-measure the pre-fix build (6f3764b, preserved on the ML350 as build-bin/tracemaker-p4end, sha256 a760cb01d72bcbe639e1d723cc19c381c56e51041217bec7b539487d97d42085) under the deterministic gate protocol as a portfolio variant the gate picks per board - with the allowance funded on incomplete boards it gained routed connections on 9 boards and lost on 12 (record: bench/records/phase4-completion-comparison-2026-11-30.md). Kill criterion, mirrored from item 5: any added DRC, or no routed-connection gain on the boards where it wins.
7. **Pin/gate swapping** (carried from Phase 4B; issue #68 closed as not planned): the free-assignment oracle moved opens 982 -> 978 total across 20 failing tier B-D boards (bench/pin_swap.py), so it was not built. Revisit only if the item 3 cause tally shows a swap-shaped residual class.
8. **Online crosstalk budget** (carried from Phase 4C; issue #69 closed as not planned): no crosstalk model exists in the engine and the crules catalogue's TI spacings have no consumer. First step is the report-only crosstalk audit in src/analysis/; a budget is built only if the audit shows a consumer worth having.
9. **Corridor meanders** (carried from Phase 4C; issue #69): meanders are post-hoc trombones today, with no corridor reservation in the search. Measure whether corridor reservation would move completion on the ruled boards before building anything.
10. **The #26 search-heuristic field** (issue #26; the reporting half landed in T1.1): the route JSON's per-variant heuristic fields, alongside the shipped vias_by_layer_pair / length_by_layer / per-variant vias and length_mm.
11. **Further via reduction toward the 20% target** (carried from Phase 4A; issue #67 closed as not planned at -6.4%): the measured levers are the layer-aware MST portfolio variant (item 5) and T3.3 negotiation under work budgets. Anything beyond them is a proposal, not a schedule.

**Exit:** a published tally plus a baseline. It decides T3's order.

---

## T3 — What the AI Router needs from the engine (ordered by AI Router phase)

| # | Item | Consumed by | Premise / exit / kill |
|---|---|---|---|
| T3.1 | **Contract v1**: versioned JSON schemas for route/place/audit outputs; `--intent FILE` reader (subset; unknown sections warn); a placement report JSON (findings, cluster distances, RUDY/escape grid) | AI Router Ph. 2–3 | Exit: AI Router adapter tests pass against the schemas |
| T3.2 | **Placer constraints from intent**: clusters (radius), separations (HV/quiet/hot-loop), anchors, rooms, decap Hungarian assignment, test-point placement | AI Router Ph. 3 | Exit: intent-aware ≥ intent-blind on the doc 14 re-placement sets. Kill: no gain on completion or constraint satisfaction Status (2026-12-31): IN PROGRESS - constraints file, arrangements, packing and pin exits built (doc 04 §13 to §16), in v1.0.0; the AI Router's placement target was missed by one board of 20, so it ships there as experimental. |
| T3.3 | **Negotiation under work budgets (5.0)**: strict cap from pass 0, soft shared-cost search on strict failure, bounded passes, best-so-far across passes, multiplicative present cost | AI Router Ph. 4 | Premise: p4b §5, M22. Exit: ≥ 5 more gate boards fully routed at equal work. Kill: < 2 |
| T3.4 | **Pin-access-first (5.1)**: per-pad exit probe; 0–1-exit pins first with soft obstacles or a reserved corridor; escape options chosen per board | AI Router Ph. 4 | Premise: the T2 tally boxed_in share. Exit: boxed-in residuals −25% on tier D / srj20 |
| T3.5 | **Windowed negotiated reroute** behind `--reroute-window` (5.0 in a window) — only if the AI Router Ph. 4 A/B chooses engine finishing | AI Router Ph. 4 | Exit: closes ≥ 2 named residuals the AI Router finisher cannot |
| T3.6 | **Session server hardening**: route-selected-nets, place-unlocked, transactions, replay under the AI Router's concurrency | AI Router Ph. 3–4 | Exit: the AI Router finisher runs one session per job |
| T3.7 | **Finishing primitives on request**: RF via fences, thermal via arrays, xNet-aware length/delay targets, teardrop preservation / regeneration | AI Router Ph. 5 | Built only when the AI Router Ph. 5 A/B selects the engine for that capability |
| T3.8 | **Release binaries per AI Router release**: Linux x86_64 (backend); Windows / macOS for desktop if the AI Router ships native desktop routing | AI Router releases | Exit: sha-pinned artifacts attached to each tag Status (2026-12-31): IN PROGRESS - v1.0.0 prepared on branch release-1.0.0 (docs/handoff/v1.0.0.md); merge, tag and publication wait for the owner. |

---

## Parked (revisit only on an AI Router request or T2 evidence)
- **5A** conflict-driven chains + CP-SAT window solver: needs the tally to show deadlock cliques ≥ 10% of residual opens.
- **5B** OLUTE Steiner: needs a decomposition oracle showing a worthwhile ceiling. 4B measured topology as a small lever.
- **5C** adaptive portfolio control: after T3.3 / T3.4. Cheap once options are measured.
- **5D** BSP single-board parallelism: speed only, conditional on profiles.
- **Further 4A via polish:** stopped; vias move with search behaviour (T3.3).
- **4C crosstalk in A\*** and corridor meanders: parked; a report-only crosstalk audit can be done if the AI Router sign-off asks for it.
- **Phase 6A multi-physics:** DC IR drop is owned by the AI Router (its Phase 6). Thermal / HDI in-loop: parked.
- **Phase 6B open benchmark publishing:** reuse `pcbworld_d3`; the AI Router publishes the product scoreboard.
- **Phase 7 GPU:** abandoned. **Phase 8 ML:** parked.

## Upstream
- Keep `upstream-fork-base` and PR DingoOz/TraceMaker#96.
- Offer upstream any generic fixes (determinism, correctness). Programme-specific features stay in the fork.
- **Port upstream's bug fixes (owner, 2027-01-01).** Status (2027-01-01): DONE, merged with PR 105 (doc 05 §89). Not in the v1.0.0 draft.
- **Port upstream's speed-ups and options (owner, 2027-01-01).** Status (2027-01-01): DONE, merged with PR 105 (main at `02b40644`); holds upstream up to `22b9eeea` (doc 05 §90, D302). Routing takes a third of the time with the same totals. All new options are off by default. GPU and macOS code came along with the merge and is given up here; a native Windows build is planned (owner, 2027-01-01) and not started. The AI Router cannot use any of it before an engine release and a new pin.
- **Monthly check (owner, 2027-01-01).** The tag `upstream-synced-2027-01-01` marks the upstream commit taken so far; `git log --no-merges <newest upstream-synced tag>..<upstream main>` is what is new. Each upstream merge is a merge commit, never squashed, and gets a new dated tag.

## Tracking
- This file is `docs/programme-plan.md`. The root `plan.md` was removed at phase-4-end: it collided with upstream's `PLAN.md` on case-insensitive filesystems (a pointer file collides exactly as much as a full one); readers are pointed here from `README.md`.
- One milestone per T-phase. Status is updated in the same commit that changes it.
