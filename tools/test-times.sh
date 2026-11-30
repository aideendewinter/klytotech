#!/usr/bin/env bash
# Prints the per-suite timing summary of a test run from the reports the
# suites write when KLY_TEST_REPORT=<dir> is set (tests/test_main.c):
# the output of suites that failed (under zig build test it goes to
# <dir>/<suite>.log), every suite by run time, then the slowest cases.
#
#   tools/test-times.sh DIR [CASES]     CASES: how many slow cases (default 15)
set -euo pipefail
dir="${1:?usage: test-times.sh DIR [CASES]}"
ncases="${2:-15}"
shopt -s nullglob
# The suites' output (<suite>.log): shown for those that failed a case or
# didn't finish (no report: crashed, killed or timed out).
for log in "$dir"/*.log; do
    suite="$(basename "$log" .log)"
    tsv="$dir/$suite.tsv"
    if [[ ! -f "$tsv" ]]; then
        echo "==== $suite did not finish; its output:"
    elif ! head -1 "$tsv" | awk -F'\t' '{ exit !($5 > 0) }'; then
        continue
    else
        echo "==== $suite failed; its output:"
    fi
    cat "$log"
    echo
done
files=("$dir"/*.tsv)
if [[ ${#files[@]} -eq 0 ]]; then
    echo "test times: no suite reports in $dir"
    exit 0
fi
awk -F'\t' -v ncases="$ncases" '
$1 == "#suite" { s = $2; ms[s] = $3; run[s] = $4; failed[s] = $5; skipped[s] = $6; total += $3; nsuites++; next }
{ cases[++nc] = $2 "\t" s "\t" $1 }
END {
    printf "%-28s %9s %7s %6s %8s\n", "suite", "seconds", "cases", "failed", "skipped"
    n = 0
    for (k in ms) order[++n] = k
    for (i = 2; i <= n; i++) { v = order[i]; for (j = i - 1; j >= 1 && ms[order[j]] < ms[v]; j--) order[j + 1] = order[j]; order[j + 1] = v }
    for (i = 1; i <= n; i++) { k = order[i]; printf "%-28s %9.1f %7d %6d %8d\n", k, ms[k] / 1000, run[k], failed[k], skipped[k] }
    printf "%-28s %9.1f   (%d suites; run time summed over suites, not wall time)\n", "total", total / 1000, nsuites
    for (i = 2; i <= nc; i++) { v = cases[i]; split(v, a, "\t"); for (j = i - 1; j >= 1; j--) { split(cases[j], b, "\t"); if (b[1] + 0 >= a[1] + 0) break; cases[j + 1] = cases[j] } cases[j + 1] = v }
    if (nc > 0) printf "\nslowest cases:\n"
    for (i = 1; i <= nc && i <= ncases; i++) { split(cases[i], a, "\t"); printf "%9.1f s  %s / %s\n", a[1] / 1000, a[2], a[3] }
}' "${files[@]}"
