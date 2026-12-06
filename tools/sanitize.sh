#!/usr/bin/env bash
# Builds and runs every test suite under AddressSanitizer + UBSan with the
# system C compiler. zig cc ships UBSan but not the ASan runtime, so this
# complements `zig build test`.
#
#   tools/sanitize.sh            all suites
#   tools/sanitize.sh ecs        suites whose name contains "ecs"
#   tools/sanitize.sh -j4 [ecs]  4 compiles / suites at a time (default 2;
#                                each running suite may use up to
#                                KLY_TEST_MEMORY_MAX, default 4G)
#
# Suites build and run in parallel; each one's output is printed whole when
# it finishes, then the timing summary (tools/test-times.sh).
#
# Modules with third-party dependencies (`pub const uses` in module.zig) need
# zig once to fetch them and compile shaders: `zig build sanitize-prep`
# (ZIG=/path/to/zig to override) writes their paths, which are then built
# here with the system compilers too (C++ with $CXX).
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
source "$root/tools/zig-env.sh"
source "$root/tools/caches.sh"
cc="${CC:-cc}"
cxx="${CXX:-c++}"
# Object cache, unique per checkout so separate worktrees never share objects.
# The caches of checkouts that are gone or unused for a while are deleted
# here (tools/caches.sh); a KLY_SANITIZE_OUT of your own is left alone.
root_key="$(kly_cache_key "$root")"
if [[ -n "${KLY_SANITIZE_OUT:-}" ]]; then
    out="$KLY_SANITIZE_OUT"
    mkdir -p "$out"
else
    out="$kly_cache_home/klytotech-sanitize/$root_key"
    kly_sanitize_caches "$out" "$root"
fi
zig_cache="$kly_cache_home/klytotech-zig"
kly_zig_cache "$zig_cache"
filter=""
jobs=2
while [[ $# -gt 0 ]]; do
    case "$1" in
        -j) jobs="$2"; shift ;;
        -j*) jobs="${1#-j}" ;;
        *) filter="$1" ;;
    esac
    shift
done
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] || { echo "sanitize: bad -j value '$jobs'" >&2; exit 2; }

# A pool of at most $jobs background jobs (only its own children are
# waited for: kly_zig_cache leaves a background size measurement running).
declare -A pool_pids=()
pool_failed=0
pool_reap() {
    local done_pid=""
    wait -n -p done_pid "${!pool_pids[@]}" || pool_failed=1
    [[ -n "$done_pid" ]] && unset "pool_pids[$done_pid]"
    return 0
}
pool_run() {
    while (( ${#pool_pids[@]} >= jobs )); do pool_reap; done
    "$@" &
    pool_pids[$!]=1
}
pool_drain() {
    while (( ${#pool_pids[@]} > 0 )); do pool_reap; done
    if [[ $pool_failed != 0 ]]; then echo "sanitize: compiling failed" >&2; exit 1; fi
}

# Engine sources and suites: the same lists build.zig reads (module.zig files
# that build.zig imports).
mapfile -t mods < <(grep -oE '@import\("engine/[a-z0-9_]+/module.zig"\)' "$root/build.zig" | grep -oE 'engine/[a-z0-9_]+/module.zig')
srcs=(); jolt_srcs=(); suites=(); uses_deps=0
for m in "${mods[@]}"; do
    # C++ that includes Jolt (`jolt_files`) is built separately with Jolt's flags.
    mapfile -t -O "${#jolt_srcs[@]}" jolt_srcs < <(sed -n '/^pub const jolt_files/,/};/p' "$root/$m" | grep -oE '"engine/[^"]+\.cpp"' | tr -d '"')
    mapfile -t -O "${#srcs[@]}" srcs < <(sed '/^pub const jolt_files/,/};/d' "$root/$m" | grep -oE '"engine/[^"]+\.(c|cpp)"' | tr -d '"')
    mapfile -t -O "${#suites[@]}" suites < <(grep -E '^pub const tests' "$root/$m" | grep -oE '"[a-z0-9_]+"' | tr -d '"')
    grep -qE '^pub const uses' "$root/$m" && uses_deps=1
done

# Third-party include paths and sources (build_deps.zig), and the generated
# shader table.
kly_dep_includes=(); kly_dep_defines=(); kly_dep_c=(); kly_dep_cxx=(); kly_dep_libs=()
kly_prep="$out/prep" # deps.sh names installed files relative to this
if [[ $uses_deps == 1 ]]; then
    "$ZIG" build sanitize-prep --prefix "$out/prep" \
        --cache-dir "$zig_cache" >/dev/null
    # shellcheck source=/dev/null
    kly_prep="$out/prep" source "$out/prep/deps.sh"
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

# SDL3 and the media libraries (cgltf, stb, miniaudio) are built once by zig
# into static libraries and linked uninstrumented: we sanitize our code, not
# theirs. Headers are installed next to the libraries.
tp="$out/third-party"
"$ZIG" build third-party --build-file "$root/build.zig" -Doptimize=ReleaseFast --prefix "$tp" \
    --cache-dir "$zig_cache" >/dev/null
flags+=(-I"$tp/include")
mapfile -t tp_macros < <(grep -oE '\.\{ "MA_[A-Z_]+", "1" \}' "$root/third_party/deps.zig" | grep -oE 'MA_[A-Z_]+')
for m in "${tp_macros[@]}"; do flags+=(-D"$m=1"); done
# Prebuilt libraries from build_deps.zig (kly_dep_libs: the text stack) link the same way.
tp_libs=("${kly_dep_libs[@]}" "$tp/lib/libkly_third_party.a" "$tp/lib/libSDL3.a")

# The character base the suites read (tests/char_base.h): compiled once by
# zig from the MakeHuman packages (klyto-charbase, which also fetches them),
# unless KLY_TEST_CHAR_BASE already names one.
if [[ -z "${KLY_TEST_CHAR_BASE:-}" ]]; then
    "$ZIG" build charbase --build-file "$root/build.zig" --prefix "$out/charbase" \
        --cache-dir "$zig_cache" >/dev/null
    export KLY_TEST_CHAR_BASE="$out/charbase/share/klytotech/character"
fi
# The MakeHuman packages test_charbase imports (KLY_TEST_MH*, as
# tests/test_main.c's --mh= arguments set them): the fetched lazy
# dependencies, unless already set.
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

# Rebuild everything when any header changed since the last run (headers
# are shared widely; per-file dependency tracking isn't worth it here).
stamp="$out/.headers-stamp"
if [[ ! -f "$stamp" || -n "$(find "$root/include" "$root/engine" -name '*.h' -newer "$stamp" -print -quit)" ]]; then
    rm -rf "$out/obj"
fi
touch "$stamp"

objs=()
compile_one() { # source, object, c|cxx|jolt
    mkdir -p "$(dirname "$2")"
    case "$3" in
        cxx) "$cxx" "${cxxflags[@]}" -c "$1" -o "$2.tmp" ;;
        jolt) "$cxx" "${xflags[@]}" -c "$1" -o "$2.tmp" ;;
        *) "$cc" "${flags[@]}" -c "$1" -o "$2.tmp" ;;
    esac && mv "$2.tmp" "$2"
}
compile() { # source (absolute), object[, kind]: queued in the pool when stale
    objs+=("$2")
    [[ -f "$2" && ! "$1" -nt "$2" ]] && return 0
    local kind="${3:-c}"
    [[ "$kind" == c && "$1" == *.cpp ]] && kind=cxx
    pool_run compile_one "$1" "$2" "$kind"
}
for s in "${srcs[@]}"; do compile "$root/$s" "$out/obj/${s//\//_}.o"; done
# The MakeHuman importer (build.zig's charbuild_files: tool-only, not in the
# engine library) for test_charbase, which drives it on external files.
mapfile -t cb_srcs < <(sed -n '/^const charbuild_files/,/};/p' "$root/build.zig" | grep -oE '"engine/[^"]+\.c"' | tr -d '"')
cb_objs=()
for s in "${cb_srcs[@]}"; do
    compile "$root/$s" "$out/obj/${s//\//_}.o"
    unset 'objs[-1]'
    cb_objs+=("$out/obj/${s//\//_}.o")
done
for s in "${kly_dep_c[@]}" "${kly_dep_cxx[@]}"; do compile "$s" "$out/obj/deps/$(basename "$s").o"; done
# ---- Jolt and the physics backend ----
# The wrapper is compiled under the sanitizers like the rest. Jolt itself is
# third-party, large and has its own sanitizer CI, so it is built once with
# the system compiler at -O2 without instrumentation and cached per Jolt
# version. ASan still intercepts every allocation (Jolt allocates through
# kly_alloc), so use-after-free and leaks involving Jolt memory are still
# caught; only overflows inside Jolt's own loops are not. The Jolt defines
# come from build_jolt.zig so both builds agree (the wrapper checks this at
# runtime with JPH::VerifyJoltVersionID).
if [[ ${#jolt_srcs[@]} -gt 0 ]]; then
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
        printf '%s\n' "${todo[@]}" | xargs -P "$jobs" -I{} sh -c \
            'f="$1"; shift; o="$0/$(echo "$f" | tr / _).o"; "$@" -c "'"$jolt"'/$f" -o "$o.tmp" && mv "$o.tmp" "$o"' \
            "$jout" {} "$cxx" "${jflags[@]}" -O2 -w
    fi
    for s in "${jsrcs[@]}"; do objs+=("$jout/${s//\//_}.o"); done
    xflags=(-std=c++17 -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined
            -fno-exceptions -fno-rtti -ffp-contract=off -fno-strict-aliasing "${jdefs[@]}"
            -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers
            -I"$root/include" -I"$root/engine" -I"$jolt")
    for s in "${jolt_srcs[@]}"; do compile "$root/$s" "$out/obj/${s//\//_}.o" jolt; done
fi
pool_drain

libs=(-lpthread -lm -ldl -lstdc++)

report="$(mktemp -d)"
logs="$out/logs"
rm -rf "$logs"
mkdir -p "$logs"
run_suite() { # suite: build, run, then print its output whole
    local suite="$1" exe="$out/test_$1" log="$logs/$1.log" st=0 extra=()
    [[ "$suite" == charbase ]] && extra=("${cb_objs[@]}")
    {
        "$cc" "${flags[@]}" "$root/tests/test_$suite.c" "$root/tests/test_main.c" "${extra[@]}" "${objs[@]}" \
            "${tp_libs[@]}" -o "$exe" "${libs[@]}" &&
        # The Vulkan loader unloads the drivers at vkDestroyInstance; memory a
        # driver still points at from its own globals then looks leaked
        # (indirect leaks with unknown-module stacks, seen with Mesa's drivers).
        # Keeping them loaded lets LeakSanitizer see those roots.
        VK_LOADER_DISABLE_DYNAMIC_LIBRARY_UNLOADING=1 ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 \
            KLY_TEST_REPORT="$report" kly_capped "$exe"
    } > "$log" 2>&1 || st=$?
    {
        flock 8 2>/dev/null || true
        echo "== $suite"
        cat "$log"
        [[ $st == 0 ]] || echo "$suite" >> "$logs/failed"
    } 8>>"$logs/.print.lock"
    return $st
}
for suite in "${suites[@]}"; do
    [[ -n "$filter" && "$suite" != *"$filter"* ]] && continue
    pool_run run_suite "$suite"
done
while (( ${#pool_pids[@]} > 0 )); do pool_reap; done
echo
"$root/tools/test-times.sh" "$report" 10
rm -rf "$report"
if [[ -s "$logs/failed" ]]; then
    echo "sanitize: failed: $(sort "$logs/failed" | paste -sd' ' -)"
    exit 1
fi
exit 0
