#!/usr/bin/env bash
# Trims a zig cache directory before CI saves it (.github/workflows/ci.yml):
# keeps what later commits can reuse (third-party libraries, Jolt, compiled
# shaders, the C objects of engine and test sources, zig's own builds) and
# drops what every commit links again anyway (test executables, the engine
# and editor libraries, the example extension), which is most of its size.
#
#   tools/ci-prune-zig-cache.sh CACHE_DIR [MAX_MB]
#
# An entry is a manifest h/<key> plus its output directory o/<digest>, and
# zig fails a build whose manifest hits but whose output is gone, so outputs
# are only removed together with every manifest that could name them:
# manifests naming the engine library as an input (executables linking it),
# an apps/ source (the example extension) or two or more engine .c files
# (the engine and editor libraries themselves; a C object's manifest names
# one source), and output directories holding test executables, the engine
# libraries, the extension or the apps. Removing a manifest alone only costs a
# rebuild of that entry. When the result is still larger than MAX_MB
# (default 3000), the whole cache is removed so stale entries can't pile up
# across dependency bumps.
set -euo pipefail
cache="${1:?usage: ci-prune-zig-cache.sh CACHE_DIR [MAX_MB]}"
max_mb="${2:-3000}"
[[ -d "$cache" ]] || { echo "prune: $cache does not exist"; exit 0; }
before="$(du -sm "$cache" | cut -f1)"

if [[ -d "$cache/h" ]]; then
    # one pass over every manifest: file name and each path it mentions
    # (relative names: a Windows path's drive colon would confuse the split)
    pattern='(libklytotech[a-z_]*\.a|klytotech[a-z_]*\.lib|apps[/\\][^[:cntrl:][:space:]]+|engine[/\\][A-Za-z0-9_/\\]+\.c)'
    (cd "$cache/h" && grep -raoE "$pattern" . 2>/dev/null || true) |
        awk -F: '{
            f = $1; m = substr($0, length(f) + 2)
            if (m !~ /^engine/) drop[f] = 1
            else if (!((f, m) in seen)) { seen[f, m] = 1; if (++n[f] >= 2) drop[f] = 1 }
        } END { for (f in drop) print f }' |
        while IFS= read -r f; do rm -f "$cache/h/$f"; done
fi
if [[ -d "$cache/o" ]]; then
    # one find over every output directory (a process per directory is slow
    # on Windows); by name only: on Windows every library has a .pdb beside it.
    # Not the apps' generated .rc files and compiled .res resources: their
    # manifests stay, and a manifest whose output is gone fails the build.
    find "$cache/o" -mindepth 2 -maxdepth 2 -type f \( \( -name 'test_*' ! -name '*.o' ! -name '*.obj' \) \
        -o -name 'libklytotech*' -o -name 'klytotech*' -o -name '*kly_ext_*' \
        -o \( -name 'klyto-*' ! -name '*.rc' ! -name '*.res' \) \) -printf '%h\n' |
        sort -u | while IFS= read -r d; do rm -rf "$d"; done
fi

after="$(du -sm "$cache" | cut -f1)"
if (( after > max_mb )); then
    echo "prune: $cache is ${after} MB after trimming (limit ${max_mb} MB): removing it"
    rm -rf "$cache"
    exit 0
fi
echo "prune: $cache ${before} MB -> ${after} MB"
