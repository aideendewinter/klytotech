#!/usr/bin/env bash
# Prints the test suites affected by the files changed since a base ref,
# one per line, or `ALL` when the change can reach every suite. Used by
# `tools/test.sh --changed`; reasons go to stderr.
#
#   tools/affected-suites.sh            changes against main (committed since
#                                       the merge base, staged, unstaged and
#                                       untracked files)
#   tools/affected-suites.sh origin/main
#   tools/affected-suites.sh --files engine/terrain/terrain.c tests/test_ecs.c
#
# A suite is affected when the changed file is in its closure: the files its
# tests/test_<suite>.c includes, transitively, where including a header of
# module M also pulls in every source of M (module.zig `files`, `cxx_files`,
# `jolt_files`), whose includes count in turn. That follows what can end up
# linked into the suite, so it errs on the side of running more.
#
# Narrowed this way: engine sources listed in a module.zig, test files
# (tests/test_<suite>.c) and test-only helper headers (tests/*.h except
# kly_test.h). No suites: docs/, Markdown, images, licences, .github/,
# editor and git settings; tools/blender/ (its Python tests always run).
# Everything else changed means ALL: public and engine headers, shaders,
# build files (build.zig, build_deps.zig, build.zig.zon, module.zig),
# tests/test_main.c, tests/kly_test.h, test fixtures, third_party/, tools/,
# examples/, apps/ (suites build and start them at runtime), files no
# module lists, and deleted files.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

changed=()
if [[ "${1:-}" == --files ]]; then
    shift
    changed=("$@")
else
    base="${1:-}"
    if [[ -z "$base" ]]; then
        if git rev-parse -q --verify main >/dev/null; then base=main; else base=origin/main; fi
    fi
    mb="$(git merge-base "$base" HEAD 2>/dev/null)" || { echo "affected-suites: no merge base with '$base'" >&2; echo ALL; exit 0; }
    mapfile -t changed < <({ git diff --name-only "$mb"; git ls-files --others --exclude-standard; } | sort -u)
fi
if [[ ${#changed[@]} -eq 0 ]]; then
    echo "affected-suites: no changed files" >&2
    exit 0
fi

# Module sources and suites, from the module.zig files build.zig imports.
mapfile -t mods < <(grep -oE '@import\("engine/[a-z0-9_]+/module.zig"\)' build.zig | grep -oE 'engine/[a-z0-9_]+/module.zig')
mods+=(engine/editor/module.zig)

{
    # SUITE <module> <suite>, SRC <module> <file>, FILE <path>, INC <file> <target>
    for m in "${mods[@]}"; do
        name="$(basename "$(dirname "$m")")"
        grep -E '^pub const tests' "$m" | grep -oE '"[a-z0-9_]+"' | tr -d '"' | sed "s/^/SUITE $name /" || true
        grep -oE '"engine/[^"]+\.(c|cpp)"' "$m" | tr -d '"' | sed "s/^/SRC $name /" || true
    done
    git ls-files -co --exclude-standard -- include engine tests examples apps | sed 's/^/FILE /'
    git ls-files -co --exclude-standard -- include engine tests examples apps |
        grep -E '\.(c|cpp|h|inc)$' | while read -r f; do
            [[ -f "$f" ]] || continue
            grep -oE '^[[:space:]]*#[[:space:]]*include[[:space:]]*["<][^">]+[">]' "$f" |
                sed -E 's/.*include[[:space:]]*["<]([^">]+)[">]/\1/' | sed "s|^|INC $f |" || true
        done
    printf 'CHANGED %s\n' "${changed[@]}"
} | awk '
function norm(p,   n, i, parts, out, k) {
    n = split(p, parts, "/"); k = 0
    for (i = 1; i <= n; i++) {
        if (parts[i] == "." || parts[i] == "") continue
        if (parts[i] == "..") { if (k > 0) k--; continue }
        out[++k] = parts[i]
    }
    p = ""
    for (i = 1; i <= k; i++) p = p (i > 1 ? "/" : "") out[i]
    return p
}
function dirof(p) { return sub(/\/[^\/]*$/, "", p) ? p : "." }
function resolve(from, inc,   c, d) {
    d = dirof(from)
    c = norm(d "/" inc); if (c in file) return c
    c = norm("include/" inc); if (c in file) return c
    c = norm("engine/" inc); if (c in file) return c
    c = norm("tests/" inc); if (c in file) return c
    return ""
}
# Modules a public header belongs to: a module of that name, a module
# with a source of that name, or the table below; unknown = every module.
function owners(h,   b, m, s) {
    b = h; sub(/^include\/kly\//, "", b); sub(/\.h$/, "", b)
    if (b in modname) return b
    for (s in srcmod) { m = s; sub(/^.*\//, "", m); if (m == b ".c" || m == b ".cpp") return srcmod[s] }
    if (b == "base") return "core"
    if (b ~ /^editor_/) return "editor"
    if (b == "shader_graph") return "shadergraph"
    if (b == "portal_types") return "portal"
    if (b == "tilebuild") return "tiles"
    if (b == "material") return "render"
    return "*"
}
$1 == "SUITE" { suitemod[$3] = $2; modname[$2] = 1; next }
$1 == "SRC" { srcmod[$3] = $2; modsrcs[$2] = modsrcs[$2] " " $3; modname[$2] = 1; next }
$1 == "FILE" { file[$2] = 1; next }
$1 == "INC" { incs[++ninc] = $2 SUBSEP $3; next }
$1 == "CHANGED" { ch[++nch] = $2; next }
END {
    for (i = 1; i <= ninc; i++) {
        split(incs[i], p, SUBSEP)
        t = resolve(p[1], p[2])
        if (t != "") edges[p[1]] = edges[p[1]] " " t
    }
    # header -> sources of the module(s) it belongs to
    for (f in file) {
        if (f !~ /\.h$/) continue
        o = ""
        if (f ~ /^engine\/[^\/]+\//) { o = f; sub(/^engine\//, "", o); sub(/\/.*$/, "", o) }
        else if (f ~ /^include\/kly\//) o = owners(f)
        if (o == "*") { o = ""; for (m in modname) o = o " " m }
        n = split(o, os, " ")
        for (j = 1; j <= n; j++) if (os[j] in modsrcs) edges[f] = edges[f] modsrcs[os[j]]
    }
    # closure of every suite
    for (s in suitemod) {
        delete seen; delete q
        q[1] = "tests/test_" s ".c"; q[2] = "tests/test_main.c"; head = 1; tail = 2
        seen[q[1]] = 1; seen[q[2]] = 1
        while (head <= tail) {
            f = q[head++]
            n = split(edges[f], es, " ")
            for (j = 1; j <= n; j++) if (!(es[j] in seen)) { seen[es[j]] = 1; q[++tail] = es[j] }
        }
        for (f in seen) reach[s, f] = 1
    }
    all = 0
    for (i = 1; i <= nch; i++) {
        f = ch[i]
        if (f ~ /^docs\// || f ~ /\.md$/ || f ~ /^(LICENSE|LINKING-EXCEPTION)/ || f ~ /^\.github\// ||
            f ~ /^\.(gitignore|gitattributes|clang-format)$/ || f ~ /^tools\/blender\//) {
            print "affected-suites: " f ": no suites" > "/dev/stderr"; continue
        }
        precise = 0
        if (f in file) {
            if (f in srcmod) precise = 1
            else if (f ~ /^tests\/test_[a-z0-9_]+\.c$/ && f != "tests/test_main.c") precise = 1
            else if (f ~ /^tests\/[^\/]+\.h$/ && f != "tests/kly_test.h") precise = 1
        }
        if (!precise) { print "affected-suites: " f ": every suite" > "/dev/stderr"; all = 1; continue }
        k = 0
        for (s in suitemod) if ((s, f) in reach) { hit[s] = 1; k++ }
        print "affected-suites: " f ": " k " suite(s)" > "/dev/stderr"
    }
    if (all) { print "ALL"; exit }
    for (s in hit) print s
}' | sort
