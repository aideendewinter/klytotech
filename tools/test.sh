#!/usr/bin/env bash
# Runs `zig build test` with the cache on the Linux filesystem (needed on WSL
# when the repo lives on a Windows drive). Extra args go to zig build.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
source "$root/tools/zig-env.sh"
cd "$root"
kly_capped "$ZIG" build test --cache-dir "${XDG_CACHE_HOME:-$HOME/.cache}/klytotech-zig" "$@"
