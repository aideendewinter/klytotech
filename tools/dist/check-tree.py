#!/usr/bin/env python3
"""Checks an install tree from `zig build dist` (layout, and on Windows the
executables' PE headers) without running anything:

    python3 tools/dist/check-tree.py TREE

Linux trees: every file the editor looks up is there, programs are
executable ELF files that need at most glibc 2.28 (slangc: 2.34), no
symlinks. Windows trees: the same files, the editor and the players are
GUI-subsystem programs (no console window), klyto-build and klyto-drive
console ones,
each with an icon and version resource and a manifest. Exits 1 with the
problems listed."""
import os, re, struct, sys

tree = sys.argv[1]
problems = []
win = os.path.exists(os.path.join(tree, "bin", "klyto-editor.exe"))
exe = ".exe" if win else ""

def need(rel, kind="file"):
    p = os.path.join(tree, rel)
    ok = os.path.isdir(p) if kind == "dir" else os.path.isfile(p)
    if not ok:
        problems.append(f"missing {kind}: {rel}")
    return ok

for rel in [f"bin/klyto-editor{exe}", f"bin/klyto-build{exe}", f"bin/klyto-drive{exe}",
            "players/x86_64-linux/klyto-player", "players/x86_64-windows/klyto-player.exe",
            f"toolchain/zig/zig{exe}", "toolchain/zig/LICENSE",
            f"toolchain/slang/bin/slangc{exe}",
            "include/kly/script.h", "include/kly/runtime.h",
            "share/klytotech/licenses/LICENSE", "share/klytotech/licenses/LINKING-EXCEPTION",
            "share/klytotech/licenses/third-party/README.txt", "share/klytotech/licenses/third-party/font_inter.txt",
            "share/klytotech/character/humanoid.kcbase",
            "share/klytotech/blender/blend_export.py", "share/klytotech/blender/klytotech_kanim/__init__.py",
            "share/klytotech/packs/CREDITS.md", "share/klytotech/packs/kit/pack.kdl",
            "share/klytotech/packs/kit/assets/kit/wall.gltf", "share/klytotech/packs/kit/tilesets/interior.ktiles",
            "share/klytotech/packs/kaykit-furniture/pack.kdl", "share/klytotech/packs/kaykit-medieval/pack.kdl",
            "share/klytotech/packs/kaykit-furniture/assets/thirdparty/kaykit_furniture/LICENSE.txt",
            "examples/jac/project.kproj", "examples/jac/CREDITS.md",
            "examples/jac/assets/thirdparty/kaykit_furniture/LICENSE.txt",
            "licenses/LICENSE", "licenses/LINKING-EXCEPTION", "licenses/THIRD-PARTY-NOTICES.txt",
            "licenses/third-party/imgui.txt", "licenses/third-party/zig/LICENSE.txt",
            "licenses/third-party/slang/LICENSE.txt",
            "README.md", "CHANGELOG.md", "CREDITS.md", "LICENSE", "LINKING-EXCEPTION"]:
    need(rel)
if win:
    for rel in ["toolchain/slang/bin/slang-compiler.dll", "toolchain/slang/bin/slang-glslang.dll",
                "share/klytotech/icons/klytotech.ico"]:
        need(rel)
else:
    for rel in ["toolchain/slang/lib/libslang-compiler.so.0.2026.21", "toolchain/slang/lib/libslang-glslang-2026.21.so",
                "share/applications/dev.klytotech.Editor.desktop", "share/klytotech/icons/klytotech.png"]:
        need(rel)
for bad in ["examples/jac/gen_jac.c", "toolchain/zig/doc", "toolchain/slang/lib/libslang-llvm.so",
            "toolchain/slang/bin/slang-llvm.dll", "examples/jac/.klyto"]:
    if os.path.exists(os.path.join(tree, bad)):
        problems.append(f"should not ship: {bad}")
if os.path.exists(os.path.join(tree, "examples/jac/gen_jac.c")):
    pass

for d, dirs, names in os.walk(tree):
    for n in dirs + names:
        if os.path.islink(os.path.join(d, n)):
            problems.append(f"symlink: {os.path.relpath(os.path.join(d, n), tree)}")

# ---- ELF: executable, glibc floor ----
def glibc_max(path):
    data = open(path, "rb").read()
    vers = [tuple(int(x) for x in m.group(1).decode().split(".")) for m in re.finditer(rb"GLIBC_(2\.[0-9]+(?:\.[0-9]+)?)\x00", data)]
    return max(vers) if vers else None

def check_elf(rel, floor):
    p = os.path.join(tree, rel)
    if not os.path.isfile(p):
        return
    if open(p, "rb").read(4) != b"\x7fELF":
        problems.append(f"not an ELF file: {rel}")
    if not os.access(p, os.X_OK) and not rel.endswith(".so") and ".so." not in rel:
        problems.append(f"not executable: {rel}")
    v = glibc_max(p)
    if v and v > floor:
        problems.append(f"{rel} needs glibc {'.'.join(map(str, v))} (floor {'.'.join(map(str, floor))})")

check_elf("players/x86_64-linux/klyto-player", (2, 28))
if not win:
    for rel in ["bin/klyto-editor", "bin/klyto-build", "bin/klyto-drive"]:
        check_elf(rel, (2, 28))
    check_elf("toolchain/slang/bin/slangc", (2, 34))
    check_elf("toolchain/zig/zig", (2, 28))

# ---- PE: subsystem, resources ----
def pe_info(path):
    d = open(path, "rb").read()
    if d[:2] != b"MZ":
        return None
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    if d[pe:pe + 4] != b"PE\0\0":
        return None
    opt = pe + 24
    magic = struct.unpack_from("<H", d, opt)[0]
    subsystem = struct.unpack_from("<H", d, opt + 68)[0]
    dirs = opt + (112 if magic == 0x20B else 96)
    rsrc_size = struct.unpack_from("<I", d, dirs + 2 * 8 + 4)[0]
    return subsystem, rsrc_size, b"activeCodePage" in d or b"a\0c\0t\0i\0v\0e\0C\0o\0d\0e\0P\0a\0g\0e" in d

for rel, gui in [(f"bin/klyto-editor{exe}", True), (f"bin/klyto-build{exe}", False), (f"bin/klyto-drive{exe}", False),
                 ("players/x86_64-windows/klyto-player.exe", True)]:
    if not rel.endswith(".exe"):
        continue
    p = os.path.join(tree, rel)
    if not os.path.isfile(p):
        continue
    info = pe_info(p)
    if not info:
        problems.append(f"not a PE file: {rel}")
        continue
    sub, rsrc, manifest = info
    want = 2 if gui else 3
    if sub != want:
        problems.append(f"{rel}: subsystem {sub}, want {'GUI (2)' if gui else 'console (3)'}")
    if not rsrc:
        problems.append(f"{rel}: no resources (icon, version)")
    if not manifest:
        problems.append(f"{rel}: no manifest with the UTF-8 code page")

size = 0
for d, _, names in os.walk(tree):
    for n in names:
        size += os.path.getsize(os.path.join(d, n))
print(f"{tree}: {size / 1e6:.0f} MB")
for p in problems:
    print("problem:", p)
sys.exit(1 if problems else 0)
