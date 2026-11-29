#!/usr/bin/env bash
# Renders the README screenshots into docs/images (zig build screenshots:
# offscreen, no window; lavapipe works) and recompresses them with optipng
# when it is installed. Extra args go to zig build, e.g. -Dshot=meadow.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
source "$root/tools/zig-env.sh"
source "$root/tools/caches.sh"
cd "$root"
kly_zig_cache "$kly_cache_home/klytotech-zig" # shared by every checkout; wiped when due (tools/caches.sh)
# Never a window: an inherited DISPLAY or WAYLAND_DISPLAY plays no part.
env -u DISPLAY -u WAYLAND_DISPLAY "$ZIG" build screenshots \
    --cache-dir "$kly_cache_home/klytotech-zig" "$@"
if command -v optipng >/dev/null 2>&1; then
    optipng -quiet -o5 -strip all docs/images/*.png
fi
ls -l docs/images/*.png
