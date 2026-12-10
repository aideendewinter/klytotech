#!/usr/bin/env bash
# Runs klyto-drive (zig build drive): the editor headless, performing a
# step file of UI actions (docs/manual/reference/drive.md). Arguments go to
# klyto-drive, e.g. tools/drive.sh steps/axiom.steps --out /tmp/axiom --verbose
# (relative paths are relative to the folder it runs in)
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
source "$root/tools/zig-env.sh"
source "$root/tools/caches.sh"
kly_zig_cache "$kly_cache_home/klytotech-zig" # shared by every checkout; wiped when due (tools/caches.sh)
# Never a window: an inherited DISPLAY or WAYLAND_DISPLAY plays no part
# (klyto-drive clears them too, and sets KLY_HEADLESS=1).
exec env -u DISPLAY -u WAYLAND_DISPLAY KLY_HEADLESS=1 "$ZIG" build drive --build-file "$root/build.zig" \
    --cache-dir "$kly_cache_home/klytotech-zig" -- "$@"
