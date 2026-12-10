#!/usr/bin/env bash
# Cross-compiles the test suites for Windows and runs them natively through
# WSL interop (WSL only). Extra args go to zig build.
#
#   tools/test-windows.sh -j2                 every suite, two at a time
#   tools/test-windows.sh -j2 --quick         skip the cases marked KLY_TEST_SLOW
#   tools/test-windows.sh -j2 --changed [BASE]  only the suites the changes
#                                             since BASE (default main) can affect
#
# -jN limits zig's jobs and how many suites run at once (default 1). Each
# suite's output is printed whole when it finishes.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
source "$root/tools/zig-env.sh"
source "$root/tools/caches.sh"
cd "$root"

args=()
jobs=1
changed=0
base=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --quick) export KLY_TEST_QUICK=1 ;;
        --changed)
            changed=1
            if [[ $# -gt 1 && "$2" != -* ]]; then base="$2"; shift; fi ;;
        --changed=*) changed=1; base="${1#--changed=}" ;;
        -j[0-9]*) jobs="${1#-j}"; args+=("$1") ;;
        *) args+=("$1") ;;
    esac
    shift
done
if [[ $changed == 1 ]]; then
    suites="$("$root/tools/affected-suites.sh" ${base:+"$base"})"
    if [[ -z "$suites" ]]; then
        echo "test-windows: no suite is affected by the changes"
        exit 0
    elif [[ "$suites" != ALL ]]; then
        args+=("-Dsuites=$(echo "$suites" | paste -sd, -)")
    fi
fi

kly_zig_cache "$kly_cache_home/klytotech-zig"
rm -rf zig-out/windows/tests # never run executables left over from an earlier, wider build
"$ZIG" build test-bins -Dtarget=x86_64-windows-gnu \
    --cache-dir "$kly_cache_home/klytotech-zig" --prefix zig-out/windows ${args[@]+"${args[@]}"}

# The character base the suites read (tests/char_base.h): built once on the
# host by klyto-charbase (the files are the same on every platform), unless
# KLY_TEST_CHAR_BASE already names one. zig build passes --char-base= on
# Linux; here the executables run directly, so it goes through the variable.
if [[ -z "${KLY_TEST_CHAR_BASE:-}" ]]; then
    "$ZIG" build charbase --cache-dir "$kly_cache_home/klytotech-zig" --prefix zig-out/windows/charbase
    export KLY_TEST_CHAR_BASE="$root/zig-out/windows/charbase/share/klytotech/character"
fi
# The MakeHuman packages test_charbase and test_editor_char import (the
# fetched lazy dependencies), as tools/sanitize.sh finds them.
mh_pkg() { # build.zig.zon dependency name
    local h
    h=$(grep -A3 "\.$1 = " "$root/build.zig.zon" | grep -oE '"N-V-[^"]+"' | tr -d '"' || true)
    [[ -n "$h" && -d "$root/zig-pkg/$h" ]] && echo "$root/zig-pkg/$h"
    return 0
}
for v in "KLY_TEST_MH art_makehuman" "KLY_TEST_MH_FACEUNITS art_makehuman_faceunits" "KLY_TEST_MH_SYSTEM art_makehuman_system"; do
    read -r var dep <<<"$v"
    if [[ -z "${!var:-}" ]]; then
        dir="$(mh_pkg "$dep")"
        [[ -n "$dir" ]] && export "$var=$dir"
    fi
done

logs="$(mktemp -d)"
mkdir -p "$logs/report"
export KLY_TEST_REPORT="$logs/report"
# Windows processes see only the variables WSLENV names (/p: as a Windows path).
export WSLENV="${WSLENV:+$WSLENV:}KLY_TEST_QUICK:KLY_TEST_REPORT/p:KLY_TEST_CHAR_BASE/p:KLY_TEST_MH/p:KLY_TEST_MH_FACEUNITS/p:KLY_TEST_MH_SYSTEM/p"
run_one() { # exe: run, then print its output whole
    local exe="$1" name st=0
    name="$(basename "$exe" .exe)"
    "$exe" > "$logs/$name.log" 2>&1 || st=$?
    {
        flock 8 2>/dev/null || true
        echo "== $name"
        cat "$logs/$name.log"
        [[ $st == 0 ]] || echo "$name" >> "$logs/failed"
    } 8>>"$logs/.lock"
}
export -f run_one
export logs
start=$SECONDS
printf '%s\n' zig-out/windows/tests/test_*.exe | xargs -P "$jobs" -I{} bash -c 'run_one "$1"' _ {}
echo
"$root/tools/test-times.sh" "$KLY_TEST_REPORT" 10
echo "test-windows: suites ran in $((SECONDS - start)) s"
status=0
if [[ -s "$logs/failed" ]]; then
    echo "test-windows: failed: $(sort "$logs/failed" | paste -sd' ' -)"
    status=1
fi
rm -rf "$logs"
exit $status
