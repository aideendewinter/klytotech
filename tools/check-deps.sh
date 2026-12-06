#!/usr/bin/env bash
# Downloads every package in build.zig.zon (lazy and per-platform ones
# included, and the dependencies those packages declare in turn) and reports
# what would stop it unpacking or building on some host as a normal user:
#
#   symlinks and hard links  creating a symlink on Windows needs admin rights
#                            or Developer Mode, so `zig build` fails to unpack
#   Windows-reserved names   CON, PRN, AUX, NUL, COM0-9, LPT0-9, with or
#                            without an extension ("aux.c" too)
#   invalid characters       < > : " | ? * \ and control characters
#   trailing dots or spaces  dropped by Windows, so the file is lost
#   case collisions          paths equal ignoring case (Windows, macOS)
#
# and warns (without failing) about long paths: a path that, inside
# zig-pkg/<hash>/ under a typical Windows checkout, passes 260 characters.
# Zig unpacks those (checked with 268), but other Windows tools may not.
#
# Content packs (art, models, textures, sounds: dependencies named art_*)
# also need a row in the license table below, and fail unless it names a
# license we accept for content (CC0 or CC-BY: never share-alike,
# non-commercial or no-derivatives, never unknown) and the package's own
# license file says so. Each is credited in CREDITS.md.
#
# Packages fetched only on hosts that create symlinks freely (the Linux Slang
# release) may hold symlinks; see `host_only` below.
#
# Every package also needs its third-party notice (notice_check below).
#
# Exits 1 if any problem is found. Needs curl, git and python3.
#
#   tools/check-deps.sh [build.zig.zon]
#
# KLY_CHECK_DEPS_DIR keeps the downloads there (default: a temporary
# directory, removed afterwards). KLY_CHECK_DEPS_PREFIX is the length of the
# directory a package unpacks into that the long-path check assumes
# (default 120: C:\Users\<name>\source\repos\<project>\zig-pkg\<hash>\).
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
zon="${1:-$root/build.zig.zon}"
for tool in curl git python3; do
    command -v "$tool" >/dev/null 2>&1 || { echo "error: $tool not found" >&2; exit 1; }
done
if [[ -n "${KLY_CHECK_DEPS_DIR:-}" ]]; then
    work="$KLY_CHECK_DEPS_DIR"
    mkdir -p "$work"
else
    work="$(mktemp -d)"
fi
script="$(mktemp)"
trap 'rm -f "$script"; [[ -n "${KLY_CHECK_DEPS_DIR:-}" ]] || rm -rf "$work"' EXIT

cat > "$script" <<'EOF'
import hashlib, os, re, stat, subprocess, sys, tarfile, zipfile

zon_path, work, prefix = sys.argv[1], sys.argv[2], int(sys.argv[3])
MAX_PATH = 260
RESERVED = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"}
RESERVED |= {f"{d}{i}" for d in ("COM", "LPT") for i in list("0123456789") + ["\u00b9", "\u00b2", "\u00b3"]}
BAD_CHARS = set('<>:"|?*\\') | {chr(c) for c in range(32)}
# Packages build_deps.zig fetches only on one kind of host, and that host.
host_only = {"slang_linux_x86_64": "linux"}

# Content packs: license (SPDX), the page it was checked on when the pack
# was added, the package's license file and text that file must contain.
CONTENT_LICENSES = {
    "art_kaykit_furniture_bits": ("CC0-1.0", "https://kaylousberg.itch.io/furniture-bits",
                                  "addons/kaykit_furniture_bits/Assets/LICENSE.txt", "publicdomain/zero/1.0"),
    "art_kaykit_medieval_hexagon": ("CC0-1.0", "https://kaylousberg.itch.io/kaykit-medieval-hexagon",
                                    "addons/kaykit_medieval_hexagon_pack/LICENSE.txt", "publicdomain/zero/1.0"),
    # assets only; the repository's code (AGPL) is not built or copied
    "art_makehuman": ("CC0-1.0", "https://github.com/makehumancommunity/makehuman",
                      "LICENSE.ASSETS.md", "cc01.0universal"),
    "art_makehuman_faceunits": ("CC0-1.0", "https://github.com/makehumancommunity/extra-targets",
                                "LICENSE", "cc01.0universal"),
    "art_makehuman_system": ("CC0-1.0", "https://github.com/Makehuman-2/MH2_Asset_Repository_CCO",
                             "README", "alloftheseassetsarecc0"),
}
ACCEPTED = {"CC0-1.0", "CC-BY-3.0", "CC-BY-4.0"}
REFUSED_TEXT = ("sharealike", "share-alike", "noncommercial", "non-commercial", "noderivatives", "-sa/", "-nc/", "-nd/")

def license_check(name, path):
    """Problems with a content pack's license; none for other packages."""
    if not name.startswith("art_"):
        return []
    row = CONTENT_LICENSES.get(name)
    if not row:
        return ["content pack without a row in the license table (tools/check-deps.sh)"]
    spdx, page, file, phrase = row
    out = []
    if spdx not in ACCEPTED:
        out.append(f"license {spdx} is not accepted for content (only {', '.join(sorted(ACCEPTED))})")
    text = read_member(path, file) if path else None
    if text is None:
        out.append(f"license file {file} not found in the package")
    else:
        low = text.lower().replace(" ", "")
        if phrase.lower() not in low:
            out.append(f"{file} does not say {phrase!r}")
        for bad in REFUSED_TEXT:
            if bad in low:
                out.append(f"{file} mentions {bad!r}")
    return out

# Third-party notices (build.zig): every package of build.zig.zon is either
# shipped with a notice (player_licenses: linked into games; editor_notices:
# linked into the editor; their licence file must be in the package), a
# bundled tool whose notices `zig build dist` copies (dist_zig, dist_slang),
# a content pack (CREDITS.md, above) or used by tests only.
TEST_ONLY = {"source_sans", "noto_sans_arabic", "noto_sans_hebrew"}
build_zig = open(os.path.join(os.path.dirname(os.path.abspath(zon_path)), "build.zig")).read()

def table(name):
    m = re.search(r"const " + name + r" = \.\{(.*?)\};", build_zig, re.S)
    return re.findall(r'\.\{ "([^"]+)", "([^"]+)"', m.group(1)) if m else []

NOTICES = dict(table("player_licenses") + table("editor_notices"))
BUNDLED = {n for _, n in table("dist_zig") + table("dist_slang")}

def notice_check(name, path):
    """Problems with a package's third-party notice (top-level packages)."""
    if name.startswith("art_") or name in TEST_ONLY or name in BUNDLED:
        return []
    if name not in NOTICES:
        return ["no third-party notice: add it to player_licenses or editor_notices in build.zig "
                "(or to TEST_ONLY in tools/check-deps.sh if nothing ships it)"]
    if path and read_member(path, NOTICES[name]) is None:
        return [f"licence file {NOTICES[name]} (build.zig) not found in the package"]
    return []

def deps_of(zon_text):
    """(name, url) of each dependency in a build.zig.zon."""
    out = []
    for m in re.finditer(r'\.(@"[^"]+"|[A-Za-z_][A-Za-z0-9_]*)\s*=\s*\.\{([^{}]*)\}', zon_text):
        url = re.search(r'\.url\s*=\s*"([^"]+)"', m.group(2))
        if url:
            out.append((m.group(1).strip('@"'), url.group(1)))
    return out

def download(url):
    key = hashlib.sha256(url.encode()).hexdigest()[:16]
    path = os.path.join(work, key + "-" + os.path.basename(url.split("?")[0].split("#")[0]))
    if not os.path.exists(path):
        subprocess.run(["curl", "-fsSL", "--retry", "5", "--retry-all-errors", "-o", path + ".part", url], check=True)
        os.rename(path + ".part", path)
    return path

def entries_archive(path):
    """(path, kind) for each member; kind is file, dir, symlink or hardlink."""
    out = []
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as z:
            for i in z.infolist():
                mode = i.external_attr >> 16
                if stat.S_ISLNK(mode):
                    kind = "symlink"
                elif i.is_dir():
                    kind = "dir"
                else:
                    kind = "file"
                out.append((i.filename.rstrip("/"), kind))
    else:
        with tarfile.open(path) as t:
            for m in t:
                if m.type in (tarfile.XHDTYPE, tarfile.XGLTYPE):
                    continue
                kind = ("symlink" if m.issym() else "hardlink" if m.islnk()
                        else "dir" if m.isdir() else "file")
                out.append((m.name.rstrip("/"), kind))
    out = [(p[2:] if p.startswith("./") else p, k) for p, k in out if p not in ("", ".", "./")]
    # Zig uses a single top-level directory as the package root.
    tops = {p.split("/")[0] for p, _ in out}
    if len(tops) == 1 and any("/" in p for p, _ in out):
        top = tops.pop()
        out = [(p[len(top) + 1:], k) for p, k in out if p != top]
    return out

def entries_git(url):
    repo, _, rev = url[len("git+"):].partition("#")
    d = os.path.join(work, "git-" + hashlib.sha256(url.encode()).hexdigest()[:16])
    if not os.path.isdir(d):
        subprocess.run(["git", "init", "-q", d], check=True)
        subprocess.run(["git", "-C", d, "fetch", "-q", "--depth", "1", repo, rev or "HEAD"], check=True)
    ls = subprocess.run(["git", "-C", d, "ls-tree", "-r", "-t", "-z", "FETCH_HEAD"],
                        check=True, capture_output=True).stdout.decode()
    out = []
    for line in filter(None, ls.split("\0")):
        meta, name = line.split("\t", 1)
        mode = meta.split()[0]
        kind = {"120000": "symlink", "040000": "dir", "160000": "submodule"}.get(mode, "file")
        out.append((name, kind))
    return out, d

def read_member(path, name):
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as z:
            for i in z.infolist():
                if i.filename.split("/", 1)[-1] == name or i.filename == name:
                    return z.read(i).decode()
    else:
        with tarfile.open(path) as t:
            for m in t:
                if m.isfile() and (m.name.split("/", 1)[-1] == name or m.name == name):
                    return t.extractfile(m).read().decode()
    return None

def check(name, entries):
    problems, warnings = [], []
    seen = {}
    for p, kind in entries:
        if kind in ("symlink", "hardlink") and host_only.get(name) not in ("linux", "macos"):
            problems.append(f"{kind}: {p}")
        for comp in p.split("/"):
            base = comp.split(".")[0].rstrip(" ").upper()
            if base in RESERVED:
                problems.append(f"Windows-reserved name: {p}")
            if set(comp) & BAD_CHARS:
                problems.append(f"character invalid on Windows: {p!r}")
            if comp.endswith((".", " ")) and comp not in (".", ".."):
                problems.append(f"trailing dot or space: {p!r}")
        if prefix + len(p) > MAX_PATH:
            warnings.append(f"long path ({len(p)} + {prefix} > {MAX_PATH}): {p}")
        low = p.lower()
        if low in seen and seen[low] != p:
            problems.append(f"paths differ only by case: {seen[low]} / {p}")
        seen.setdefault(low, p)
    return sorted(set(problems)), sorted(set(warnings))

with open(zon_path) as f:
    queue = [(name, url, "build.zig.zon") for name, url in deps_of(f.read())]
done, failed = set(), 0
while queue:
    name, url, parent = queue.pop(0)
    if url in done:
        continue
    done.add(url)
    if url.startswith("git+"):
        entries, d = entries_git(url)
        sub = subprocess.run(["git", "-C", d, "show", "FETCH_HEAD:build.zig.zon"],
                             capture_output=True).stdout.decode() or None
        path = None
    else:
        path = download(url)
        entries = entries_archive(path)
        sub = read_member(path, "build.zig.zon") if ("build.zig.zon", "file") in entries else None
    problems, warnings = check(name, entries)
    problems += license_check(name, path)
    if parent == "build.zig.zon":
        problems += notice_check(name, path)
    if name in CONTENT_LICENSES:
        note_license = f", content: {CONTENT_LICENSES[name][0]}"
    else:
        note_license = ""
    via = "" if parent == "build.zig.zon" else f" (via {parent})"
    note = f", fetched on {host_only[name]} hosts only" if name in host_only else ""
    print(f"{'FAIL' if problems else 'ok  '} {name}{via}: {len(entries)} entries{note}{note_license}")
    for p in problems:
        print(f"       {p}")
    if warnings:
        print(f"       warning: {len(warnings)} long paths, the longest: {max(warnings, key=len)}")
    failed += bool(problems)
    if sub:
        queue += [(n, u, name) for n, u in deps_of(sub)]
print(f"{len(done)} packages checked, {failed} with problems")
sys.exit(1 if failed else 0)
EOF

python3 -I "$script" "$zon" "$work" "${KLY_CHECK_DEPS_PREFIX:-120}"
