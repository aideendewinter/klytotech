#!/usr/bin/env bash
# Renders the README screenshots into docs/images (zig build screenshots:
# offscreen, no window; lavapipe works) and keeps them small (below). Extra
# args go to zig build, e.g. -Dshot=meadow or -Doptimize=ReleaseFast;
# -Dshot-set=docs renders the manual's into docs/manual/images instead.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
source "$root/tools/zig-env.sh"
source "$root/tools/caches.sh"
cd "$root"
dir=docs/images
for a in "$@"; do
    case "$a" in
    -Dshot-set=docs) dir=docs/manual/images ;;
    -Dshots-dir=*) dir="${a#-Dshots-dir=}" ;;
    esac
done
kly_zig_cache "$kly_cache_home/klytotech-zig" # shared by every checkout; wiped when due (tools/caches.sh)
# Never a window: an inherited DISPLAY or WAYLAND_DISPLAY plays no part.
env -u DISPLAY -u WAYLAND_DISPLAY "$ZIG" build screenshots \
    --cache-dir "$kly_cache_home/klytotech-zig" ${TMPDIR:+"-Dshots-tmp=$TMPDIR"} "$@"
# Nothing to post-process when the shots wrote no images here (the hero
# writes its frames into a subfolder, for tools/encode-hero.sh).
compgen -G "$dir/*.png" >/dev/null || exit 0
# Images over 400 KB (the README's budget) are reduced to 256 colours,
# dithered, when Python's Pillow is installed (with libimagequant, as
# pngquant does; else median cut); then optipng recompresses them all when
# it is installed.
if command -v python3 >/dev/null 2>&1 && python3 -I -c 'import PIL' >/dev/null 2>&1; then
    python3 -I - "$dir"/*.png <<'PY'
import os, sys
from PIL import Image, features
method = Image.Quantize.LIBIMAGEQUANT if features.check_feature("libimagequant") else Image.Quantize.MEDIANCUT
for path in sys.argv[1:]:
    if os.path.getsize(path) <= 400 * 1024:
        continue
    im = Image.open(path).convert("RGB")
    im.quantize(colors=256, method=method, dither=Image.Dither.FLOYDSTEINBERG).save(path, optimize=True)
PY
fi
if command -v optipng >/dev/null 2>&1; then
    optipng -quiet -o5 -strip all "$dir"/*.png
fi
ls -l "$dir"/*.png
