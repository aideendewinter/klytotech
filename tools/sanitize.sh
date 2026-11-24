#!/usr/bin/env bash
# Builds and runs every test suite under AddressSanitizer + UBSan with the
# system C compiler. zig cc ships UBSan but not the ASan runtime, so this
# complements `zig build test`.
#
#   tools/sanitize.sh            all suites
#   tools/sanitize.sh ecs        suites whose name contains "ecs"
#
# Modules with third-party dependencies (`pub const uses` in module.zig) need
# zig once to fetch them and compile shaders: `zig build sanitize-prep`
# (ZIG=/path/to/zig to override) writes their paths, which are then built
# here with the system compilers too (C++ with $CXX).
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cc="${CC:-cc}"
cxx="${CXX:-c++}"
# Object cache, unique per checkout so separate worktrees never share objects.
root_key="$(printf '%s' "$root" | cksum | cut -d' ' -f1)"
out="${KLY_SANITIZE_OUT:-${XDG_CACHE_HOME:-$HOME/.cache}/klytotech-sanitize/$root_key}"
mkdir -p "$out"
filter="${1:-}"

# Engine sources and suites: the same lists build.zig reads (module.zig files
# that build.zig imports).
mapfile -t mods < <(grep -oE '@import\("engine/[a-z0-9_]+/module.zig"\)' "$root/build.zig" | grep -oE 'engine/[a-z0-9_]+/module.zig')
srcs=(); suites=(); uses_deps=0
for m in "${mods[@]}"; do
    mapfile -t -O "${#srcs[@]}" srcs < <(grep -oE '"engine/[^"]+\.(c|cpp)"' "$root/$m" | tr -d '"')
    mapfile -t -O "${#suites[@]}" suites < <(grep -E '^pub const tests' "$root/$m" | grep -oE '"[a-z0-9_]+"' | tr -d '"')
    grep -qE '^pub const uses' "$root/$m" && uses_deps=1
done

# Third-party include paths and sources (build_deps.zig), and the generated
# shader table.
kly_dep_includes=(); kly_dep_defines=(); kly_dep_c=(); kly_dep_cxx=()
if [[ $uses_deps == 1 ]]; then
    "${ZIG:-zig}" build sanitize-prep --prefix "$out/prep" \
        --cache-dir "${XDG_CACHE_HOME:-$HOME/.cache}/klytotech-zig" >/dev/null
    # shellcheck source=/dev/null
    source "$out/prep/deps.sh"
    kly_dep_includes+=("$out/prep/shaders")
    kly_dep_c+=("$out/prep/shaders/kly_shaders.c")
fi
dep_flags=("${kly_dep_defines[@]}")
for i in "${kly_dep_includes[@]}"; do dep_flags+=(-I"$i"); done

flags=(-std=c17 -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined
       -fno-sanitize-recover=undefined -ffp-contract=off -D_DEFAULT_SOURCE -D_GNU_SOURCE
       -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers
       -I"$root/include" -I"$root/engine" -I"$root/tests" "${dep_flags[@]}")
cxxflags=(-std=c++17 -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined
          -fno-exceptions -fno-rtti -ffp-contract=off -w -I"$root/include" -I"$root/engine" "${dep_flags[@]}")

# Rebuild everything when any header changed since the last run (headers
# are shared widely; per-file dependency tracking isn't worth it here).
stamp="$out/.headers-stamp"
if [[ ! -f "$stamp" || -n "$(find "$root/include" "$root/engine" -name '*.h' -newer "$stamp" -print -quit)" ]]; then
    rm -rf "$out/obj"
fi
touch "$stamp"

objs=()
compile() { # source (absolute), object
    if [[ ! -f "$2" || "$1" -nt "$2" ]]; then
        mkdir -p "$(dirname "$2")"
        if [[ "$1" == *.cpp ]]; then "$cxx" "${cxxflags[@]}" -c "$1" -o "$2"
        else "$cc" "${flags[@]}" -c "$1" -o "$2"; fi
    fi
    objs+=("$2")
}
for s in "${srcs[@]}"; do compile "$root/$s" "$out/obj/${s//\//_}.o"; done
for s in "${kly_dep_c[@]}" "${kly_dep_cxx[@]}"; do compile "$s" "$out/obj/deps/$(basename "$s").o"; done
libs=(-lpthread -lm -ldl)
[[ ${#kly_dep_cxx[@]} -gt 0 || " ${srcs[*]} " == *".cpp "* ]] && libs+=(-lstdc++)

status=0
for suite in "${suites[@]}"; do
    [[ -n "$filter" && "$suite" != *"$filter"* ]] && continue
    exe="$out/test_$suite"
    "$cc" "${flags[@]}" "$root/tests/test_$suite.c" "$root/tests/test_main.c" "${objs[@]}" \
        -o "$exe" "${libs[@]}"
    echo "== $suite"
    ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 "$exe" || status=1
done
exit $status
