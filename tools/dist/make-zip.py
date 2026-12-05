#!/usr/bin/env python3
"""Zips an install tree (zig build dist) with its folder at the top:

    python3 tools/dist/make-zip.py TREE OUT.zip

Entries are sorted and dated 1980-01-01, so the same tree gives the same
bytes; executables keep their mode for unzip on Linux."""
import os, stat, sys, zipfile

tree, out = sys.argv[1], sys.argv[2]
top = os.path.basename(os.path.normpath(tree))
files = []
for d, dirs, names in os.walk(tree):
    dirs.sort()
    for n in sorted(names):
        files.append(os.path.join(d, n))
tmp = out + ".part"
with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for f in files:
        rel = os.path.relpath(f, tree).replace(os.sep, "/")
        info = zipfile.ZipInfo(f"{top}/{rel}", (1980, 1, 1, 0, 0, 0))
        mode = 0o755 if os.stat(f).st_mode & stat.S_IXUSR else 0o644
        info.external_attr = (stat.S_IFREG | mode) << 16
        info.compress_type = zipfile.ZIP_DEFLATED
        with open(f, "rb") as src:
            z.writestr(info, src.read(), compresslevel=9)
os.replace(tmp, out)
print(f"wrote {out} ({os.path.getsize(out) / 1e6:.1f} MB, {len(files)} files)")
