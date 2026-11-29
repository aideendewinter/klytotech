#!/usr/bin/env bash
# Fails if two engine object files define the same strong global symbol.
# Static-library linking would otherwise pick one silently. Run after
# tools/sanitize.sh, which leaves the objects in its per-checkout cache.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
root_key="$(printf '%s' "$root" | cksum | cut -d' ' -f1)"
obj="${KLY_SANITIZE_OUT:-${XDG_CACHE_HOME:-$HOME/.cache}/klytotech-sanitize/$root_key}/obj"
[[ -d "$obj" ]] || { echo "no objects in $obj: run tools/sanitize.sh first"; exit 1; }
dups=$(find "$obj" -name '*.o' -print0 | xargs -0 nm -g --defined-only 2>/dev/null \
       | awk 'NF==3 && $2 ~ /^[TDBR]$/ {print $3}' | sort | uniq -d)
if [[ -n "$dups" ]]; then
    echo "Symbols defined in more than one engine object:"; echo "$dups"; exit 1
fi
echo "symbol check: ok"

# Every public header must be listed in tests/test_headers.c, which compiles
# them all together to catch clashing names.
missing=""
for h in "$root"/include/kly/*.h; do
    grep -q "\"kly/$(basename "$h")\"" "$root/tests/test_headers.c" || missing+=" $(basename "$h")"
done
if [[ -n "$missing" ]]; then echo "headers missing from tests/test_headers.c:$missing"; exit 1; fi
echo "header list: ok"
