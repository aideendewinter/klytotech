#!/usr/bin/env bash
# Runs `zig build test` with the cache on the Linux filesystem (needed on WSL
# when the repo lives on a Windows drive), then prints how long each suite
# and the slowest cases took. Extra args go to zig build.
#
#   tools/test.sh -j2                   every suite, every case
#   tools/test.sh -j2 --quick           skip the cases marked KLY_TEST_SLOW
#   tools/test.sh -j2 --changed [BASE]  only the suites the changes since BASE
#                                       (default main) can affect
#                                       (tools/affected-suites.sh)
#   tools/test.sh -Dfilter=ecs          zig build options pass through
#
# docs/conventions.md ("Running tests") says which run is due when.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
source "$root/tools/zig-env.sh"
source "$root/tools/caches.sh"
cd "$root"

args=()
changed=0
base=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --quick) export KLY_TEST_QUICK=1 ;;
        --changed)
            changed=1
            if [[ $# -gt 1 && "$2" != -* ]]; then base="$2"; shift; fi ;;
        --changed=*) changed=1; base="${1#--changed=}" ;;
        *) args+=("$1") ;;
    esac
    shift
done

if [[ $changed == 1 ]]; then
    suites="$("$root/tools/affected-suites.sh" ${base:+"$base"})"
    if [[ -z "$suites" ]]; then
        echo "test: no suite is affected by the changes"
        run_zig=0
    elif [[ "$suites" == ALL ]]; then
        echo "test: the changes can affect every suite"
    else
        list="$(echo "$suites" | paste -sd, -)"
        echo "test: $(echo "$suites" | wc -l) affected suite(s): $list"
        args+=("-Dsuites=$list")
    fi
fi

report_tmp=""
if [[ -z "${KLY_TEST_REPORT:-}" ]]; then
    report_tmp="$(mktemp -d)"
    export KLY_TEST_REPORT="$report_tmp"
fi
mkdir -p "$KLY_TEST_REPORT"
status=0
start=$SECONDS
if [[ "${run_zig:-1}" == 1 ]]; then
    kly_zig_cache "$kly_cache_home/klytotech-zig" # shared by every checkout; wiped when due (tools/caches.sh)
    kly_capped "$ZIG" build test --cache-dir "$kly_cache_home/klytotech-zig" ${args[@]+"${args[@]}"} || status=$?
    echo
    "$root/tools/test-times.sh" "$KLY_TEST_REPORT" 10
    echo "wall time: $((SECONDS - start)) s (build and tests)"
fi
[[ -n "$report_tmp" ]] && rm -rf "$report_tmp"
# The Blender add-on's conversion (plain Python, no Blender needed).
if command -v python3 >/dev/null 2>&1; then
    PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -q -s "$root/tools/blender/tests" || status=1
fi
exit $status
