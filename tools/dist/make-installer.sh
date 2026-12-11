#!/usr/bin/env bash
# Builds the Windows installer from a Windows install tree:
#
#   tools/dist/make-installer.sh TREE OUTDIR
#
# Runs Inno Setup's compiler: $ISCC, else ISCC.exe on PATH, else Inno
# Setup 6 in Program Files (GitHub's Windows runners have it). On WSL a
# Windows ISCC.exe runs through interop (from a Windows drive: run from a
# \\wsl$ path it can't load its preprocessor, ISPP.dll, and rejects /D);
# elsewhere on Linux, wine (when installed) runs it. With KLY_SIGN_CMD set
# (a command taking the file to sign as its last argument, e.g. `signtool
# sign /f k.pfx /p ... /fd sha256 /tr http://timestamp.digicert.com /td
# sha256`), the installer and its uninstaller are signed while they are
# built.
set -euo pipefail
tree="$1"
out="$2"
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
version="$(grep -oE '^    \.version = "[^"]+"' "$root/build.zig.zon" | grep -oE '[0-9]+\.[0-9]+\.[0-9]+[^"]*')"
mkdir -p "$out"

iscc="${ISCC:-}"
if [[ -z "$iscc" ]]; then
    for c in ISCC.exe iscc "/c/Program Files (x86)/Inno Setup 6/ISCC.exe" "/c/Program Files/Inno Setup 7/ISCC.exe" \
             "/mnt/c/Program Files (x86)/Inno Setup 6/ISCC.exe" "/mnt/c/Program Files/Inno Setup 7/ISCC.exe"; do
        if command -v "$c" >/dev/null 2>&1 || [[ -f "$c" ]]; then iscc="$c"; break; fi
    done
fi
if [[ -z "$iscc" ]]; then
    echo "make-installer: no Inno Setup compiler (set ISCC=/path/to/ISCC.exe)" >&2
    exit 1
fi

# Paths as the compiler sees them: Windows paths for a Windows ISCC.exe.
winpath() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"
    elif command -v wslpath >/dev/null 2>&1 && [[ "$iscc" == *.exe ]]; then wslpath -w "$1"
    elif command -v winepath >/dev/null 2>&1; then winepath -w "$1"
    else echo "$1"; fi
}
run=("$iscc")
if [[ "$(uname -s)" == Linux && "$iscc" == *.exe ]] && ! grep -qi microsoft /proc/version 2>/dev/null; then run=(wine "$iscc"); fi
args=("/DTree=$(winpath "$(cd "$tree" && pwd)")" "/DVersion=$version" "/DOutDir=$(winpath "$(cd "$out" && pwd)")" /Q)
if [[ -n "${KLY_SIGN_CMD:-}" ]]; then args+=(/DSign "/Skly=$KLY_SIGN_CMD \$f"); fi
# Git Bash (MSYS) would turn /DSign and /Q into paths (C:/Program Files/Git/DSign).
MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*' "${run[@]}" "${args[@]}" "$(winpath "$here/windows/klytotech.iss")"
echo "wrote $out/Klytotech-$version-windows-x64-setup.exe"
