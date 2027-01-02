#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Pin swaps, copied channels, stubs and their schematics on small boards, each a case that once went wrong (doc 05 §90).

  swaps_and_copies.py <tracemaker> <work dir> [case ...]

  swap       a resistor whose pad has a track running through it keeps its nets; with the track away it is flipped.
  finish     --finish --swap-report names the swap the written board has, although a later step of the ladder made none.
  channels   --replicate-channels copies to a channel on the same side only, to open nets only, and not to nets of --skip-net.
  stubs      --centerline-stubs with --route-open-only, whose repair lifts copper of the input, ends with a sound board.
  dimension  a track goes round a dimension drawn on a copper layer.
  schematic  backannotate changes what it can change safely and refuses the rest with exit code 3, files untouched.
  input      build refuses the folder of its input; values that are no numbers, or none a board can have, are refused.
"""
import json
import pathlib
import re
import shutil
import subprocess
import sys

NETS = ["", "A1", "A2", "B1", "B2", "GND"]
HEAD = """(kicad_pcb (version 20240108) (generator "pcbnew")
  (general (thickness 1.6))
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (37 "F.SilkS" user) (36 "B.SilkS" user) (39 "F.Mask" user) (38 "B.Mask" user) (44 "Edge.Cuts" user))
  (setup (pad_to_mask_clearance 0))
""" + "".join(f'  (net {i} "{n}")\n' for i, n in enumerate(NETS)) + """  (gr_rect (start 0 0) (end 60 40) (stroke (width 0.1) (type solid)) (fill none) (layer "Edge.Cuts"))
"""
TM, WORK = sys.argv[1], pathlib.Path(sys.argv[2])


def check(ok, msg):
    if not ok:
        raise SystemExit(f"FAIL: {msg}")


def part(lib, ref, x, y, pads, side="F", size="1 1"):
    return (f'  (footprint "L:{lib}" (layer "{side}.Cu") (at {x} {y}) (property "Reference" "{ref}" (at 0 -3 0) (layer "{side}.SilkS"))\n'
            + "".join(f'    (pad "{n}" smd rect (at {px} {py}) (size {size}) (layers "{side}.Cu" "{side}.Mask") (net {net} "{NETS[net]}"))\n'
                      for n, px, py, net in pads) + "  )\n")


def seg(x1, y1, x2, y2, net, width=0.25):
    return f'  (segment (start {x1} {y1}) (end {x2} {y2}) (width {width}) (layer "F.Cu") (net {net}))\n'


def keepout(pts, what):
    return (f'  (zone (net 0) (net_name "") (layers "F.Cu" "B.Cu") (uuid "00000000-0000-0000-0000-000000000010") (hatch edge 0.5) (keepout {what})\n'
            f'    (polygon (pts {pts})))\n')


def run(*args):
    return subprocess.run([TM, *map(str, args)], capture_output=True, text=True, timeout=300, stdin=subprocess.DEVNULL)


def route(name, board, *extra):
    src, out, js = WORK / f"{name}.in.kicad_pcb", WORK / f"{name}.kicad_pcb", WORK / f"{name}.json"
    src.write_text(board)
    p = run("route", src, "-o", out, "--json", js, "--no-kb", "--no-gpu", "--work", "300000", "--threads", "2", *extra)
    check(p.returncode in (0, 3) and out.exists(), f"{name}: exit {p.returncode}\n{p.stdout[-800:]}{p.stderr[-800:]}")
    return json.loads(js.read_text()), out


def drc(pcb):
    """(errors other than open connections, open connections) of the board by the engine's own check."""
    js = pcb.with_suffix(".drc.json")
    run("drc", pcb, "--json", js)
    j = json.loads(js.read_text())
    bad = [v["type"] for v in j["violations"] if v.get("severity") == "error" and v["type"] != "unconnected_items"]
    opens = len(j.get("unconnected_items", [])) + sum(v["type"] == "unconnected_items" for v in j["violations"])
    return bad, opens


def nets_of(pcb, ref):
    text = pcb.read_text()
    at = text.index(f'"{ref}"')
    return re.findall(r'\(net (?:\d+ )?"(\w+)"\)', text[at:text.find("(footprint", at) if "(footprint" in text[at:] else None])[:2]


def segments(pcb):
    got = {n: 0 for n in NETS[1:]}
    for b in pcb.read_text().split("(segment")[1:]:
        m = re.search(r'\(net (?:(\d+)|"(\w+)")\)', b)
        got[NETS[int(m[1])] if m[1] else m[2]] += 1
    return got


def swap():
    # J1 (A1) and J3 (A2) lie on the far sides of R1: flipping it uncrosses them. The track of A1 runs on through R1's pad 1.
    body = HEAD + part("R", "R1", 20, 20, [("1", -1, 0, 1), ("2", 1, 0, 2)]) + part("J", "J1", 30, 18, [("1", 0, 0, 1)]) + part("J", "J3", 10, 22, [("1", 0, 0, 2)])
    _, free = route("swap-free", body + ")\n", "--auto-swap-passives")
    check(nets_of(free, "R1") == ["A2", "A1"], f"swap: R1 is not flipped: {nets_of(free, 'R1')}")
    _, held = route("swap-held", body + seg(19, 12, 19, 28, 1) + ")\n", "--auto-swap-passives")
    check(nets_of(held, "R1") == ["A1", "A2"], f"swap: R1 is flipped under its track: {nets_of(held, 'R1')}")
    check(drc(held) == ([], 0), f"swap: {drc(held)}")


def finish():
    # GND cannot be joined (W1 stands in a ring no copper may cross), so the ladder goes on after the rung that swapped.
    ring = "(xy 5 5) (xy 11 5) (xy 11 11) (xy 5 11) (xy 5 5) (xy 6 6) (xy 6 10) (xy 10 10) (xy 10 6) (xy 6 6)"
    body = (HEAD + part("R", "R1", 20, 20, [("1", -1, 0, 1), ("2", 1, 0, 2)]) + part("J", "J1", 30, 18, [("1", 0, 0, 1)]) + part("J", "J3", 10, 22, [("1", 0, 0, 2)])
            + part("W", "W1", 8, 8, [("1", 0, 0, 5)]) + part("W", "W2", 35, 35, [("1", 0, 0, 5)])
            + keepout(ring, "(tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour allowed) (footprints allowed)"))
    report = WORK / "finish.swaps.json"
    report.unlink(missing_ok=True)
    js, out = route("finish", body + ")\n", "--finish", "--auto-swap-passives", "--swap-report", report)
    check(len(js["finish"]["rungs"]) > 1, "finish: one rung only, the case needs two")
    swaps = json.loads(report.read_text())["swaps"]
    check(nets_of(out, "R1") == ["A2", "A1"] and len(swaps) == 1, f"finish: board {nets_of(out, 'R1')}, report {swaps}")
    check(js["pin_swaps"]["swaps"] == swaps, "finish: the summary and the report differ")


def channels():
    def channel(x, a, b, i, side="F"):
        return (part("U", f"U{i}", x, 10, [("1", -2, 0, a), ("2", 2, 0, b), ("3", 0, 2, 5)], side)
                + part("R", f"R{i}", x, 18, [("1", -2, 0, a), ("2", 2, 0, 5)], side) + part("R", f"C{i}", x + 8, 10, [("1", -2, 0, b), ("2", 2, 0, 5)], side))
    head = HEAD + part("J", "J1", 30, 35, [(str(k), -18 + 4 * k, 0, 5) for k in range(10)])
    both = head + channel(12, 1, 2, 1) + channel(38, 3, 4, 2)
    _, out = route("channels", both + ")\n", "--replicate-channels")
    check(drc(out) == ([], 0), f"channels: {drc(out)}")
    _, out = route("channels-back", head + channel(12, 1, 2, 1) + channel(38, 3, 4, 2, "B") + ")\n", "--replicate-channels")
    check(drc(out) == ([], 0), f"channels: the second one on the back: {drc(out)}")
    mine = seg(36, 10, 33, 10, 3) + seg(33, 10, 33, 18, 3) + seg(33, 18, 36, 18, 3) + seg(40, 10, 40, 7, 4) + seg(40, 7, 44, 7, 4) + seg(44, 7, 44, 10, 4)
    _, out = route("channels-routed", both + mine + ")\n", "--route-open-only", "--replicate-channels")
    got = segments(out)
    check((got["B1"], got["B2"]) == (3, 3) and drc(out) == ([], 0), f"channels: copied onto routed nets: {got} {drc(out)}")
    for skip in ("A1", "B1"):
        _, out = route(f"channels-skip-{skip}", both + ")\n", "--replicate-channels", "--skip-net", skip)
        got = segments(out)
        check(got[skip] == 0 and got["A2"] and got["B2"], f"channels: --skip-net {skip}: {got}")


def stubs():
    # J1 is walled in by a track of A2 (no via may be set): the repair lifts it,
    # and with it the stubs that the fine pitch of U1, beside J2, asks for: copper of the run, not of the input.
    ring = [(13, 9.5), (13, 7.5), (17, 7.5), (17, 12.5), (13, 12.5), (13, 10.5)]
    body = HEAD + part("J", "J1", 15, 10, [("1", 0, 0, 1)], size="0.6 0.6") + part("J", "J2", 22, 10, [("1", 0, 0, 1)], size="0.6 0.6")
    body += part("K", "K1", 13, 9.55, [("1", 0, 0, 2)], size="0.8 0.6") + part("K", "K2", 13, 10.45, [("1", 0, 0, 2)], size="0.8 0.6")
    body += part("U", "U1", 20, 10.5, [("1", -0.405, 1, 3), ("2", 0, 1, 4), ("3", 0.405, 1, 5)], size="0.2 0.8")
    body += part("J", "J5", 20, 20, [("1", -3, 0, 3), ("2", 0, 0, 4), ("3", 3, 0, 5)])
    body += keepout("(xy 1 1) (xy 30 1) (xy 30 39) (xy 1 39)", "(tracks allowed) (vias not_allowed) (pads allowed) (copperpour allowed) (footprints allowed)")
    body += "".join(seg(*a, *b, 2, 0.2) for a, b in zip(ring, ring[1:]))
    js, out = route("stubs", body + ")\n", "--centerline-stubs", "--route-open-only", "--variants", "1")
    check(js["repair"]["lifted_tracks"], "stubs: the repair lifted nothing, the case needs it")
    check(drc(out) == ([], 0), f"stubs: {drc(out)}")
    _, out = route("stubs-skip", body + ")\n", "--centerline-stubs", "--route-open-only", "--variants", "1", "--skip-net", "B2")
    check(segments(out)["B2"] == 0, f"stubs: drawn on a net of --skip-net: {segments(out)}")


def dimension():
    body = HEAD + part("J", "J1", 10, 20, [("1", 0, 0, 1)]) + part("J", "J2", 30, 20, [("1", 0, 0, 1)])
    body += """  (dimension (type aligned) (layer "F.Cu") (uuid "00000000-0000-0000-0000-0000000000aa") (pts (xy 20 4) (xy 20 36)) (height 0)
    (format (prefix "") (suffix "") (units 3) (units_format 1) (precision 4))
    (style (thickness 0.2) (arrow_length 1.27) (text_position_mode 0) (arrow_direction outward) (extension_height 0.58642) (extension_offset 0) (keep_text_aligned yes))
    (gr_text "32 mm" (at 18.5 20 90) (layer "F.Cu") (uuid "00000000-0000-0000-0000-0000000000ab") (effects (font (size 1 1) (thickness 0.15)))))
"""
    js, out = route("dimension", body + ")\n")
    check(js["routed"] == 1, "dimension: not routed")
    for b in out.read_text().split("(segment")[1:]:
        if '"F.Cu"' not in b[:300]:
            continue
        (x1, y1), (x2, y2) = [tuple(map(float, m)) for m in re.findall(r"\((?:start|end) ([\d.]+) ([\d.]+)\)", b)[:2]]
        check(min(x1, x2) > 20.1 or max(x1, x2) < 19.9 or max(y1, y2) < 4 or min(y1, y2) > 36, f"dimension: a track crosses it: {x1},{y1} {x2},{y2}")


SYMBOLS = """  (lib_symbols
    (symbol "T:U" (symbol "U_1_1" (pin input line (at -5 0 0) (length 2) (name "A") (number "1")) (pin input line (at -5 -10 0) (length 2) (name "B") (number "2")))
      (symbol "U_2_1" (pin input line (at -5 0 0) (length 2) (name "C") (number "3")) (pin input line (at -5 -10 0) (length 2) (name "D") (number "4"))))
    (symbol "T:P" (power) (symbol "P_1_1" (pin power_in line (at 0 0 0) (length 0) (name "P") (number "1")))))
"""


def symbol(lib, ref, x, y, unit=1, uses=("/r",)):
    return (f'  (symbol (lib_id "T:{lib}") (at {x} {y} 0) (unit {unit}) (property "Reference" "{ref}" (at {x} {y} 0))\n    (instances (project "t" '
            + " ".join(f'(path "{u}" (reference "{ref if u == uses[-1] else ref + "x"}") (unit {unit}))' for u in uses) + ")))\n")


def label(text, x, y, kind="label"):
    return f'  ({kind} "{text}" (at {x} {y} 0))\n'


def wire(x1, y1, x2, y2):
    return f"  (wire (pts (xy {x1} {y1}) (xy {x2} {y2})))\n"


def schematic():
    # U1 at 50,50: pin 1 at 45,50 and pin 2 at 45,60; pins 3 and 4 belong to unit 2.
    plain = symbol("U", "U1", 50, 50) + label("A", 45, 50) + wire(45, 60, 40, 60) + label("B", 40, 60)
    sheet = '  (sheet (at 30 45) (size 10 10) (property "Sheetfile" "sub.kicad_sch" (at 0 0 0)) (pin "IN" input (at 40 60 0)))\n'
    cases = [  # name, sheet, pins, changed
        ("plain", plain, "12", True),
        ("label on the wire", symbol("U", "U1", 50, 50) + label("A", 45, 50) + wire(45, 60, 40, 60) + label("B", 42, 60), "12", True),
        ("unit 2 elsewhere", plain + symbol("U", "U1", 50, 90, 2) + label("C", 45, 90) + label("D", 45, 100), "34", True),
        ("sheet pin", plain + sheet, "12", False),
        ("other kind of label", symbol("U", "U1", 50, 50) + label("A", 45, 50) + label("B", 45, 60, "global_label"), "12", False),
        ("power symbol on the pin", plain + symbol("P", "#PWR1", 45, 50), "12", False),
        ("another pin on the wire", plain + symbol("U", "U2", 47, 60), "12", False),
        ("branch at a junction", plain + "  (junction (at 42 60))\n" + wire(42, 60, 42, 70) + symbol("P", "#PWR1", 42, 70), "12", False),
        ("bus entry", plain + "  (bus_entry (at 40 60) (size -2.54 2.54))\n", "12", False),
        ("two labels", plain + label("B2", 41, 60), "12", False),
        ("sheet used twice", plain, "12", False),
    ]
    for k, (name, body, pins, changed) in enumerate(cases):
        if name == "sheet used twice":
            body = body.replace(symbol("U", "U1", 50, 50), symbol("U", "U1", 50, 50, 1, ("/r/a", "/r/b")))
        sch, rep = WORK / f"s{k}.kicad_sch", WORK / f"s{k}.json"
        text = f"(kicad_sch (version 20250114) (generator \"eeschema\")\n{SYMBOLS}{body})\n"
        sch.write_text(text)
        rep.write_text(json.dumps({"swaps": [{"footprint": "U1", "pad_a": pins[0], "pad_b": pins[1]}]}))
        p = run("backannotate", rep, sch)
        want = text
        if changed:
            a, b = ("C", "D") if pins == "34" else ("A", "B")
            want = text.replace(f'(label "{a}"', "(label @").replace(f'(label "{b}"', f'(label "{a}"').replace("(label @", f'(label "{b}"')
        check((p.returncode, sch.read_text()) == (0 if changed else 3, want), f"schematic: {name}: exit {p.returncode}, {p.stdout}{p.stderr}")
    check(not list(WORK.glob("*.tm-new")), "schematic: a temporary file is left")


def inputs():
    board = HEAD + part("J", "J1", 10, 20, [("1", 0, 0, 1)]) + part("J", "J2", 30, 20, [("1", 0, 0, 1)]) + ")\n"
    home = WORK / "home"
    home.mkdir()
    pcb = home / "b.kicad_pcb"
    pcb.write_text(board)
    p = run("build", pcb, "-o", home, "--no-drc")
    check(p.returncode == 1 and pcb.read_text() == board and len(list(home.iterdir())) == 1, f"input: build into its own folder: exit {p.returncode}")
    out = WORK / "n.kicad_pcb"
    for bad in (["--route-guide", "A1:1,1;nan,3"], ["--route-guide", "A1:1,1;1e30,3"], ["--max-neck-mm", "nan"]):
        p = run("route", pcb, "-o", out, "--work", "1000", *bad)
        check(p.returncode in (1, 2, 105, 106) and not out.exists(), f"input: {bad}: exit {p.returncode}")
    for bad in ("30,x", "30xq", "nanx20", "1e30x20", "30x20x"):
        p = run("build", pcb, "-o", WORK / "built", "--outline", bad)
        check(0 < p.returncode < 128 and not (WORK / "built").exists(), f"input: --outline {bad}: exit {p.returncode}")


def main():
    if WORK.exists():
        shutil.rmtree(WORK)
    WORK.mkdir(parents=True)
    for case in (swap, finish, channels, stubs, dimension, schematic, inputs):
        if sys.argv[3:] and case.__name__ not in sys.argv[3:]:
            continue
        case()
        print("ok:", case.__name__)
    return 0


if __name__ == "__main__":
    sys.exit(main())
