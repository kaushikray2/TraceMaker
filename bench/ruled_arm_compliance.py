#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Rule-compliance measurement for the ruled-board judge A/B (issue #67, Trap B).

For every board in a fixtures dir and every bench run dir given, measures the routed
output board against the board's own length/delay/skew rules with two judges:

  * the engine's own DRC (`tracemaker drc`), whose violation text names the net, and
  * KiCad 10.0.6 DRC (scripts/kicad-cli, bench/drc_judge.py's JUDGE_FLAGS),

first with the fixture's real rules (the compliance verdict), then with probe rules
derived from them -- each rule's condition kept, its constraint replaced by a bound
no net can meet -- so the engine reports every ruled net's actual length/delay and
every skew group's per-net skew. A second probe (one unconditional length rule)
reports every net's length in mm. Nothing is routed or modified; probe copies live
under --workdir.

  bench/ruled_arm_compliance.py --fixtures DIR --run NAME=DIR [--run NAME=DIR ...]
      --tm BINARY --workdir DIR --out OUT.json
"""
import argparse, json, re, shutil, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KICAD = ROOT / "scripts" / "kicad-cli"
JUDGE_FLAGS = ["--format", "json", "--severity-all", "--all-track-errors"]
N = r"([-0-9.e+]+)"
ENG_LEN = re.compile(r"\((\S+) (min|max) length " + N + r" (ps|mm); actual " + N + r" (ps|mm)\) \[(.*)\]$")
ENG_SKEW = re.compile(r"\((\S+) max skew " + N + r" (ps|mm); actual " + N + r" (ps|mm); target net length " + N + r" (ps|mm) \(from (.*)\); actual " + N + r" (ps|mm)\) \[(.*)\]$")
KC_LEN = re.compile(r"rule '([^']+)' (min|max) length " + N + r" (ps|mm); actual " + N + r" (ps|mm)")
KC_SKEW = re.compile(r"rule '([^']+)' max skew " + N + r" (ps|mm); actual " + N + r" (ps|mm); target net length " + N + r" (ps|mm) \(from (.*)\); actual " + N + r" (ps|mm)")


def parse_dru(text):
    """[(name, condition|None, [(kind, {bound: (value, unit)}, within_diff_pairs)])]"""
    rules = []
    for m in re.finditer(r'\(rule\s+"([^"]+)"', text):
        depth, j = 0, m.start()
        while j < len(text):
            if text[j] == "(": depth += 1
            elif text[j] == ")":
                depth -= 1
                if depth == 0: break
            j += 1
        block = text[m.start():j + 1]
        cm = re.search(r'\(condition\s+"((?:[^"\\]|\\.)*)"\)', block)
        cons = []
        for km in re.finditer(r"\(constraint\s+(length|skew)", block):
            depth, k = 0, km.start()
            while k < len(block):
                if block[k] == "(": depth += 1
                elif block[k] == ")":
                    depth -= 1
                    if depth == 0: break
                k += 1
            cblock = block[km.start():k + 1]
            bounds = {b: (float(v), u) for b, v, u in re.findall(r"\((min|max|opt)\s+([0-9.]+)(ps|mm)\)", cblock)}
            cons.append((km.group(1), bounds, "within_diff_pairs" in cblock))
        rules.append((m.group(1), cm.group(1) if cm else None, cons))
    return rules


def probe_dru(rules):
    lines = ["(version 1)"]
    for name, cond, cons in rules:
        for kind, bounds, wdp in cons:
            unit = (bounds.get("max") or bounds.get("min"))[1]
            if kind == "length":
                c = f"(constraint length (max 0.001{unit}))"
            else:
                c = f"(constraint skew (max 0.001{unit})" + (" (within_diff_pairs)" if wdp else "") + ")"
            lines.append(f'(rule "{name}"')
            if cond: lines.append(f'\t(condition "{cond}")')
            lines.append(f"\t{c})")
    return "\n".join(lines) + "\n"


def run_engine(tm, pcb, out):
    subprocess.run([str(tm), "drc", str(pcb), "--json", str(out)], cwd=pcb.parent, capture_output=True)
    return json.loads(out.read_text()) if out.exists() else {"violations": []}


def run_kicad(pcb):
    out = pcb.parent / (pcb.stem + ".ruled-drc.json")
    subprocess.run([str(KICAD), "pcb", "drc", *JUDGE_FLAGS, "-o", out.name, pcb.name], cwd=pcb.parent, capture_output=True)
    data = json.loads(out.read_text()) if out.exists() else {"violations": []}
    out.unlink(missing_ok=True)
    return data


def eng_parse(report):
    length, skew = [], []
    for v in report.get("violations", []):
        d = v.get("description", "")
        if v["type"] == "length_out_of_range":
            m = ENG_LEN.search(d)
            if m: length.append({"rule": m.group(1), "kind": m.group(2), "bound": float(m.group(3)), "unit": m.group(4), "actual": float(m.group(5)), "net": m.group(7)})
        elif v["type"] == "skew_out_of_range":
            m = ENG_SKEW.search(d)
            if m: skew.append({"rule": m.group(1), "max": float(m.group(2)), "unit": m.group(3), "actual": float(m.group(4)), "target_net": m.group(8), "target_value": float(m.group(6)), "net": m.group(11)})
    return {"length": length, "skew": skew}


def kc_parse(report):
    length, skew = [], []
    for v in report.get("violations", []):
        d = v.get("description", "")
        nets = [x.group(1) for x in (re.search(r"\[([^\]]+)\]", i.get("description", "")) for i in v.get("items", [])) if x]
        if v["type"] == "length_out_of_range":
            m = KC_LEN.search(d)
            if m: length.append({"rule": m.group(1), "kind": m.group(2), "bound": float(m.group(3)), "unit": m.group(4), "actual": float(m.group(5)), "net": nets[0] if nets else None})
        elif v["type"] == "skew_out_of_range":
            m = KC_SKEW.search(d)
            if m: skew.append({"rule": m.group(1), "max": float(m.group(2)), "unit": m.group(3), "actual": float(m.group(4)), "target_net": m.group(8), "target_value": float(m.group(6)), "net": nets[0] if nets else None})
    return {"length": length, "skew": skew}


def declared_ruled_nets(fixture, rules):
    """Nets the fixture declares under the ruled classes/names (pro netclass assignments)."""
    pro = fixture / "unrouted.kicad_pro"
    out = set()
    if not pro.exists(): return out
    data = json.loads(pro.read_text())
    assign = (data.get("net_settings") or {}).get("netclass_assignments") or {}
    classes, names = set(), set()
    for _, cond, _ in rules:
        if not cond: continue
        for c in re.findall(r"hasNetclass\('([^']+)'\)", cond): classes.add(c)
        for c in re.findall(r"NetClass == '([^']+)'", cond): classes.add(c)
        for n in re.findall(r"NetName == '([^']+)'", cond): names.add(n)
    for net, cls in assign.items():
        if any(c in classes for c in cls): out.add(net)
    return out | names


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--fixtures", required=True)
    ap.add_argument("--run", action="append", required=True, help="NAME=bench/results/<run> (repeatable)")
    ap.add_argument("--tm", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    fixtures = Path(a.fixtures)
    workdir = Path(a.workdir)
    workdir.mkdir(parents=True, exist_ok=True)
    runs = [tuple(r.split("=", 1)) for r in a.run]
    boards = sorted(d.name for d in fixtures.iterdir() if (d / "unrouted.kicad_pcb").exists())
    result = {"boards": {}, "runs": {}}
    parsed = {}
    for board in boards:
        dru = (fixtures / board / "unrouted.kicad_dru").read_text()
        rules = parse_dru(dru)
        parsed[board] = rules
        result["boards"][board] = {"rules": [{"name": n, "condition": c, "constraints": [{"kind": k, "bounds": {b: list(v) for b, v in bd.items()}, "within_diff_pairs": w} for k, bd, w in cons]} for n, c, cons in rules],
                                   "declared_ruled_nets": sorted(declared_ruled_nets(fixtures / board, rules))}
    for run_name, run_dir in runs:
        run_dir = Path(run_dir).resolve()
        rows = {}
        jl = run_dir / "boards.jsonl"
        if jl.exists():
            for line in jl.read_text().splitlines():
                if line.strip():
                    r = json.loads(line); rows[r["board"]] = r
        result["runs"][run_name] = {}
        for board in boards:
            out_pcb = run_dir / "boards" / f"{board}.kicad_pcb"
            entry = {"route_row": {k: rows.get(board, {}).get(k) for k in ("routed", "connections", "vias", "tracks", "wall_s", "exit", "added_errors", "error_gate", "clean")}}
            rj_path = Path(str(out_pcb) + ".route.json")
            if rj_path.exists():
                rj = json.loads(rj_path.read_text())
                cu = (rj.get("work_all_variants") or {}).get("cleanup") or {}
                entry["route_summary"] = {"routed": rj.get("routed"), "open": rj.get("open"), "vias": rj.get("vias"),
                                          "deterministic": rj.get("deterministic"), "time_limited": rj.get("time_limited"), "kb_used": rj.get("kb_used"),
                                          "cleanup_searches": cu.get("searches"), "cleanup_commits": cu.get("commits")}
            if not out_pcb.exists():
                entry["missing"] = True
                result["runs"][run_name][board] = entry
                continue
            entry["real"] = {"engine": eng_parse(run_engine(a.tm, out_pcb, workdir / f"{run_name}-{board}-real.json")),
                             "kicad": kc_parse(run_kicad(out_pcb))}
            values, skews = {}, {}
            for tag, dru_text in (("values", probe_dru(parsed[board])),
                                  ("mm", "(version 1)\n(rule \"all_lengths\"\n\t(constraint length (max 0.001mm)))\n")):
                pd = workdir / run_name / board / tag
                pd.mkdir(parents=True, exist_ok=True)
                pcb = pd / out_pcb.name
                shutil.copy(out_pcb, pcb)
                pro = out_pcb.with_suffix(".kicad_pro")
                if pro.exists(): shutil.copy(pro, pd / pro.name)
                (pd / (out_pcb.stem + ".kicad_dru")).write_text(dru_text)
                got = eng_parse(run_engine(a.tm, pcb, pd / "eng.json"))
                for v in got["length"]:
                    values.setdefault(v["net"], {})[v["unit"]] = v["actual"]
                for v in got["skew"]:
                    g = skews.setdefault(v["rule"], {"unit": v["unit"], "target_net": v["target_net"], "target_value": v["target_value"], "nets": {}})
                    g["nets"][v["net"]] = v["actual"]
            entry["values"], entry["skews"] = values, skews
            result["runs"][run_name][board] = entry
            print(f"{run_name} {board}: real engine L{len(entry['real']['engine']['length'])}/S{len(entry['real']['engine']['skew'])} "
                  f"kicad L{len(entry['real']['kicad']['length'])}/S{len(entry['real']['kicad']['skew'])} values={len(values)} nets", flush=True)
    Path(a.out).write_text(json.dumps(result, indent=1))
    print("wrote", a.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
