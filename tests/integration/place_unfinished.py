#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 SiliconBrane Inc.
#
# This file is part of TraceMaker (SiliconBrane fork).
"""A placement from scratch with a part that fits nowhere is not finished: exit code 2, "legal" false and the part named, in every mode.

  place_unfinished.py TRACEMAKER-PLACE WORKDIR
"""
import json
import pathlib
import subprocess
import sys


def board(parts):
    fps = "".join(f"""  (footprint "T:P" (layer "F.Cu") (at {40 + 12 * i} 5) (property "Reference" "U{i + 1}")
    (fp_rect (start -4 -4) (end 4 4) (stroke (width 0.05) (type solid)) (layer "F.CrtYd"))
    (pad "1" smd rect (at -2.6 0) (size 2.6 7.8) (layers "F.Cu") (net {2 * i + 2} "L{i}"))
    (pad "2" smd rect (at 2.6 0) (size 2.6 7.8) (layers "F.Cu") (net {2 * i + 3} "R{i}"))
    (pad "3" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "A")))
""" for i in range(parts))
    nets = "".join(f' (net {2 * i + 2} "L{i}") (net {2 * i + 3} "R{i}")' for i in range(parts))  # own nets: pads of one net may overlap
    return f"""(kicad_pcb (version 20240108) (generator "pcbnew")
  (general (thickness 1.6))
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user) (47 "F.CrtYd" user))
  (setup (pad_to_mask_clearance 0))
  (net 0 "") (net 1 "A"){nets}
{fps}  (gr_rect (start 0 0) (end 20 10) (stroke (width 0.1) (type default)) (fill none) (layer "Edge.Cuts"))
)
"""


def main() -> int:
    place, work = pathlib.Path(sys.argv[1]).resolve(), pathlib.Path(sys.argv[2])
    work.mkdir(parents=True, exist_ok=True)
    bad = []
    for parts, want in ((2, 0), (4, 2)):  # two parts of 8 x 8 mm fit on 20 x 10 mm, four do not, not even by their copper
        src = work / f"in{parts}.kicad_pcb"
        src.write_text(board(parts))
        for mode, extra in (("full", []), ("full", ["--no-fallback"]), ("routable", ["--route-check", "20000", "--rounds", "1"]), ("auto", ["--route-check", "20000"])):
            tag = f"{parts}-{mode}{len(extra)}"
            js = work / f"{tag}.json"
            js.unlink(missing_ok=True)
            p = subprocess.run([str(place), str(src), "-o", str(work / f"{tag}.kicad_pcb"), "--mode", mode, "--scratch", "--threads", "2", "--seed", "1",
                                "--effort", "0.2", "--component-rules", "off", "--json", str(js), *extra], capture_output=True, text=True, timeout=100)
            r = json.loads(js.read_text()) if js.exists() else {}
            good = p.returncode == want and r.get("legal") is (want == 0)
            if mode == "full" and want:
                good = good and len(r.get("unplaced", [])) >= 1
            print(f"{'ok ' if good else 'BAD'} {parts} parts, {mode} {extra}: exit {p.returncode} (want {want}), legal {r.get('legal')}, unplaced {r.get('unplaced')}")
            if not good:
                bad.append(tag)
                print(p.stdout[-600:], p.stderr[-300:])
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
