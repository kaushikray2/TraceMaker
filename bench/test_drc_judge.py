# SPDX-License-Identifier: GPL-3.0-or-later
import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import drc_judge as judge
import run as bench_run


def item(kind="Track", x=1, uuid="a", ref="R1", net="GND", layer="F.Cu"):
    return {"uuid": uuid, "description": f"{kind} [{net}] of {ref} on {layer}",
            "pos": {"x": x, "y": 2}}


def violation(typ="clearance", severity="error", items=None):
    return {"type": typ, "severity": severity, "items": items if items is not None else [item()]}


def report(*entries, unit="mm"):
    return {"coordinate_units": unit, "violations": list(entries), "unconnected_items": []}


class PhysicalGateTests(unittest.TestCase):
    def test_courtyard_pairs_keep_a_moved_overlap_but_add_a_new_neighbour(self):
        def fp(ref, x):
            return {"uuid": ref, "description": f"Footprint {ref}", "pos": {"x": x, "y": 0}}
        before = report(violation("courtyards_overlap", items=[fp("U4", 0), fp("C1", 1)]))
        moved = report(violation("courtyards_overlap", items=[fp("U4", 0), fp("C1", 2)]))
        new = report(violation("courtyards_overlap", items=[fp("U4", 0), fp("C2", 2)]))
        self.assertEqual(judge.added_errors(before, moved, placement=True)["added_errors"], {"courtyards_overlap": 1})
        self.assertEqual(judge.added_errors(before, moved, placement=True, courtyard_pairs=True)["added_errors"], {})
        self.assertEqual(judge.added_errors(before, new, placement=True, courtyard_pairs=True)["added_errors"], {"courtyards_overlap": 1})
        edge = {"description": "Segment on Edge.Cuts", "pos": {"x": 9, "y": 0}}
        pad0 = report(violation("copper_edge_clearance", items=[edge, item("Pad 1", x=8, ref="C3")]))
        pad1 = report(violation("copper_edge_clearance", items=[edge, item("Pad 1", x=7, ref="C3")]))
        self.assertEqual(judge.added_errors(pad0, pad1, placement=True, courtyard_pairs=True)["added_errors"], {})

    def test_same_count_replacement_is_added(self):
        before, after = report(violation()), report(violation(items=[item(x=3)]))
        result = judge.added_errors(before, after)
        self.assertEqual(result["added_errors"], {"clearance": 1})
        self.assertFalse(judge.clean(result, 0))

    def test_netless_arc_graphic_is_not_routed_copper(self):
        # KiCad names a different piece of the same footprint graphic from run to run (PCBench MySensors_RNDKeyfob, livolo): not an added error.
        arc = lambda x: {"uuid": "a", "description": "Arc [<no net>] on F.Cu", "pos": {"x": x, "y": 2}}
        pad = item("Pad", x=3)
        before, after = report(violation("shorting_items", items=[arc(1), pad])), report(violation("shorting_items", items=[arc(2), pad]))
        self.assertEqual(judge.added_errors(before, after)["added_errors"], {})
        routed = {"uuid": "a", "description": "Arc [GND] on F.Cu, length 2 mm", "pos": {"x": 2, "y": 2}}
        self.assertEqual(judge.added_errors(before, report(violation("clearance", items=[routed, pad])))["added_errors"], {"clearance": 1})

    def test_multiplicity_and_item_order(self):
        a = violation(items=[item(), item("Pad", x=3)])
        b = violation(items=list(reversed(a["items"])))
        self.assertEqual(judge.added_errors(report(a), report(b))["error_gate"], "pass")
        self.assertEqual(judge.added_errors(report(a), report(b, b, b))["added_errors"], {"clearance": 2})

    def test_regenerated_ids_and_refs_are_not_physical_changes(self):
        before = report(violation())
        after = report(violation(items=[item(uuid="new", ref="REF123")]))
        self.assertEqual(judge.added_errors(before, after)["added_any"], {})

    def test_position_kind_net_and_layer_are_identity(self):
        for changed in (item(x=3), item("Via"), item(net="VCC"), item(layer="B.Cu")):
            with self.subTest(item=changed):
                self.assertEqual(judge.added_errors(report(violation()), report(violation(items=[changed])))["added_errors"], {"clearance": 1})

    def test_uuid_fallback_for_items_without_positions(self):
        a, b = item(uuid="a"), item(uuid="b")
        del a["pos"]
        del b["pos"]
        self.assertEqual(judge.added_errors(report(violation(items=[a])), report(violation(items=[b])))["added_errors"], {"clearance": 1})

    def test_coordinate_and_description_units_are_normalized(self):
        a = item(x=25.4)
        a["pos"]["y"] = 50.8
        a["description"] = "Track [GND] on F.Cu, length 25.4 mm"
        b = copy.deepcopy(a)
        b["pos"] = {"y": 2.0, "x": 1.0}
        b["description"] = "Track [GND] on F.Cu, length 1 in"
        self.assertEqual(judge.violations(report(violation(items=[a]))),
                         judge.violations(report(violation(items=[b]), unit="in")))
        with self.assertRaises(ValueError):
            judge.added_errors(report(), report(violation(), unit="unknown"))

    def test_severity_transition_is_not_cancelled(self):
        warning = report(violation("starved_thermal", "warning", [item("Pad")]))
        error = report(violation("starved_thermal", "error", [item("Pad")]))
        self.assertEqual(judge.added_errors(warning, error)["added_errors"], {"starved_thermal": 1})
        self.assertEqual(judge.added_errors(error, warning)["error_gate"], "pass")

    def test_refill_errors_gate_even_without_tracks(self):
        for typ in sorted(judge.REFILL_ROUTING_TYPES):
            for kind in ("Pad", "Zone", "Track", "Via", "Arc"):
                for severity in ("error", "warning"):
                    with self.subTest(typ=typ, kind=kind, severity=severity):
                        v = violation(typ, severity, [item(kind)])
                        result = judge.added_errors(report(), report(v))
                        self.assertEqual(result["error_gate"], "fail" if severity == "error" else "pass")
                        self.assertEqual(judge.added_errors(report(v), report(v))["error_gate"], "pass")
            a = violation(typ, items=[item("Pad"), item("Zone", x=0)])
            b = copy.deepcopy(a)
            b["items"][0]["pos"]["x"] = 3
            self.assertEqual(judge.added_errors(report(a), report(b))["added_errors"], {typ: 1})

    def test_thermal_same_items_different_layer_is_a_new_instance(self):
        pad = item("Pad", layer="*.Cu")
        pad["description"] = "PTH pad 1 [GND] of J1"
        zone = item("Zone", x=0, uuid="zone", layer="F.Cu and In2.Cu")
        a = violation("starved_thermal", items=[pad, zone])
        a["description"] = "Thermal relief connection to zone incomplete (layer F.Cu; zone min spoke count 2; actual 1)"
        b = copy.deepcopy(a)
        b["description"] = "Thermal relief connection to zone incomplete (layer In2.Cu; zone min spoke count 2; actual 1)"
        for placement in (False, True):
            with self.subTest(placement=placement):
                result = judge.added_errors(report(a), report(b), placement=placement)
                self.assertEqual(result["added_errors"], {"starved_thermal": 1})
                self.assertEqual(result["error_gate"], "fail")

    def test_thermal_same_layer_changed_spoke_details_is_not_new(self):
        pad = item("Pad", layer="*.Cu")
        pad["description"] = "PTH pad 1 [GND] of J1"
        zone = item("Zone", x=0, uuid="zone", layer="F.Cu and In2.Cu")
        a = violation("starved_thermal", items=[pad, zone])
        a["description"] = "Thermal relief connection to zone incomplete (layer F.Cu; zone min spoke count 2; actual 1)"
        b = copy.deepcopy(a)
        b["description"] = "Thermal relief connection to zone incomplete (layer F.Cu; zone min spoke count 3; actual 0)"
        for placement in (False, True):
            with self.subTest(placement=placement):
                result = judge.added_errors(report(a), report(b), placement=placement)
                self.assertEqual(result["added_errors"], {})
                self.assertEqual(result["error_gate"], "pass")

    def test_pad_noise_is_diagnostic_but_track_errors_gate(self):
        for typ in ("clearance", "solder_mask_bridge"):
            pad = judge.added_errors(report(), report(violation(typ, items=[item("Pad")])))
            self.assertEqual(pad["added_any"], {typ: 1})
            self.assertEqual(pad["error_gate"], "pass")
            self.assertEqual(judge.added_errors(report(), report(violation(typ)))["error_gate"], "fail")
        immutable = judge.added_errors(report(), report(violation("lib_footprint_mismatch")))
        self.assertEqual(immutable["error_gate"], "pass")

    def test_placement_keeps_rigid_footprint_policy(self):
        internal = violation(items=[item("Pad"), item("Graphic", x=4)])
        cross = violation(items=[item("Pad"), item("Pad", x=4, ref="R2")])
        self.assertEqual(bench_run.place_added(report(), report(internal)), {})
        self.assertEqual(bench_run.place_added(report(), report(cross)), {"clearance": 1})
        board_item = violation(items=[item("Pad"), {"description": "Zone [VCC] on F.Cu", "pos": {"x": 0, "y": 0}}])
        self.assertEqual(bench_run.place_added(report(), report(board_item)), {"clearance": 1})
        # A thermal depends on the plane even when KiCad names only its pad.
        for typ in judge.REFILL_ROUTING_TYPES:
            self.assertEqual(bench_run.place_added(report(), report(violation(typ, items=[item("Pad")]))), {typ: 1})

    def test_placement_same_count_replacement(self):
        before = report(violation(items=[item("Pad"), item("Pad", x=4, ref="R2")]))
        after = report(violation(items=[item("Pad"), item("Pad", x=5, ref="R2")]))
        self.assertEqual(bench_run.place_added(before, after), {"clearance": 1})

    def test_caps_boundary_and_both_sides(self):
        for typ in ("clearance", "starved_thermal", "isolated_copper", "track_width"):
            cap = judge.CAPS.get(typ, judge.CAPS["default"])
            below = report(*([violation(typ)] * (cap - 1)))
            self.assertEqual(judge.added_errors(below, below)["error_gate"], "pass")
            for size in (cap, cap + 1):
                capped = report(*([violation(typ)] * size))
                for before, after in ((capped, report()), (report(), capped), (capped, capped)):
                    with self.subTest(typ=typ, size=size):
                        result = judge.added_errors(before, after)
                        self.assertEqual(result["error_gate"], "unknown")
                        self.assertEqual(result["capped_evaluated_types"], [typ])
                        self.assertFalse(judge.clean(result, 0))

    def test_warning_only_caps_and_mixed_severities(self):
        warnings = report(*([violation("starved_thermal", "warning")] * 199))
        result = judge.added_errors(warnings, warnings)
        self.assertEqual(result["error_gate"], "pass")
        self.assertEqual(result["capped_not_evaluated_types"], ["starved_thermal"])
        for before, after in ((warnings, report(violation("starved_thermal"))),
                              (report(violation("starved_thermal")), warnings)):
            self.assertEqual(judge.added_errors(before, after)["error_gate"], "unknown")
        mixed = report(*([violation("clearance", "warning")] * 498), violation())
        self.assertEqual(judge.added_errors(report(), mixed)["error_gate"], "unknown")
        immutable = report(*([violation("lib_footprint_mismatch")] * 199))
        self.assertEqual(judge.added_errors(immutable, immutable)["error_gate"], "pass")

    def test_diagnostic_error_cap_is_conservative(self):
        pads = report(*([violation(items=[item("Pad")])] * 499))
        self.assertEqual(judge.added_errors(pads, pads)["error_gate"], "unknown")
        result = judge.added_errors(pads, pads, placement=True)
        self.assertEqual(result["error_gate"], "unknown")


class ComparisonCliTests(unittest.TestCase):
    def compare(self, result, *, place_gate=None):
        with tempfile.TemporaryDirectory() as directory:
            dirs = [Path(directory) / name for name in ("before", "after")]
            for path in dirs:
                path.mkdir()
                row = {"board": "synthetic", "completion": 1.0, "clean": judge.clean(result, 0), **result}
                if place_gate:
                    row["place_error_gate"] = place_gate
                (path / "boards.jsonl").write_text(json.dumps(row) + "\n")
            return subprocess.run([sys.executable, str(Path(__file__).with_name("compare_runs.py")), *map(str, dirs)],
                                  capture_output=True, text=True)

    def test_unknown_cannot_pass_even_when_both_runs_are_not_clean(self):
        cap = report(*([violation("track_width")] * 199))
        result = self.compare(judge.added_errors(cap, cap))
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("gate unknown", result.stdout)

    def test_warning_only_cap_comparison_passes(self):
        cap = report(*([violation("track_width", "warning")] * 199))
        result = self.compare(judge.added_errors(cap, cap))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_placement_unknown_cannot_pass(self):
        result = self.compare(judge.added_errors(report(), report()), place_gate="unknown")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)


class SplitRefinementTests(unittest.TestCase):
    BOARD = """(kicad_pcb (version 20240108) (generator "test")
  (general (thickness 1.6))
  (footprint "lib:fp" (layer "F.Cu") (uuid "fp-a"))
  (module "old" (layer "F.Cu") (uuid "fp-b"))
  (segment (start 0 0) (end 1 1) (width 0.2) (layer "F.Cu") (net 1) (uuid "tr-a"))
  (via (at 2 2) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 1) (uuid "via-a"))
  (zone (net 1) (layer "F.Cu") (uuid "zone-a") (polygon (pts (xy 0 0))))
  (gr_line (start 0 0) (end 5 5) (layer "Edge.Cuts") (width 0.1) (uuid "gr-a"))
  (gr_text "text (with parens)" (at 1 1) (layer "F.SilkS"))
)
"""

    def test_split_keeps_non_splittable_and_partitions_items(self):
        seen = {}
        for g in range(4):
            out = judge.split_board_text(self.BOARD, {g}, 4)
            self.assertIn("gr-a", out)
            self.assertIn("(with parens)", out)
            self.assertIn("(general", out)
            for u in ("fp-a", "fp-b", "tr-a", "via-a", "zone-a"):
                if u in out:
                    seen.setdefault(u, set()).add(g)
        for u in ("fp-a", "fp-b", "tr-a", "via-a", "zone-a"):
            self.assertEqual(len(seen[u]), 1, u)

    def test_refinement_targets(self):
        capped_smb = report(*[violation("solder_mask_bridge", items=[item(x=i)]) for i in range(199)])
        self.assertEqual(judge.refinement_targets(capped_smb), ["solder_mask_bridge"])
        capped_lib = report(*[violation("lib_footprint_issues", severity="warning", items=[item(x=i)]) for i in range(199)])
        self.assertEqual(judge.refinement_targets(capped_lib), [])
        capped_outline = report(*[violation("invalid_outline", items=[item(x=i)]) for i in range(199)])
        self.assertEqual(judge.refinement_targets(capped_outline), [])

    def test_invalid_outline_cap_does_not_force_unknown(self):
        def edge(x):
            return {"description": "Segment on Edge.Cuts", "pos": {"x": x, "y": 0}}
        before = report(*[violation("invalid_outline", items=[edge(i)]) for i in range(199)])
        after = report(*[violation("invalid_outline", items=[edge(i)]) for i in range(199)])
        result = judge.added_errors(before, after)
        self.assertEqual(result["error_gate"], "pass")
        self.assertIn("invalid_outline", result["capped_not_evaluated_types"])

    PAIRS = (("s1", "s2"), ("s3", "s4"), ("s1", "s3"))

    def _pair_report(self, present):
        pos = {"s1": 1, "s2": 2, "s3": 3, "s4": 4}
        out = []
        for a, b in self.PAIRS:
            if a in present and b in present:
                out.append(violation("clearance", items=[item(x=pos[a], uuid=a), item(x=pos[b], uuid=b)]))
        return report(*out)

    def test_refine_merges_covering_runs(self):
        board = "(kicad_pcb (version 20240108) " + " ".join(
            '(segment (start 0 0) (end 1 1) (width 0.2) (layer "F.Cu") (net 1) (uuid "' + u + '"))'
            for u in ("s1", "s2", "s3", "s4")) + ")"
        base = report(*[violation("clearance", items=[item(x=i)]) for i in range(500)],
                      violation("silk_overlap", items=[item(x=99)]))

        def fake(path):
            text = Path(path).read_text()
            present = {u for u in ("s1", "s2", "s3", "s4") if ('"' + u + '"') in text}
            return self._pair_report(present)

        with tempfile.TemporaryDirectory() as td:
            bp = Path(td) / "b.kicad_pcb"
            bp.write_text(board)
            refined = judge.refine_report(bp, base, fake, Path(td) / "work")
        self.assertIsNotNone(refined)
        self.assertEqual(refined["refined_types"], ["clearance"])
        self.assertEqual(refined["refined_groups"], 4)
        counts = judge.instance_counts(judge.violations(refined))
        self.assertEqual(counts, {"clearance": 3, "silk_overlap": 1})
        self.assertNotIn("clearance", judge.capped_types(refined))
        silk = [v for v in refined["violations"] if v["type"] == "silk_overlap"]
        self.assertEqual(len(silk), 1)

    def test_refined_types_difference_normally(self):
        def big(offset=0):
            r = report(*[violation("clearance", items=[item(x=i + offset)]) for i in range(500)])
            r["refined_types"] = ["clearance"]
            return r
        same = judge.added_errors(big(), big())
        self.assertEqual(same["error_gate"], "pass")
        self.assertEqual(same["capped"], {"before": {}, "after": {}})
        grown = judge.added_errors(big(), big(offset=1000))
        self.assertEqual(grown["error_gate"], "fail")
        self.assertEqual(grown["added_errors"], {"clearance": 500})
        one_side = judge.added_errors(big(), report(*[violation("clearance", items=[item(x=i)]) for i in range(500)]))
        self.assertEqual(one_side["error_gate"], "unknown")


    def test_refined_mask_bridges_difference_by_presence(self):
        def smb(n):
            r = report(*[violation("solder_mask_bridge", items=[item("Pad"), item("Pad", x=3, ref="R2")]) for _ in range(n)])
            r["refined_types"] = ["solder_mask_bridge"]
            return r
        # The same bridge pair counted 4x before and 6x after is aperture
        # segmentation drift, not new physical bridges.
        drift = judge.added_errors(smb(4), smb(6), placement=True)
        self.assertEqual(drift["added_errors"], {})
        self.assertEqual(drift["error_gate"], "pass")
        # A genuinely new bridge pair is still an addition.
        after = smb(4)
        after["violations"].append(violation("solder_mask_bridge", items=[item("Pad", x=50), item("Pad", x=53, ref="R2")]))
        grown = judge.added_errors(smb(4), after, placement=True)
        self.assertEqual(grown["added_errors"], {"solder_mask_bridge": 1})
        self.assertEqual(grown["error_gate"], "fail")

    def test_unrefined_mask_bridges_keep_multiplicity(self):
        def smb(n):
            return report(*[violation("solder_mask_bridge", items=[item("Pad"), item("Pad", x=3, ref="R2")]) for _ in range(n)])
        result = judge.added_errors(smb(4), smb(6), placement=True)
        self.assertEqual(result["added_errors"], {"solder_mask_bridge": 2})

    def test_refine_escalates_and_fails_loudly(self):
        board = '(kicad_pcb (version 20240108) (segment (start 0 0) (end 1 1) (width 0.2) (layer "F.Cu") (net 1) (uuid "s1")))'
        base = report(*[violation("clearance", items=[item(x=i)]) for i in range(500)])

        def capped(path):
            return report(*[violation("clearance", items=[item(x=i)]) for i in range(500)])

        def rung6(path):
            if "split-4-" in Path(path).name:
                return capped(path)
            return report()

        with tempfile.TemporaryDirectory() as td:
            bp = Path(td) / "b.kicad_pcb"
            bp.write_text(board)
            refined = judge.refine_report(bp, base, rung6, Path(td) / "w1")
            self.assertIsNotNone(refined)
            self.assertEqual(refined["refined_groups"], 6)
            self.assertIsNone(judge.refine_report(bp, base, capped, Path(td) / "w2"))



class AllowlistAndControlTests(unittest.TestCase):
    def test_refinement_targets_are_allowlist_only(self):
        def capped(typ):
            n = judge.CAPS.get(typ, judge.CAPS["default"])
            return report(*[violation(typ, items=[item(x=i)]) for i in range(n)])
        for typ in ("clearance", "hole_clearance", "hole_to_hole", "shorting_items",
                    "solder_mask_bridge", "copper_edge_clearance", "courtyards_overlap",
                    "pth_inside_courtyard", "npth_inside_courtyard", "annular_width",
                    "drill_out_of_range", "malformed_courtyard", "tracks_crossing"):
            with self.subTest(typ=typ):
                self.assertEqual(judge.refinement_targets(capped(typ)), [typ])
        for typ in ("isolated_copper", "starved_thermal", "length_mismatch",
                    "via_dangling", "holes_co_located", "silk_over_copper"):
            with self.subTest(typ=typ):
                self.assertEqual(judge.refinement_targets(capped(typ)), [])

    def test_unrefinable_capped_names_only_gate_evaluated_outsiders(self):
        def capped(typ, severity="error"):
            n = judge.CAPS.get(typ, judge.CAPS["default"])
            return report(*[violation(typ, severity=severity, items=[item(x=i)]) for i in range(n)])
        self.assertEqual(judge.unrefinable_capped(capped("starved_thermal")), ["starved_thermal"])
        self.assertEqual(judge.unrefinable_capped(capped("isolated_copper")), ["isolated_copper"])
        self.assertEqual(judge.unrefinable_capped(capped("length_mismatch")), ["length_mismatch"])
        self.assertEqual(judge.unrefinable_capped(capped("clearance")), [])
        self.assertEqual(judge.unrefinable_capped(capped("invalid_outline")), [])
        self.assertEqual(judge.unrefinable_capped(capped("silk_over_copper", severity="warning")), [])
        self.assertEqual(judge.unrefinable_capped(capped("lib_footprint_issues", severity="warning")), [])

    def test_refine_report_refuses_an_unrefinable_report(self):
        base = report(*[violation("clearance", items=[item(x=i)]) for i in range(500)],
                      *[violation("starved_thermal", items=[item(x=i)]) for i in range(199)])
        calls = []
        def fake(path):
            calls.append(path)
            return report()
        with tempfile.TemporaryDirectory() as td:
            bp = Path(td) / "b.kicad_pcb"
            bp.write_text("(kicad_pcb (version 20240108))")
            self.assertIsNone(judge.refine_report(bp, base, fake, Path(td) / "w"))
        self.assertEqual(calls, [])

    PAIRS = (("s1", "s2"), ("s3", "s4"), ("s1", "s3"))

    def test_forced_refinement_reproduces_the_full_board_set(self):
        # Ground-truth control in miniature: the type is below its cap,
        # so the full-board report is exact; forcing refinement must
        # merge back exactly the same instance multiset.
        pos = {"s1": 1, "s2": 2, "s3": 3, "s4": 4}
        def pair_report(present):
            out = []
            for a, b in self.PAIRS:
                if a in present and b in present:
                    out.append(violation("clearance", items=[item(x=pos[a], uuid=a), item(x=pos[b], uuid=b)]))
            return report(*out)
        board = "(kicad_pcb (version 20240108) " + " ".join(
            '(segment (start 0 0) (end 1 1) (width 0.2) (layer "F.Cu") (net 1) (uuid "' + u + '"))'
            for u in ("s1", "s2", "s3", "s4")) + ")"
        base = pair_report({"s1", "s2", "s3", "s4"})
        def fake(path):
            text = Path(path).read_text()
            return pair_report({u for u in pos if ('"' + u + '"') in text})
        with tempfile.TemporaryDirectory() as td:
            bp = Path(td) / "b.kicad_pcb"
            bp.write_text(board)
            self.assertIs(judge.refine_report(bp, base, fake, Path(td) / "w0"), base)
            refined = judge.refine_report(bp, base, fake, Path(td) / "w1", force_types={"clearance"})
        self.assertIsNotNone(refined)
        self.assertEqual(refined["refined_types"], ["clearance"])
        self.assertEqual(judge.violations(refined), judge.violations(base))


class SignatureNormalisationTests(unittest.TestCase):
    NIL = "00000000-0000-0000-0000-000000000000"

    def _rep(self, ref, x):
        return {"uuid": self.NIL, "description": f"Footprint {ref}", "pos": {"x": x, "y": 9}}

    def test_nil_uuid_party_is_dropped(self):
        pad = item("Pad", x=1, uuid="pad-uuid")
        with_rep = report(violation("annular_width", items=[pad, self._rep("V35_20", 105)]))
        other_rep = report(violation("annular_width", items=[pad, self._rep("V33_20", 103)]))
        bare = report(violation("annular_width", items=[pad]))
        self.assertEqual(judge.violations(with_rep), judge.violations(other_rep))
        self.assertEqual(judge.violations(with_rep), judge.violations(bare))

    def test_guard_two_violations_sharing_the_dropped_item_stay_two(self):
        rep_item = self._rep("V35_20", 105)
        v1 = violation("clearance", items=[item(x=1), rep_item])
        v2 = violation("clearance", items=[item(x=2), rep_item])
        both = judge.violations(report(v1, v2))
        self.assertEqual(len(both), 2)
        self.assertEqual(sum(both.values()), 2)
        result = judge.added_errors(report(v1), report(v2))
        self.assertEqual(result["added_errors"], {"clearance": 1})

    def test_real_uuid_party_is_kept(self):
        pad = item("Pad", x=1, uuid="pad-uuid")
        fp = {"uuid": "fp-real-uuid", "description": "Footprint U2", "pos": {"x": 9, "y": 9}}
        with_fp = report(violation("annular_width", items=[pad, fp]))
        bare = report(violation("annular_width", items=[pad]))
        self.assertNotEqual(judge.violations(with_fp), judge.violations(bare))

    def test_refined_courtyards_difference_by_presence(self):
        def pair(a, b, x):
            fa = {"uuid": f"fp-{a}", "description": f"Footprint {a}", "pos": {"x": x, "y": 0}}
            fb = {"uuid": f"fp-{b}", "description": f"Footprint {b}", "pos": {"x": x + 1, "y": 0}}
            return violation("courtyards_overlap", items=[fa, fb])
        def refined_with(n, extra=None):
            vs = [pair("U4", "C1", 0) for _ in range(n)]
            if extra:
                vs.append(extra)
            r = report(*vs)
            r["refined_types"] = ["courtyards_overlap"]
            return r
        drift = judge.added_errors(refined_with(4), refined_with(6), placement=True)
        self.assertEqual(drift["added_errors"], {})
        self.assertEqual(drift["error_gate"], "pass")
        grown = judge.added_errors(refined_with(4), refined_with(4, extra=pair("U4", "C2", 10)), placement=True)
        self.assertEqual(grown["added_errors"], {"courtyards_overlap": 1})
        self.assertEqual(grown["error_gate"], "fail")

    def test_unrefined_courtyards_keep_multiplicity(self):
        def pair():
            fa = {"uuid": "fp-U4", "description": "Footprint U4", "pos": {"x": 0, "y": 0}}
            fb = {"uuid": "fp-C1", "description": "Footprint C1", "pos": {"x": 1, "y": 0}}
            return violation("courtyards_overlap", items=[fa, fb])
        before = report(*[pair() for _ in range(4)])
        after = report(*[pair() for _ in range(6)])
        result = judge.added_errors(before, after, placement=True)
        self.assertEqual(result["added_errors"], {"courtyards_overlap": 2})


class PadRefinementTests(unittest.TestCase):
    GIANT = ("(kicad_pcb (version 20240108) (general (thickness 1.6)) "
             "(footprint \"lib:giant\" (layer \"F.Cu\") (uuid \"fp-g\") "
             + " ".join('(pad "%d" smd rect (at %d 0) (size 1 1) (layers "F.Cu") (uuid "pad-%02d"))' % (n, n, n)
                        for n in range(1, 26))
             + ") (gr_line (start 0 0) (end 5 5) (layer \"Edge.Cuts\") (width 0.1) (uuid \"gr-a\")))")

    def test_pad_split_partitions_pads_and_keeps_shell(self):
        seen = {}
        for g in range(4):
            out = judge.split_board_text_pads(self.GIANT, {("p", g)}, 4, 2)
            self.assertIn("lib:giant", out)
            self.assertIn("gr-a", out)
            for n in range(1, 26):
                if ('"pad-%02d"' % n) in out:
                    seen.setdefault(n, set()).add(g)
        self.assertEqual(len(seen), 25)
        for n, gs in seen.items():
            self.assertEqual(len(gs), 1, n)
        full = judge.split_board_text_pads(self.GIANT, {("p", g) for g in range(4)}, 4, 2)
        self.assertEqual(full.count("(pad"), 25)

    def test_pad_subgroups_are_balanced(self):
        parts, _, _ = judge._top_level_elements(self.GIANT)
        assign = judge._pad_subgroups(self.GIANT, parts, 8)
        self.assertEqual(len(assign), 25)
        sizes = [0] * 8
        for g in assign.values():
            sizes[g] += 1
        self.assertLessEqual(max(sizes) - min(sizes), 1)

    def test_pad_filtered_keeps_non_pad_children(self):
        seg = ('(footprint "lib:x" (layer "F.Cu") (uuid "fp-1") '
               '(fp_text reference "U1 (rev)" (at 0 0) (layer "F.SilkS")) '
               '(pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (uuid "pad-a")) '
               '(pad "2" smd rect (at 1 0) (size 1 1) (layers "F.Cu") (uuid "pad-b")))')
        board = "(kicad_pcb (version 20240108) " + seg + ")"
        parts, _, _ = judge._top_level_elements(board)
        assign = judge._pad_subgroups(board, parts, 2)
        groups = {judge._pad_subgroups(board, parts, 2)[k] for k in assign}
        self.assertEqual(len(groups), 2)
        kept_one = {list(groups)[0]}
        fpi = next(i for i, (_, _, k) in enumerate(parts) if k == "footprint")
        out = judge._pad_filtered(seg, fpi, kept_one, assign)
        self.assertEqual(out.count("(pad"), 1)
        self.assertIn("U1 (rev)", out)
        self.assertIn("fp-1", out)
        self.assertEqual(judge._pad_filtered(seg, fpi, groups, assign), seg)

    def test_pad_refine_recovers_giant_footprint_pairs(self):
        base = report(*[violation("solder_mask_bridge", items=[item(x=i)]) for i in range(250)])

        def fake(path):
            text = Path(path).read_text()
            present = [n for n in range(1, 26) if ('"pad-%02d"' % n) in text]
            pairs = [(a, b) for i, a in enumerate(present) for b in present[i + 1:]]
            out = [violation("solder_mask_bridge",
                             items=[item("Pad", x=a, uuid="pa"), item("Pad", x=b, uuid="pb")])
                   for a, b in pairs]
            return report(*out[:199])  # KiCad truncates a capped type's list

        with tempfile.TemporaryDirectory() as td:
            bp = Path(td) / "b.kicad_pcb"
            bp.write_text(self.GIANT)
            refined = judge.refine_report(bp, base, fake, Path(td) / "work")
        self.assertIsNotNone(refined)
        self.assertEqual(refined["refined_types"], ["solder_mask_bridge"])
        self.assertEqual(refined["refined_pad_types"], ["solder_mask_bridge"])
        counts = judge.instance_counts(judge.violations(refined))
        self.assertEqual(counts, {"solder_mask_bridge": 300})
        # 300 exact instances exceed the cap count; the gate trusts the
        # refinement instead of reading the count as truncation.
        self.assertEqual(judge.capped_types(refined), {"solder_mask_bridge": 300})
        self.assertEqual(judge.added_errors(refined, refined)["error_gate"], "pass")


if __name__ == "__main__":
    unittest.main()
