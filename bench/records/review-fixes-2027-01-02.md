# Fixes from the fork review (2027-01-02)

Branch `fix-review-findings`, on `fix-99-93` (`e9d81718`). The review read the fork at main `02b40644`. Each finding was checked in the
code before anything was changed. Runs on the ML350 (72 threads), CPU only, in the build container (ubuntu 26.04, GCC 15). Boards: the
development boards of the AI Router's placement work; no exam boards.

## Fixed: faults with a wrong result

| Finding | What was wrong | Test (fails on the old code unless noted) |
|---|---|---|
| PL2 | `tracemaker-place --scratch` ended with exit 0 and `"legal": true` although parts fitted nowhere. Now exit 2, `"legal": false`, and the parts are listed in `unplaced`. `routable`, `eco` and `closure` judge a placement from scratch without excusing the input pile; `--mode auto` returns 2 if the placement it kept is not finished | `place_unfinished` (ctest), all four ways |
| PL1 | The congestion map counted the pins of ties (wishes, not wires) when a part moved, but not when counted afresh, so it drifted | `RUDY map: the pins of ties do not count` |
| R1 | After a relaxed round, each via clean-up trade was checked with its own new vias already in the check board, so any trade with a via was refused | `clean-up under relaxed rules keeps trades` |
| R2 | Vias without a mask tent need 2 × the mask opening between them; the search box only reached the clearance | `open vias: two mask openings are kept apart` |
| R3 | Half of a pair may pass its partner closer than others may; that map of free points was shared with its class. The exact check refused such routes, after the search was spent | `a pair half's closer gap`: shows that the two nets need different maps. No route was found where it changes the result |
| A2 | `chains`: several workers wrote to one table. Now read only | none: a race is not repeatable |
| AN1 | The escape proof did not see round and oval pads as pads, so a via in a BGA ball counted as a way out without `--via-in-pad` | `escape proof: a round or oval pad is a pad too` |
| CR1 | Keep-outs from the part library lay at the wrong end of parts on the back | `test_parts.cpp`, back footprint |
| P2 | Thermal vias of a turned pad were turned the wrong way; `--edge-via-fence` placed none on an outline drawn as a rectangle or polygon | two tests in `test_review_findings.cpp` |

## Fixed: found by the board runs, not by the review

`geom/clip.cpp`: a fill could cover copper of other nets. Clipper keeps the direction of an outline, and a custom pad on the back is
drawn clockwise. Where its keep-out overlapped a track's keep-out, the two cancelled and the fill went over both. On `screwbreaker_ScartPCB`
this gave five clearance errors against the GND zone; KiCad's own refill of the same file gives none. Fixed: every ring turns the same way.
Test: `keep-outs of shapes drawn clockwise and anticlockwise add up` (fails on the old code). The fault is also in `v1.0.0`
(`3e423ce0`, held), in main (`02b40644`) and in `a013f365`, the engine the AI Router pins. A file refilled by KiCad is not affected.

## Fixed: smaller faults

| Where | What was wrong | Test |
|---|---|---|
| `router.cpp`, commit | A blind or micro via kept the victims of the through via that was refused before it | none |
| `router.cpp`, allowances | With `--work` and `--time`, the work allowance of the clean-up could grow with the time used, so a slower machine could get another result from a run reported as deterministic. Each limit now has its own scale | none: needs a run that ends close to its time limit |
| `router.cpp`, allowances | No time limit and no work budget gave 0 × infinity | none |
| `refill.cpp` | With a clearance of 0, a fill ran over another net's via | yes |
| `layout_fixes.cpp`, `close_gaps.cpp` | New vias could break the board's minimum annular ring or hole size | yes (layout passes) |
| `rule_engine.cpp` | A quote inside a net name ended the name in a rule's condition; TraceMaker writes such rules itself | yes |
| `legality.cpp` | The fast free-spot test ignored no-track areas; a required distance between two parts did not count between their drilled pins | yes (first) |
| `global.cpp` | `--arrange`: the spreader took the big parts where the input had them, not where they were arranged | yes |
| `lns.cpp` | `--decap-hold`: the window search cut off better placements | yes |
| `repair.cpp` | Each repair step repeated the job's rounds, ramps and halving | none |
| `main.cpp`, `close` | Saved fills were not refilled round the new copper | none |
| `build_cmd.cpp` | A child stopped by a signal counted as success | none |
| `route_job.cpp` | `--advice-out` without `.json` at the end lost five letters | none |
| `tracemaker-view` | No message on a processor without AVX2 | none |
| KiCad plugin in this repository | Blind and micro vias became through vias. It now stops and says so | none |
| README, command page | Dependencies that do not exist, a wrong exit code 2, an option that does not exist, links to the upstream repository | – |

## Results

Suite: 696 of 696 pass.

**Routing**, 21 boards, old (`e9d81718`) against new, same seed and work budget. KiCad = `kicad-cli` 10.0.9 DRC, errors only, zones refilled.

| Mode | Routed | Open | Vias | Boards better / worse | Engine DRC | KiCad DRC |
|---|---|---|---|---|---|---|
| plain | 1,682 → 1,682 | 16 → 16 | 716 → 710 | 0 / 0 | 410 → 410 | 1,233 → 1,225 |
| route | 2,667 → 2,667 | 32 → 32 | 1,145 → 1,139 | 0 / 0 | 336 → 336 | 1,190 → 1,190 |
| relax | 2,653 → 2,655 | 46 → 44 | 1,053 → 1,047 | 1 / 0 | 336 → 336 | 1,186 → 1,183 |
| blind and micro vias | 2,667 → 2,667 | 32 → 32 | 1,145 → 1,139 | 0 / 0 | 336 → 336 | not run |

Both engine counts are made with the new checker. The 8 fewer KiCad errors in `plain` are mask bridges on ZLPLL, which KiCad counts
differently from run to run: no gain. No DRC class went up.

**Placement from scratch**, the same boards, seeds 1 to 3, each placement routed by the same engine. Run before the fill and time-limit
fixes, which the placer does not use.

| Seed | Routed | Open | Vias | Boards better / worse / same |
|---|---|---|---|---|
| 1 | 2,541 → 2,547 | 141 → 145 | 1,188 → 1,207 | 4 / 7 / 10 |
| 2 | 2,559 → 2,560 | 132 → 143 | 1,169 → 1,191 | 7 / 4 / 10 |
| 3 | 2,565 → 2,560 | 126 → 127 | 1,287 → 1,295 | 5 / 4 / 12 |

So the placement fixes make the result honest, not better: 2 more connections routed of 7,665, but 16 more left open (399 → 415) and
49 more vias. An earlier trial with fewer fixes went the other way (open 245 → 229, counted differently), and single boards move by up
to 11 connections between seeds; whether the difference is real is not settled. One board, `Kasumigasane-keypad`, has a part that fits
nowhere: it now ends with exit 2 in all three seeds, where the old code said the placement was legal.

Not run: the 92-board corpus.


## Checked and not changed

- **Wrong or as documented:** A1 (exit 3 after `--only-net` is documented), A3, IO1, P1, and the 14.3 GB attributed to PR 105.
  `solder_mask_min_width` is read for every board: KiCad keeps it in the board file.
- **Tried, left out:** counting connections that a victim's copper joined as lost in a rip-up trade (R5). All 84 runs came out
  byte for byte the same with and without it, so these boards cannot show whether it helps.
- **Real, left open:** a rule with severity `ignore` still sets the clearance (stricter than KiCad); `.kicad_dru` conditions with a
  function TraceMaker does not evaluate, negated; micro vias checked against the through-via minimums; only the first common layer of
  two items is checked; the legaliser of `--relax` clamps a move and its dual step together; the map of routed copper nearby leaves out
  per-layer widths (the exact check catches it); `close` always ends with exit 0; the KiCad plugin cannot add blind vias;
  61 of 678 tests skip in CI because their boards are not in the repository.
- **Not checked:** pin swapping, gloss, multichannel and silkscreen details, the antenna keep-out details (D302), KiCad 11 file
  details, the Windows list (belongs to the Windows build), and the review's improvement plans.
