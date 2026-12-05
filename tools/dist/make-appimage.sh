#!/usr/bin/env bash
# Packs a Linux install tree (zig build dist -Ddist -Dtarget=x86_64-linux)
# into an AppImage:
#
#   tools/dist/make-appimage.sh TREE OUT.AppImage
#
# The tree becomes the AppDir's usr/ (the editor finds everything relative
# to usr/bin), with AppRun, the desktop entry and the icon at the top.
# appimagetool and the AppImage runtime are downloaded into
# $KLY_DIST_TOOLS (default: ~/.cache/klytotech-dist-tools), never
# installed; set APPIMAGETOOL to use another appimagetool.
set -euo pipefail
tree="$(cd "$1" && pwd)"
out="$2"
here="$(cd "$(dirname "$0")" && pwd)"
tools="${KLY_DIST_TOOLS:-${XDG_CACHE_HOME:-$HOME/.cache}/klytotech-dist-tools}"
mkdir -p "$tools"
tool="${APPIMAGETOOL:-$tools/appimagetool-1.9.0-x86_64.AppImage}"
runtime="$tools/runtime-x86_64"
if [[ ! -x "$tool" ]]; then
    curl -fsSL --retry 5 -o "$tool.part" https://github.com/AppImage/appimagetool/releases/download/1.9.0/appimagetool-x86_64.AppImage
    chmod +x "$tool.part" && mv "$tool.part" "$tool"
fi
if [[ ! -f "$runtime" ]]; then
    curl -fsSL --retry 5 -o "$runtime.part" https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-x86_64
    mv "$runtime.part" "$runtime"
fi

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
# appimagetool refuses to run without desktop-file-validate (package
# desktop-file-utils; CI installs it): without it, the entry goes unchecked.
if ! command -v desktop-file-validate > /dev/null; then
    echo "make-appimage: desktop-file-validate not found (desktop-file-utils): the desktop entry isn't validated" >&2
    mkdir -p "$work/bin"
    printf '#!/bin/sh\nexit 0\n' > "$work/bin/desktop-file-validate"
    chmod +x "$work/bin/desktop-file-validate"
    PATH="$work/bin:$PATH"
fi
app="$work/Klytotech.AppDir"
mkdir -p "$app"
cp -a "$tree" "$app/usr"
cat > "$app/AppRun" <<'RUN'
#!/bin/sh
# Klytotech's AppImage: the editor, with the install tree under usr/.
here="$(dirname "$(readlink -f "$0")")"
exec "$here/usr/bin/klyto-editor" "$@"
RUN
chmod +x "$app/AppRun"
cp "$here/linux/klytotech.desktop" "$app/dev.klytotech.Editor.desktop"
cp "$here/icons/klytotech-256.png" "$app/klytotech.png"
cp "$here/icons/klytotech-256.png" "$app/.DirIcon"
mkdir -p "$app/usr/share/icons/hicolor/256x256/apps" "$app/usr/share/metainfo"
cp "$here/icons/klytotech-256.png" "$app/usr/share/icons/hicolor/256x256/apps/klytotech.png"

# --appimage-extract-and-run: works without FUSE (CI containers).
ARCH=x86_64 "$tool" --appimage-extract-and-run --no-appstream --runtime-file "$runtime" "$app" "$out"
echo "wrote $out ($(du -h "$out" | cut -f1))"
