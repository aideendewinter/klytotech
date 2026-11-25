# Sourced by the tools/ scripts: picks the zig to use and checks it against
# build.zig.zon's minimum_zig_version (same major.minor, at least the minimum).
zig="${ZIG:-zig}"
want="$(grep -oE 'minimum_zig_version = "[^"]+"' "$root/build.zig.zon" | grep -oE '[0-9]+\.[0-9]+\.[0-9]+')"
have="$("$zig" version 2>/dev/null || true)"
if [[ -z "$have" ]]; then
    echo "error: '$zig' not found; install Zig $want or set ZIG=/path/to/zig" >&2; exit 1
fi
lowest="$(printf '%s\n%s\n' "$want" "$have" | sort -V | head -1)"
if [[ "${have%.*}" != "${want%.*}"* || "$lowest" != "$want" ]]; then
    echo "error: $zig is version $have, but this project needs Zig $want (or a later ${want%.*}.x); set ZIG=/path/to/zig-$want" >&2
    exit 1
fi
export ZIG="$zig"

# Runs a command inside a memory-capped systemd scope when one is available,
# so a runaway test is killed on its own instead of pushing the whole machine
# into swap. KLY_TEST_MEMORY_MAX (default 4G) sets the cap; 0 disables it.
kly_capped() {
    local max="${KLY_TEST_MEMORY_MAX:-4G}"
    if [[ "$max" != 0 ]] && command -v systemd-run >/dev/null 2>&1 &&
       systemd-run --user --scope -q -p MemoryMax=16M true >/dev/null 2>&1; then
        systemd-run --user --scope -q -p MemoryMax="$max" -p MemorySwapMax=512M "$@"
    else
        "$@"
    fi
}
