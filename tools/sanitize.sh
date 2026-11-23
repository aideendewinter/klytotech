#!/usr/bin/env bash
# Builds and runs every test suite under AddressSanitizer + UBSan with the
# system C compiler. zig cc ships UBSan but not the ASan runtime, so this
# complements `zig build test`.
#
#   tools/sanitize.sh            all suites
#   tools/sanitize.sh ecs        suites whose name contains "ecs"
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cc="${CC:-cc}"
# Object cache, unique per checkout so separate worktrees never share objects.
root_key="$(printf '%s' "$root" | cksum | cut -d' ' -f1)"
out="${KLY_SANITIZE_OUT:-${XDG_CACHE_HOME:-$HOME/.cache}/klytotech-sanitize/$root_key}"
mkdir -p "$out"
filter="${1:-}"

# Engine sources and suites: the same lists build.zig reads (module.zig files
# that build.zig imports).
mapfile -t mods < <(grep -oE '@import\("engine/[a-z0-9_]+/module.zig"\)' "$root/build.zig" | grep -oE 'engine/[a-z0-9_]+/module.zig')
srcs=(); suites=()
for m in "${mods[@]}"; do
    mapfile -t -O "${#srcs[@]}" srcs < <(grep -oE '"engine/[^"]+\.(c|cpp)"' "$root/$m" | tr -d '"' | grep '\.c$')
    mapfile -t -O "${#suites[@]}" suites < <(grep -E '^pub const tests' "$root/$m" | grep -oE '"[a-z0-9_]+"' | tr -d '"')
done

flags=(-std=c17 -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined
       -fno-sanitize-recover=undefined -ffp-contract=off -D_DEFAULT_SOURCE -D_GNU_SOURCE
       -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers
       -I"$root/include" -I"$root/engine" -I"$root/tests")

# Rebuild everything when any header changed since the last run (headers
# are shared widely; per-file dependency tracking isn't worth it here).
stamp="$out/.headers-stamp"
if [[ ! -f "$stamp" || -n "$(find "$root/include" "$root/engine" -name '*.h' -newer "$stamp" -print -quit)" ]]; then
    rm -rf "$out/obj"
fi
touch "$stamp"

objs=()
for s in "${srcs[@]}"; do
    o="$out/obj/${s//\//_}.o"
    mkdir -p "$(dirname "$o")"
    if [[ ! -f "$o" || "$root/$s" -nt "$o" ]]; then
        "$cc" "${flags[@]}" -c "$root/$s" -o "$o"
    fi
    objs+=("$o")
done

status=0
for suite in "${suites[@]}"; do
    [[ -n "$filter" && "$suite" != *"$filter"* ]] && continue
    exe="$out/test_$suite"
    "$cc" "${flags[@]}" "$root/tests/test_$suite.c" "$root/tests/test_main.c" "${objs[@]}" \
        -o "$exe" -lpthread -lm -ldl
    echo "== $suite"
    ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 "$exe" || status=1
done
exit $status
