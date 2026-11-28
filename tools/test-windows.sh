#!/usr/bin/env bash
# Cross-compiles the test suites for Windows and runs them natively through
# WSL interop (WSL only). Extra args go to zig build.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
source "$root/tools/zig-env.sh"
source "$root/tools/caches.sh"
cd "$root"
kly_zig_cache "$kly_cache_home/klytotech-zig"
rm -rf zig-out/windows/tests # never run executables left over from an earlier, wider build
"$ZIG" build test-bins -Dtarget=x86_64-windows-gnu \
    --cache-dir "$kly_cache_home/klytotech-zig" --prefix zig-out/windows "$@"
status=0
for exe in zig-out/windows/tests/test_*.exe; do
    echo "== $(basename "$exe" .exe)"
    "$exe" || status=1
done
exit $status
