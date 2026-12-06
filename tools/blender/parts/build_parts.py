# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes the proof parts' sources, assets/character/parts/<id>/part.kpart
and <id>.glb, from the base's guide:

    klyto-charbase --base DIR --emit-part-guide guide.json
    blender -b --factory-startup --python-exit-code 1 \\
        --python tools/blender/parts/build_parts.py -- guide.json assets/character/parts [ID ...]

(Blender's paths are its own: from WSL, pass them through wslpath -w.)
Without ids it writes all four: ears_pointed, horns, tail and goat_legs,
one script each beside this one. The geometry is made with bmesh from the
base's ring loops and joints, never sculpted, so regenerating after the
base changes gives parts that fit it again. `zig build charbase` never
runs Blender: it compiles the committed sources (apps/charbase,
engine/character/build/part_compile.c)."""
import importlib
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import partlib  # noqa: E402

PARTS = ["ears_pointed", "horns", "tail", "goat_legs"]

args = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
if len(args) < 2:
    sys.exit("usage: blender -b --python build_parts.py -- guide.json OUT_DIR [ID ...]")
guide = partlib.Guide(args[0])
for pid in args[2:] or PARTS:
    if pid not in PARTS:
        sys.exit("unknown part %s" % pid)
    out = os.path.join(args[1], pid)
    os.makedirs(out, exist_ok=True)
    nv, nt = importlib.import_module(pid).build(guide, out)
    print("part %s: %d vertices, %d triangles -> %s" % (pid, nv, nt, out))
