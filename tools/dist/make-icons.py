#!/usr/bin/env python3
"""Renders the Klytotech icon (the klytotech.dev favicon's anvil and spark
on a dark rounded square) into tools/dist/icons/: klytotech.svg, PNGs and a
Windows .ico. Needs Pillow. The outputs are committed; run this again only
when the design changes.

    python3 tools/dist/make-icons.py
"""
import io, os, re, struct
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "icons")

BG = "#1d1a24"
ANVIL = ("M4 11h20c0 3 2 4 5 4v2c-4 0-6 1-7 3h-3l1 5h5v3H7v-3h5l1-5H10c-2-3-5-4-6-9z", "#f4d58a")
SPARK = ("M19 3l.9 2.6L22.5 6l-2.6.9L19 9.5l-.9-2.6L15.5 6l2.6-.4z", "#ff8a4c")

SVG = f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32">
<rect x="0" y="0" width="32" height="32" rx="6" fill="{BG}"/>
<g transform="translate(16 16) scale(0.8) translate(-16 -16)">
<path d="{ANVIL[0]}" fill="{ANVIL[1]}"/>
<path d="{SPARK[0]}" fill="{SPARK[1]}"/>
</g>
</svg>
"""

def path_points(d):
    """Polygon of an SVG path with M/L/H/V/C/Z (absolute and relative)."""
    toks = re.findall(r"[MLHVCZmlhvcz]|-?\d*\.?\d+", d)
    pts, x, y, i, cmd = [], 0.0, 0.0, 0, None
    def num():
        nonlocal i
        v = float(toks[i]); i += 1
        return v
    while i < len(toks):
        if re.match(r"[A-Za-z]", toks[i]):
            cmd = toks[i]; i += 1
            if cmd in "Zz":
                continue
        rel = cmd.islower()
        c = cmd.upper()
        if c in "ML":
            nx, ny = num(), num()
            x, y = (x + nx, y + ny) if rel else (nx, ny)
            pts.append((x, y))
            if c == "M":
                cmd = "l" if rel else "L"
        elif c == "H":
            v = num(); x = x + v if rel else v; pts.append((x, y))
        elif c == "V":
            v = num(); y = y + v if rel else v; pts.append((x, y))
        elif c == "C":
            p = [num() for _ in range(6)]
            if rel:
                p = [p[0] + x, p[1] + y, p[2] + x, p[3] + y, p[4] + x, p[5] + y]
            x0, y0 = x, y
            for k in range(1, 17):
                t = k / 16
                u = 1 - t
                bx = u**3 * x0 + 3 * u * u * t * p[0] + 3 * u * t * t * p[2] + t**3 * p[4]
                by = u**3 * y0 + 3 * u * u * t * p[1] + 3 * u * t * t * p[3] + t**3 * p[5]
                pts.append((bx, by))
            x, y = p[4], p[5]
    return pts

def render(size):
    ss = 8
    n = size * ss
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    dr = ImageDraw.Draw(img)
    dr.rounded_rectangle([0, 0, n - 1, n - 1], radius=n * 6 / 32, fill=BG)
    k = n / 32
    for d, col in (ANVIL, SPARK):
        poly = [((16 + (px - 16) * 0.8) * k, (16 + (py - 16) * 0.8) * k) for px, py in path_points(d)]
        dr.polygon(poly, fill=col)
    return img.resize((size, size), Image.LANCZOS)

def write_ico(path, sizes):
    """An .ico with a PNG image per size (Windows Vista and later)."""
    blobs = []
    for s in sizes:
        b = io.BytesIO()
        render(s).save(b, "PNG")
        blobs.append((s, b.getvalue()))
    head = struct.pack("<HHH", 0, 1, len(blobs))
    offset = 6 + 16 * len(blobs)
    dirs, data = b"", b""
    for s, blob in blobs:
        dirs += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(blob), offset + len(data))
        data += blob
    with open(path, "wb") as f:
        f.write(head + dirs + data)

os.makedirs(OUT, exist_ok=True)
with open(os.path.join(OUT, "klytotech.svg"), "w") as f:
    f.write(SVG)
for s in (256, 128, 48):
    render(s).save(os.path.join(OUT, f"klytotech-{s}.png"), optimize=True)
write_ico(os.path.join(OUT, "klytotech.ico"), (16, 20, 24, 32, 40, 48, 64, 256))
print("wrote", OUT)
