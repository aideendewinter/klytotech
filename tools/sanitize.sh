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
srcs=(); cxx_srcs=(); suites=()
for m in "${mods[@]}"; do
    mapfile -t -O "${#srcs[@]}" srcs < <(grep -oE '"engine/[^"]+\.(c|cpp)"' "$root/$m" | tr -d '"' | grep '\.c$')
    mapfile -t -O "${#cxx_srcs[@]}" cxx_srcs < <(grep -oE '"engine/[^"]+\.cpp"' "$root/$m" | tr -d '"')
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

# ---- C++ (the physics backend) and Jolt ----
# Our wrapper is compiled under the sanitizers like the C code. Jolt itself
# is third-party, large and has its own sanitizer CI, so it is built once
# with the system compiler at -O2 without instrumentation and cached per
# Jolt version. ASan still intercepts every allocation (Jolt allocates
# through kly_alloc), so use-after-free and leaks involving Jolt memory are
# still caught; only overflows inside Jolt's own loops are not.
# The Jolt defines come from build_jolt.zig so both builds agree (the
# wrapper checks this at runtime with JPH::VerifyJoltVersionID).
link="$cc"; extra_libs=()
if [[ ${#cxx_srcs[@]} -gt 0 ]]; then
    cxx="${CXX:-c++}"
    link="$cxx"
    hash=$(grep -A3 '\.jolt = ' "$root/build.zig.zon" | grep -oE '"N-V-[^"]+"' | tr -d '"')
    jolt="$root/zig-pkg/$hash"
    if [[ ! -d "$jolt/Jolt" ]]; then
        echo "Jolt sources missing at $jolt: run 'zig build' once to fetch them"; exit 1
    fi
    mapfile -t jdefs < <(grep -oE '"-DJPH_[A-Z_]+(=[0-9]+)?"' "$root/third_party/jolt/build_jolt.zig" | tr -d '"')
    jflags=(-std=c++17 -fno-exceptions -fno-rtti -ffp-contract=off -fno-fast-math -fno-strict-aliasing "${jdefs[@]}"
            -I"$jolt")
    jout="$out/jolt-$hash"
    mkdir -p "$jout"
    mapfile -t jsrcs < <(grep -oE '"Jolt/[^"]+\.cpp"' "$root/third_party/jolt/jolt_sources.zig" | tr -d '"')
    todo=()
    for s in "${jsrcs[@]}"; do
        o="$jout/${s//\//_}.o"
        [[ -f "$o" ]] || todo+=("$s")
    done
    if [[ ${#todo[@]} -gt 0 ]]; then
        echo "building Jolt (${#todo[@]} files, cached in $jout)"
        printf '%s\n' "${todo[@]}" | xargs -P "$(nproc)" -I{} sh -c \
            'f="$1"; shift; o="$0/$(echo "$f" | tr / _).o"; "$@" -c "'"$jolt"'/$f" -o "$o.tmp" && mv "$o.tmp" "$o"' \
            "$jout" {} "$cxx" "${jflags[@]}" -O2 -w
    fi
    for s in "${jsrcs[@]}"; do objs+=("$jout/${s//\//_}.o"); done
    xflags=(-std=c++17 -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined
            -fno-exceptions -fno-rtti -ffp-contract=off -fno-strict-aliasing "${jdefs[@]}"
            -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers
            -I"$root/include" -I"$root/engine" -I"$jolt")
    for s in "${cxx_srcs[@]}"; do
        o="$out/obj/${s//\//_}.o"
        mkdir -p "$(dirname "$o")"
        if [[ ! -f "$o" || "$root/$s" -nt "$o" ]]; then
            "$cxx" "${xflags[@]}" -c "$root/$s" -o "$o"
        fi
        objs+=("$o")
    done
fi

status=0
for suite in "${suites[@]}"; do
    [[ -n "$filter" && "$suite" != *"$filter"* ]] && continue
    exe="$out/test_$suite"
    "$cc" "${flags[@]}" -c "$root/tests/test_$suite.c" -o "$out/test_$suite.o"
    "$cc" "${flags[@]}" -c "$root/tests/test_main.c" -o "$out/test_main.o"
    "$link" -fsanitize=address,undefined "$out/test_$suite.o" "$out/test_main.o" "${objs[@]}" \
        -o "$exe" -lpthread -lm -ldl
    echo "== $suite"
    ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 "$exe" || status=1
done
exit $status
