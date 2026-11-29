#!/usr/bin/env bash
# Runs `zig build test` with the cache on the Linux filesystem (needed on WSL
# when the repo lives on a Windows drive). Extra args go to zig build.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
source "$root/tools/zig-env.sh"
source "$root/tools/caches.sh"
cd "$root"
kly_zig_cache "$kly_cache_home/klytotech-zig" # shared by every checkout; wiped when due (tools/caches.sh)
kly_capped "$ZIG" build test --cache-dir "$kly_cache_home/klytotech-zig" "$@"
# The Blender add-on's conversion (plain Python, no Blender needed).
if command -v python3 >/dev/null 2>&1; then
    PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -q -s "$root/tools/blender/tests"
fi
