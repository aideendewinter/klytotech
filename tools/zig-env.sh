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
