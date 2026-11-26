#!/usr/bin/env bash
# Runs a command (default: the windowed tests) on a private Xvfb display with
# a window manager, so full-screen modes really resize windows; plain Xvfb
# has none and leaves them as they are. Sets KLY_TEST_WM to the manager it
# started, which makes the windowed tests assert the full-screen size.
#
#   tools/xvfb-test.sh                       # the windowed tests (platform, rhi, terrain_runtime)
#   tools/xvfb-test.sh zig-out/tests/test_terrain_runtime windowed
#
# The window manager is KLY_TEST_WM_CMD if set, else the first of openbox,
# fluxbox, evilwm, icewm, xfwm4 on PATH; without one the command still runs
# (KLY_TEST_WM unset). Needs xvfb-run (package xvfb).
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"

if [[ "${1:-}" == --inner ]]; then
    shift
    wm="${KLY_TEST_WM_CMD:-}"
    if [[ -z "$wm" ]]; then
        for c in openbox fluxbox evilwm icewm xfwm4; do
            if command -v "$c" >/dev/null 2>&1; then wm="$c"; break; fi
        done
    fi
    pid=""
    if [[ -n "$wm" ]]; then
        "$wm" >/dev/null 2>&1 &
        pid=$!
        # Ready once it owns the root window's EWMH check property (or after
        # a few seconds for managers that don't set it).
        for _ in $(seq 50); do
            if command -v xprop >/dev/null 2>&1 &&
               xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q 'window id'; then break; fi
            command -v xprop >/dev/null 2>&1 || { sleep 1; break; }
            sleep 0.1
        done
        if kill -0 "$pid" 2>/dev/null; then
            export KLY_TEST_WM="$(basename "${wm%% *}")"
            echo "xvfb-test: window manager $KLY_TEST_WM on $DISPLAY" >&2
        else
            echo "xvfb-test: window manager '$wm' did not start; running without one" >&2
            pid=""
        fi
    else
        echo "xvfb-test: no window manager found; full-screen sizes are not checked" >&2
    fi
    status=0
    "$@" || status=$?
    [[ -n "$pid" ]] && kill "$pid" 2>/dev/null || true
    exit "$status"
fi

export KLY_TEST_WINDOWED=1
if [[ $# -eq 0 ]]; then
    set -- bash -c "'$root/tools/test.sh' -Dfilter=platform -Dtest-filter=windowed &&
                    '$root/tools/test.sh' -Dfilter=rhi -Dtest-filter=windowed &&
                    '$root/tools/test.sh' -Dfilter=terrain_runtime -Dtest-filter=windowed"
fi
exec xvfb-run -a -s "-screen 0 1280x1024x24" "$0" --inner "$@"
