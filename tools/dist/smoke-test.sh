#!/usr/bin/env bash
# The install smoke test: unpacks a Linux install tree, zip or AppImage
# into a temporary folder and checks it as a user would get it, with no
# $ZIG, $KLY_* or zig/slangc on PATH, a fresh home and config folder:
#
#   tools/dist/smoke-test.sh TREE|ARCHIVE.zip|FILE.AppImage
#
#   1. tools/dist/check-tree.py: the layout, ELF floors, no symlinks
#   2. --version of the editor, klyto-build and both players' Linux one
#   3. klyto-editor --self-test: opens the example, compiles its scripts
#      with the bundled Zig, plays it, builds the game for Linux, runs it
#      headless and compares its digest with the source project's, makes
#      a new project from a template with the starter content and compiles
#      a script (apps/editor/self_test.c)
#
# Runs under a 4G memory cap (KLY_TEST_MEMORY_MAX) like tools/test.sh.
# KLY_SMOKE_KEEP=1 keeps the temporary folder.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
src="$(realpath "$1")"
work="$(mktemp -d "${TMPDIR:-/tmp}/kly-smoke.XXXXXX")"
[[ "${KLY_SMOKE_KEEP:-0}" == 1 ]] || trap 'chmod -R u+w "$work" 2>/dev/null; rm -rf "$work"' EXIT
echo "smoke: unpacking into $work"
case "$src" in
    *.zip) (cd "$work" && unzip -q "$src") && tree="$(ls -d "$work"/Klytotech-*)" ;;
    *.AppImage)
        cp "$src" "$work/k.AppImage" && chmod +x "$work/k.AppImage"
        (cd "$work" && ./k.AppImage --appimage-extract >/dev/null)
        tree="$work/squashfs-root/usr" ;;
    *) cp -a "$src" "$work/tree" && tree="$work/tree" ;;
esac
python3 "$here/check-tree.py" "$tree"

# A user's environment: nothing from the developer's.
mkdir -p "$work/home" "$work/bin"
for t in sh bash env cat ls mkdir rm cp mv uname readlink dirname sed grep true; do
    p="$(command -v "$t" || true)"
    [[ -n "$p" ]] && ln -s "$p" "$work/bin/$t"
done
userenv=(env -i HOME="$work/home" PATH="$work/bin" LANG=C.UTF-8 TMPDIR="$work"
         XDG_CONFIG_HOME="$work/home/.config" XDG_CACHE_HOME="$work/home/.cache" KLY_HEADLESS=1)
if "${userenv[@]}" sh -c 'command -v zig || command -v slangc' >/dev/null 2>&1; then
    echo "smoke: zig or slangc is visible to the test" >&2; exit 1
fi
capped=()
max="${KLY_TEST_MEMORY_MAX:-4G}"
if [[ "$max" != 0 ]] && command -v systemd-run >/dev/null 2>&1 && systemd-run --user --scope -q -p MemoryMax=16M true >/dev/null 2>&1; then
    capped=(systemd-run --user --scope -q -p MemoryMax="$max" -p MemorySwapMax=512M)
fi
version="$(grep -oE '^    \.version = "[^"]+"' "$root/build.zig.zon" | grep -oE '[0-9][^"]*')"
for p in "$tree/bin/klyto-editor" "$tree/bin/klyto-build" "$tree/players/x86_64-linux/klyto-player"; do
    out="$("${userenv[@]}" "$p" --version)"
    echo "smoke: $out"
    [[ "$out" == *" $version" ]] || { echo "smoke: $p --version says '$out', want $version" >&2; exit 1; }
done
start=$SECONDS
"${capped[@]}" "${userenv[@]}" "$tree/bin/klyto-editor" --self-test "$work/selftest"
echo "smoke: passed in $((SECONDS - start)) s"
