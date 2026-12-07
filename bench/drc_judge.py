# SPDX-License-Identifier: GPL-3.0-or-later
"""Stdlib-only physical-instance gates for KiCad DRC JSON (doc 10, D106)."""
from collections import Counter
import hashlib
import itertools
import pathlib
from decimal import Decimal, ROUND_HALF_EVEN
import json
import re

JUDGE_CODE_VERSION = "instance-v7-stable-signatures"
JUDGE_FLAGS = ["--format", "json", "--severity-all", "--all-track-errors"]
# KiCad 10.0.x stops reporting at these counts, across severities. A report at
# the boundary is potentially truncated, not proof that exactly this many exist.
CAPS = {"clearance": 499, "unconnected_items": 499, "default": 199}
# Items KiCad attributes without a board identity carry the nil UUID: the
# annular-width representative footprint (an engine-side attribution, not
# the pad's parent - it changes from load to load and from subset to
# subset), and any footprint party on a legacy board whose file stores no
# UUIDs. Their description and position are not a stable identity, so the
# signature drops them; the stable parties (a pad or track by description
# and position) carry the instance. Owner ruling, 2026-12-07.
NIL_UUID = "00000000-0000-0000-0000-000000000000"
UNIT_NM = {"mm": 1000000, "in": 25400000, "inch": 25400000,
           "mils": 25400, "mil": 25400, "nm": 1}
NOT_ROUTING = frozenset({
    "lib_footprint_issues", "lib_footprint_mismatch", "silk_overlap", "silk_over_copper", "silk_edge_clearance",
    "text_height", "text_thickness", "courtyards_overlap", "missing_courtyard", "malformed_courtyard",
    "footprint_type_mismatch", "footprint_filters_mismatch", "nonmirrored_text_on_back_layer",
    "npth_inside_courtyard", "pth_inside_courtyard", "duplicate_footprints", "extra_footprint",
    "missing_footprint", "footprint_symbol_mismatch", "unconnected_items", "track_dangling", "via_dangling",
    "holes_co_located",
})
REFILL_ROUTING_TYPES = frozenset({"starved_thermal", "isolated_copper"})
PLACEMENT_ERRORS = frozenset({
    "courtyards_overlap", "pth_inside_courtyard", "npth_inside_courtyard", "copper_edge_clearance", "clearance",
    "shorting_items", "solder_mask_bridge", "hole_clearance", "hole_to_hole", "malformed_courtyard",
}) | REFILL_ROUTING_TYPES


# KiCad's invalid-outline provider only ever names Edge.Cuts graphic items.
# Routing never creates, moves or deletes graphic items, so a capped
# invalid_outline count is the same before and after by construction and
# cannot hide an added routing or placement error. The type stays excluded
# from the additions like every capped type; it just does not force the
# gate to "unknown".
NEVER_EVALUATED_CAPPED = frozenset({"invalid_outline"})


# Split refinement is exact only for a check whose verdict on an instance
# depends on one item or on an unordered pair of items: a covering design
# keeps every such pair together in at least one run, in the same scope,
# so the merged instance set is the full-board set. Only these types may
# be refined (owner ruling, 2026-12-07). The first nine are the named
# pair/single checks; annular_width (one via or pad ring),
# drill_out_of_range (one hole against the allowed drill range),
# malformed_courtyard (a single footprint courtyard polygon) and
# tracks_crossing (a pair of tracks) are the justified additions.
REFINABLE_TYPES = frozenset({
    "clearance", "hole_clearance", "hole_to_hole", "shorting_items",
    "solder_mask_bridge", "copper_edge_clearance", "courtyards_overlap",
    "pth_inside_courtyard", "npth_inside_courtyard", "annular_width",
    "drill_out_of_range", "malformed_courtyard", "tracks_crossing",
})
# Everything else is never refined. Context-dependent types
# (isolated_copper, starved_thermal) are decided by the zone fill and by
# the pads and vias around them, which splitting removes; net-level
# checks (length, skew, via count, coupled length) have no per-instance
# split semantics at all. When a capped gate-evaluated type sits outside
# the allowlist the report cannot be made exact: unrefinable_capped()
# names it and the caller fails loudly instead of scoring a truncated
# report.


def _nm(value, unit):
    number = Decimal(str(value)) * UNIT_NM[unit]
    if not number.is_finite():
        raise ValueError("non-finite DRC coordinate")
    return int(number.to_integral_value(rounding=ROUND_HALF_EVEN))


def _description(text):
    # Footprint references and UUIDs can be regenerated without changing copper.
    text = re.sub(r"\s+of\s+\S+", "", text)
    return re.sub(r"(-?\d+(?:\.\d+)?)\s*(mm|inch|in|mils|mil|nm)\b",
                  lambda m: f"{_nm(m[1], m[2])}nm", text)


def _routed_item(description):
    # An arc without a net is a copper graphic of the board or of a footprint, not a routed arc track. KiCad names a different piece of the same
    # graphic from run to run (PCBench MySensors_RNDKeyfob, livolo), so counting it as routed made a pre-existing defect look added.
    if description.startswith(("Track", "Via")):
        return True
    return description.startswith("Arc") and "[<no net>]" not in description


def routed_copper(violation):
    return any(_routed_item(i.get("description", "")) for i in violation.get("items", []))


def own_footprint(violation):
    # A rigid footprint cannot change its internal pad/graphic relationships.
    refs = [re.search(r" of ([^ ]+)(?: on [^ ]+)?$", i.get("description", ""))
            for i in violation.get("items", [])]
    return bool(refs) and all(refs) and len({m[1] for m in refs}) == 1


def routing_error(violation):
    return violation["type"] not in NOT_ROUTING and (
        violation["type"] in REFILL_ROUTING_TYPES or routed_copper(violation))


def placement_error(violation):
    # A pad-only thermal finding depends on the surrounding zone, not only on
    # the rigid footprint; it is not an immutable single-footprint defect.
    return violation["type"] in PLACEMENT_ERRORS and (
        violation["type"] in REFILL_ROUTING_TYPES or not own_footprint(violation))


# M24 (D192): with courtyard_pairs, an error a footprint carries with it is matched by the footprints (and pads) it names, wherever
# they are: a courtyard overlap by its pair of footprints, a malformed courtyard by its footprint, a pad too close to the board edge
# by that pad. A part that moves while it keeps overlapping the same neighbour then keeps its error instead of adding one; an
# overlap with a new neighbour is still added. Clearance, shorts and holes stay matched by position.
PAIR_TYPES = frozenset({"courtyards_overlap", "malformed_courtyard", "copper_edge_clearance"})


def violations(report, *, predicate=None, courtyard_pairs=False):
    """Error multiset: type, physical items, severity; item order is irrelevant."""
    unit = report.get("coordinate_units", "mm")
    if unit not in UNIT_NM:
        raise ValueError(f"unsupported DRC coordinate_units: {unit!r}")
    instances = Counter()
    for violation in report.get("violations", []):
        if violation.get("severity") != "error" or (predicate and not predicate(violation)):
            continue
        items = []
        for item in violation.get("items", []):
            if item.get("uuid") == NIL_UUID:
                continue  # unstable attribution, not a stable party (above)
            pos = item.get("pos", {})
            position = tuple(_nm(pos[axis], unit) for axis in ("x", "y")) if pos else ()
            if courtyard_pairs and violation["type"] in PAIR_TYPES:
                items.append(("", item.get("description", ""), ()))  # the raw description keeps "of REF"
                continue
            items.append(("" if position else item.get("uuid", ""),
                          _description(item.get("description", "")), position))
        # PTH pads and multilayer zones do not name the affected copper layer
        # in their item labels. Keep the violation's layer context, but not
        # variable measurements such as minimum/actual thermal spoke counts.
        layers = tuple(sorted(set(re.findall(r"\blayer\s+([\w.]+)", violation.get("description", "")))))
        signature = (violation["type"], "error", tuple(sorted(items)),
                     _description(violation.get("description", "")) if not items else "", layers)
        instances[signature] += 1
    return instances


def instance_counts(instances):
    counts = Counter()
    for signature, number in instances.items():
        counts[signature[0]] += number
    return dict(sorted(counts.items()))


def summarize(report):
    """Retain native instances alongside the historical drc() count fields."""
    return {**report, "errors": instance_counts(violations(report)),
            "routed_errors": instance_counts(violations(report, predicate=routing_error)),
            "cross_errors": instance_counts(violations(report, predicate=lambda v: not own_footprint(v))),
            "unconnected": len(report.get("unconnected_items", []))}


def capped_types(report):
    counts = Counter(v["type"] for v in report.get("violations", []))
    return {kind: count for kind, count in sorted(counts.items())
            if count >= CAPS.get(kind, CAPS["default"])}


def added_errors(before, after, *, placement=False, courtyard_pairs=False):
    """A removed error cannot cancel a new physical instance of the same type.

    Capped types with errors on either side are unknown even if the listed
    errors are diagnostic-only: the omitted instances may involve routed copper.
    Warning-only saturation and immutable routing types remain diagnostic.
    """
    capped = {"before": capped_types(before), "after": capped_types(after)}
    # A type a split refinement already counted exactly is not truncated,
    # however large its true count is; it differences normally.
    for side, rep in (("before", before), ("after", after)):
        for t in rep.get("refined_types", []):
            capped[side].pop(t, None)
    excluded = set(capped["before"]) | set(capped["after"])
    error_types = {v["type"] for report in (before, after)
                   for v in report.get("violations", []) if v.get("severity") == "error"}
    evaluated = excluded & error_types
    evaluated = evaluated & PLACEMENT_ERRORS if placement else evaluated - NOT_ROUTING
    evaluated -= NEVER_EVALUATED_CAPPED
    predicate = placement_error if placement else routing_error
    cp = courtyard_pairs
    # Solder-mask bridges are counted per aperture pair, but KiCad unions
    # neighbouring apertures before checking the web, so one pair's count
    # depends on which other apertures a (split) run happened to include -
    # the multiplicity is segmentation noise, not a physical quantity, and
    # a covering merge cannot reproduce the full board's counts. When a
    # refinement supplied either side's bridge instances, difference them
    # by pair presence instead; unrefined comparisons keep the historical
    # multiplicity semantics. Courtyard overlaps among identical courtyards
    # are the same shape of problem one level deeper (the representative
    # attribution is unstable and KiCad's own count is not subset-stable:
    # 13 on the full board vs 12 merged, serial_gw), so refined courtyard
    # overlaps difference by pair presence too; the class is placement-only,
    # so the routing gate is unaffected.
    presence_types = {"solder_mask_bridge", "courtyards_overlap"} & (
        set(before.get("refined_types", [])) | set(after.get("refined_types", [])))

    def differenced(rep_after, rep_before, **kw):
        after_c = violations(rep_after, **kw)
        before_c = violations(rep_before, **kw)
        for counter in (after_c, before_c):
            for sig in list(counter):
                if sig[0] in presence_types:
                    counter[sig] = 1
        return after_c - before_c

    additions = differenced(after, before, predicate=predicate, courtyard_pairs=cp)
    all_additions = differenced(after, before, courtyard_pairs=cp)
    additions = Counter({key: n for key, n in additions.items() if key[0] not in excluded})
    all_additions = Counter({key: n for key, n in all_additions.items() if key[0] not in excluded})
    added = instance_counts(additions)
    return {"added_errors": added, "added_any": instance_counts(all_additions),
            "capped": capped, "capped_evaluated_types": sorted(evaluated),
            "capped_not_evaluated_types": sorted(excluded - evaluated),
            "error_gate": "unknown" if evaluated else "fail" if added else "pass"}


def clean(result, unconnected):
    return unconnected == 0 and result["error_gate"] == "pass"

# --- Untruncation: split-board refinement of capped types -----------------
# KiCad 10.0.x caps each DRC type's report (CAPS) and keeps the survivors in
# a bounded heap, so a capped type's listed instances are an arbitrary
# subset and differencing them is unsound. The gate types in
# REFINABLE_TYPES are pairwise or single-item checks, so their exact
# instances are recoverable: run
# DRC on copies of the board that keep only some groups of its splittable
# items (footprints, tracks, vias, zones), with the kept groups forming a
# covering design - every pair of groups is kept together in at least one
# run, so every item pair is judged in at least one run whose count for the
# type is below the cap. Merging the runs' instances (element-wise maximum
# multiplicity per judge signature) yields the type's exact instance set.
# Connectivity (unconnected_items) is global, not pairwise, and is never
# refined; it stays under its own connectivity_capped disclosure.
# Boards whose capped mass lives inside footprints - one dense connector,
# or a uniform field of small footprints - defeat item splits: a footprint
# is atomic there, so its internal instances ride along in every run that
# keeps it. For those, refine_report falls back to pad-level splits: every
# footprint stays on the board carrying only some subgroups of its pads,
# the routed items split by group as before, and the two group sets form
# one covering design, so every pad pair, pad-item pair and item pair is
# still judged together in at least one run.
SPLITTABLE_KINDS = frozenset({"footprint", "module", "segment", "arc", "via", "zone"})
SPLIT_LADDER = ((4, 2), (6, 2), (8, 2), (12, 2), (16, 2), (24, 2))


def refinement_targets(report):
    """Capped types the split refinement may un-truncate (allowlist only)."""
    done = set(report.get("refined_types", []))
    return sorted(t for t in capped_types(report)
                  if t in REFINABLE_TYPES and t not in done)


def unrefinable_capped(report):
    """Capped gate-evaluated types outside the refinement allowlist.

    Gate-evaluated follows added_errors' own definition (a placement
    type, or any type routing can add); invalid_outline is exempt by the
    construction argument at NEVER_EVALUATED_CAPPED. A non-empty result
    means the report cannot be made exact and must not be scored."""
    return sorted(t for t in capped_types(report)
                  if t not in REFINABLE_TYPES
                  and t not in NEVER_EVALUATED_CAPPED
                  and (t in PLACEMENT_ERRORS or t not in NOT_ROUTING))


def _top_level_elements(text):
    """(start, end, kind) of each depth-1 element of the (kicad_pcb ...) form.

    Quoted strings are tracked so parentheses inside text items do not
    unbalance the scan."""
    start = text.index("(kicad_pcb")
    i, n = start + len("(kicad_pcb"), len(text)
    depth, cur, in_str, esc = 1, None, False, False
    parts = []
    while i < n:
        ch = text[i]
        if in_str:
            if esc:
                esc = False
            elif ch == chr(92):
                esc = True
            elif ch == '"':
                in_str = False
        elif ch == '"':
            in_str = True
        elif ch == "(":
            if depth == 1:
                cur = i
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 1 and cur is not None:
                seg = text[cur:i + 1]
                m = re.match(r"\(\s*([a-z_]+)", seg)
                parts.append((cur, i + 1, m.group(1) if m else ""))
                cur = None
            if depth == 0:
                return parts, start, i + 1
        i += 1
    raise ValueError("unbalanced board text")


def _element_weight(seg, kind):
    """Cheap proxy for how many capped-type instances an element can carry:
    pads for footprints (mask bridges and pad-pair clearances live there),
    a flat weight for the routed items and zones."""
    if kind in ("footprint", "module"):
        return max(1, seg.count("(pad"))
    if kind == "zone":
        return 4
    return 2


def _group_assignments(parts, text, n_groups, kinds=SPLITTABLE_KINDS):
    """Deal splittable elements into n_groups balanced by weight.

    Hash grouping lets dense footprints cluster by chance into one group,
    and the covering design must run the two heaviest groups together -
    their combined intra-footprint instances alone can reach the cap.
    Dealing heaviest-first into the currently lightest group keeps every
    group's mass near the mean, so the heaviest pair stays near 2/n_groups
    of the board's total. Deterministic: order by (-weight, uuid)."""
    items = [(a, b, k) for a, b, k in parts if k in kinds]

    def keyf(e):
        a, b, k = e
        seg = text[a:b]
        m = re.search(r'\(uuid "([^"]+)"\)', seg)
        return (-_element_weight(seg, k), m.group(1) if m else seg[:128])

    totals = [0] * n_groups
    assign = {}
    for a, b, k in sorted(items, key=keyf):
        g = min(range(n_groups), key=lambda i: totals[i])
        assign[(a, b)] = g
        totals[g] += _element_weight(text[a:b], k)
    return assign


def split_board_text(text, keep, n_groups):
    """Board text keeping only the `keep` groups of splittable items.

    Every non-splittable element (setup, layers, graphics, text) is kept
    verbatim and in order, so the split board differs from the original
    only by the deleted items."""
    parts, start, end = _top_level_elements(text)
    assign = _group_assignments(parts, text, n_groups)
    head = text[:start + len("(kicad_pcb")]
    kept = []
    for a, b, kind in parts:
        if kind in SPLITTABLE_KINDS and assign[(a, b)] not in keep:
            continue
        kept.append(text[a:b])
    return head + chr(10) + chr(10).join(kept) + ")" + text[end:]


def _merge_types(reports, types, unit):
    """Exact instance list for `types` from covering split reports.

    Per run, instances are counted; across runs the multiplicity of each
    instance is the maximum over runs (an instance is reported by every
    run whose kept groups contain its items, always with its true
    multiplicity). Error instances key by judge signature; warning
    instances (never gated) key by their raw form."""
    err_total, err_examples = Counter(), {}
    warn_total, warn_examples = Counter(), {}
    for rep in reports:
        err_counts, warn_counts = Counter(), Counter()
        for v in rep.get("violations", []):
            if v["type"] not in types:
                continue
            if v.get("severity") == "error":
                single = {"coordinate_units": unit, "violations": [v],
                          "unconnected_items": []}
                for sig in violations(single):
                    err_counts[sig] += 1
                    err_examples.setdefault(sig, v)
            else:
                key = json.dumps(v, sort_keys=True)
                warn_counts[key] += 1
                warn_examples.setdefault(key, v)
        for sig, n in err_counts.items():
            err_total[sig] = max(err_total[sig], n)
        for key, n in warn_counts.items():
            warn_total[key] = max(warn_total[key], n)
    merged = []
    for sig, n in err_total.items():
        merged.extend([err_examples[sig]] * n)
    for key, n in warn_total.items():
        merged.extend([warn_examples[key]] * n)
    return merged



ROUTED_KINDS = frozenset({"segment", "arc", "via", "zone"})
PAD_LADDER = ((8, 4), (12, 6), (16, 8))


def _child_spans(seg):
    """(start, end, kind) of each depth-1 child form inside an element.

    Same scan discipline as _top_level_elements: quoted strings are tracked
    so parentheses inside text children do not unbalance the scan."""
    i, n = 0, len(seg)
    depth, cur, in_str, esc = 0, None, False, False
    parts = []
    while i < n:
        ch = seg[i]
        if in_str:
            if esc:
                esc = False
            elif ch == chr(92):
                esc = True
            elif ch == '"':
                in_str = False
        elif ch == '"':
            in_str = True
        elif ch == "(":
            if depth == 1:
                cur = i
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 1 and cur is not None:
                child = seg[cur:i + 1]
                m = re.match(r"\(\s*([a-z_]+)", child)
                parts.append((cur, i + 1, m.group(1) if m else ""))
                cur = None
            if depth == 0:
                break
        i += 1
    return parts


def _pad_subgroups(text, parts, n_sub):
    """Assign every footprint pad to one of n_sub subgroups.

    Balanced by count (every pad weighs 1) and deterministic: pads are
    dealt in sha1 order of their identity (uuid when present, else their
    own text), each to the currently lightest subgroup."""
    pads = []
    for pi, (a, b, kind) in enumerate(parts):
        if kind not in ("footprint", "module"):
            continue
        seg = text[a:b]
        for ci, (ca, cb, ckind) in enumerate(_child_spans(seg)):
            if ckind != "pad":
                continue
            cseg = seg[ca:cb]
            m = re.search(r'\(uuid "([^"]+)"\)', cseg)
            ident = m.group(1) if m else cseg[:128]
            pads.append((hashlib.sha1(ident.encode()).hexdigest(), pi, ci))
    totals = [0] * n_sub
    assign = {}
    for _, pi, ci in sorted(pads):
        g = min(range(n_sub), key=lambda i: totals[i])
        assign[(pi, ci)] = g
        totals[g] += 1
    return assign


def _pad_filtered(seg, part_idx, keep_pads, pad_assign):
    """Footprint text carrying only the kept subgroups' pads.

    Non-pad children (graphics, text, courtyard, properties) stay verbatim
    in every split: instances they take part in are judged wherever the
    run's pads and routed items put them in scope."""
    children = _child_spans(seg)
    cuts = [(ca, cb) for ci, (ca, cb, ckind) in enumerate(children)
            if ckind == "pad" and pad_assign.get((part_idx, ci)) not in keep_pads]
    if not cuts:
        return seg
    pieces, pos = [], 0
    for ca, cb in cuts:
        pieces.append(seg[pos:ca])
        pos = cb
    pieces.append(seg[pos:])
    return "".join(pieces)


def _pad_split_text(text, parts, bstart, bend, pad_assign, item_assign, keep):
    """Board text for one pad-covering run.

    `keep` holds ("p", subgroup) and ("i", group) ids. Footprints stay,
    pad-filtered to the kept subgroups; routed items stay only when their
    group is kept; everything else is verbatim."""
    keep_pads = {i for tag, i in keep if tag == "p"}
    keep_items = {g for tag, g in keep if tag == "i"}
    head = text[:bstart + len("(kicad_pcb")]
    kept = []
    for pi, (a, b, kind) in enumerate(parts):
        seg = text[a:b]
        if kind in ("footprint", "module"):
            kept.append(_pad_filtered(seg, pi, keep_pads, pad_assign))
        elif kind in ROUTED_KINDS:
            if item_assign[(a, b)] in keep_items:
                kept.append(seg)
        else:
            kept.append(seg)
    return head + chr(10) + chr(10).join(kept) + ")" + text[bend:]


def split_board_text_pads(text, keep, n_sub, n_groups):
    """One pad-covering split board (see _pad_split_text)."""
    parts, bstart, bend = _top_level_elements(text)
    pad_assign = _pad_subgroups(text, parts, n_sub)
    item_assign = _group_assignments(parts, text, n_groups, kinds=ROUTED_KINDS)
    return _pad_split_text(text, parts, bstart, bend, pad_assign, item_assign, keep)


def _refine_pads(text, targets, run_drc, workdir, unit):
    """Pad-level covering refinement; returns {type: merged violations}
    for the types it could harvest. A failed split run abandons the types
    still outstanding (the caller fails the whole refinement); types
    already harvested stay valid."""
    harvested = {}
    remaining = set(targets)
    workdir = pathlib.Path(workdir)
    workdir.mkdir(parents=True, exist_ok=True)
    parts, bstart, bend = _top_level_elements(text)
    for n_sub, n_groups in PAD_LADDER:
        pad_assign = _pad_subgroups(text, parts, n_sub)
        item_assign = _group_assignments(parts, text, n_groups, kinds=ROUTED_KINDS)
        groups = [("p", i) for i in range(n_sub)] + [("i", g) for g in range(n_groups)]
        runs = []
        failed = False
        for combo in itertools.combinations(groups, 2):
            name = "padsplit-%d-%d-%s.kicad_pcb" % (
                n_sub, n_groups, "-".join("%s%d" % c for c in combo))
            split_path = workdir / name
            split_path.write_text(_pad_split_text(text, parts, bstart, bend,
                                                  pad_assign, item_assign, set(combo)))
            rep = run_drc(split_path)
            if rep is None:
                failed = True
                break
            runs.append(rep)
        if failed:
            break
        for t in sorted(remaining):
            cap = CAPS.get(t, CAPS["default"])
            counts = [sum(1 for v in rep.get("violations", []) if v["type"] == t) for rep in runs]
            if all(c < cap for c in counts):
                harvested[t] = _merge_types(runs, {t}, unit)
                remaining.discard(t)
        if not remaining:
            break
    return harvested


def refine_report(board_path, report, run_drc, workdir, extra_exclude=frozenset(),
                  force_types=frozenset()):
    """Replace capped gate-relevant types in `report` with exact instances.

    This is the refinement module's whole interface (the AI Router gate
    reuses it): input is a board file plus its raw KiCad report, output
    is the refined report or None. run_drc(path) must return a raw KiCad
    report dict for the board at path, or None on failure. Each ladder
    rung runs a covering set of split boards; a type is harvested from
    the first rung whose every run reports that type below its cap
    (types are independent, so different types may harvest at different
    depths). force_types names allowlisted types to refine even though
    they are below their cap - the ground-truth control uses it to prove
    the merge reproduces the full-board instance set. Returns None if
    some type caps at every rung, if a split run fails, or if the report
    carries a capped gate-evaluated type outside the allowlist - the
    caller must treat None as a judge failure, never as a pass."""
    if unrefinable_capped(report):
        return None
    targets = [t for t in refinement_targets(report) if t not in extra_exclude]
    for t in sorted(force_types):
        if t in REFINABLE_TYPES and t not in extra_exclude and t not in targets:
            targets.append(t)
    targets.sort()
    if not targets:
        return report
    target_set = set(targets)
    text = pathlib.Path(board_path).read_text()
    unit = report.get("coordinate_units", "mm")
    workdir = pathlib.Path(workdir)
    workdir.mkdir(parents=True, exist_ok=True)
    harvested = {}
    remaining = set(target_set)
    pad_harvest = {}
    n_groups = 0
    for n_groups, keep_n in SPLIT_LADDER:
        runs = []
        for combo in itertools.combinations(range(n_groups), keep_n):
            split_path = workdir / ("split-%d-%s.kicad_pcb" % (n_groups, "-".join(map(str, combo))))
            split_path.write_text(split_board_text(text, set(combo), n_groups))
            rep = run_drc(split_path)
            if rep is None:
                return None
            runs.append(rep)
        for t in sorted(remaining):
            cap = CAPS.get(t, CAPS["default"])
            counts = [sum(1 for v in rep.get("violations", []) if v["type"] == t) for rep in runs]
            if all(c < cap for c in counts):
                harvested[t] = _merge_types(runs, {t}, unit)
                remaining.discard(t)
        if not remaining:
            break
    if remaining:
        pad_harvest = _refine_pads(text, remaining, run_drc, workdir, unit)
        harvested.update(pad_harvest)
        remaining -= set(pad_harvest)
    if remaining:
        return None
    out = dict(report)
    merged = []
    for t in targets:
        merged.extend(harvested[t])
    out["violations"] = [v for v in report.get("violations", [])
                          if v["type"] not in target_set] + merged
    out["refined_types"] = targets
    if pad_harvest:
        out["refined_pad_types"] = sorted(pad_harvest)
    out["refined_groups"] = n_groups
    return out
