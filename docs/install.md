# Installing Klytotech

Klytotech comes as an installer for Windows, a portable `.zip` for
Windows and an AppImage for Linux, from the
[releases page](https://github.com/aideendewinter/klytotech/releases) and
[klytotech.dev](https://klytotech.dev/download). Each download has
everything you need to make a game: the editor, the compiler that builds
your scripts and your game (Zig), the shader compiler (Slang), the players
your game runs on for Windows and Linux, the example project and starter
art. You don't need Visual Studio, a Vulkan SDK or administrator rights.

## What you need

- **Windows 10 or 11**, 64-bit (x86_64), or **Linux** x86_64: Ubuntu
  22.04, Debian 12, Fedora 36 or later (glibc 2.34 and libstdc++ from GCC
  11 for the editor's shader compiler; games you build run on glibc 2.28
  and later).
- **A graphics card with a Vulkan 1.3 driver**: NVIDIA (driver 525 or
  later), AMD (Adrenalin 23 or later on Windows, Mesa RADV 23 or later on
  Linux), Intel (Arc, or Iris Xe with a current driver; Mesa ANV on
  Linux). Update your graphics driver before you start: an old driver is
  the usual reason the editor says it found no Vulkan device. On Linux,
  install your distribution's Vulkan driver package
  (`mesa-vulkan-drivers` on Debian and Ubuntu, `vulkan-radeon` /
  `vulkan-intel` on Arch) or NVIDIA's driver.
- About 1.5 GB of disk for the editor, more for your projects.

## Windows

### The installer

1. Download `Klytotech-1.0.1-windows-x64-setup.exe`. If your browser
   warns that the file "isn't commonly downloaded", choose **Keep**.
2. Run it. **Windows SmartScreen** shows *"Windows protected your PC"*:
   Klytotech is signed with its own certificate rather than one bought
   from a certificate authority, so SmartScreen doesn't know it. Click
   **More info**, check that the publisher is *Klytotech*, then click
   **Run anyway**. (To check the download first, see
   [Checking your download](#checking-your-download).)
3. The installer installs for your user only (into
   `%LOCALAPPDATA%\Programs\Klytotech`), so it asks for no administrator
   rights. It adds a Start menu entry and an optional desktop shortcut,
   and makes `.kproj` project files open in the editor.

Uninstall from **Settings > Apps > Installed apps > Klytotech**, or with
`unins000.exe` in the install folder. Your projects, in
`Documents\Klytotech Projects`, and your preferences, in
`%APPDATA%\Klytotech`, are kept.

### The portable .zip

Unzip `Klytotech-1.0.1-windows-x64.zip` anywhere you can write to (not
into `C:\Program Files`) and run `bin\klyto-editor.exe`. Nothing is
installed; delete the folder to remove it. SmartScreen may warn the first
time you run it: **More info**, then **Run anyway**, as above. If Windows
marks the extracted files as downloaded ("blocked"), right-click the zip,
choose **Properties**, tick **Unblock** and extract it again.

## Linux

1. Download `Klytotech-1.0.1-x86_64.AppImage`.
2. Make it executable and run it: tick *Allow executing file as program*
   in your file manager's properties and double-click it, or

   ```sh
   chmod +x Klytotech-1.0.1-x86_64.AppImage
   ./Klytotech-1.0.1-x86_64.AppImage
   ```

   AppImages need FUSE 2: if it says `libfuse.so.2` is missing, install
   `libfuse2` (Ubuntu 22.04, Debian) or `libfuse2t64` (Ubuntu 24.04), or
   run it with `--appimage-extract-and-run`.
3. For a menu entry, use an AppImage integration tool (Gear Lever,
   AppImageLauncher), or extract it (`--appimage-extract`) and copy
   `squashfs-root/usr/share/applications/dev.klytotech.Editor.desktop`
   into `~/.local/share/applications/`.

Your projects go to `~/Documents/Klytotech Projects` (or `~/Klytotech
Projects`), your preferences to `~/.config/klytotech`.

## Checking your download

Every release lists the SHA-256 checksum of each file in
`SHA256SUMS.txt`, and the Windows files are signed with the Klytotech
code-signing certificate, whose thumbprint is published on the releases
page and on klytotech.dev.

**Checksum, Windows (PowerShell):**

```powershell
Get-FileHash .\Klytotech-1.0.1-windows-x64-setup.exe -Algorithm SHA256
```

Compare the `Hash` it prints with the line for that file in
`SHA256SUMS.txt` (the case doesn't matter).

**Checksum, Linux:**

```sh
sha256sum -c SHA256SUMS.txt --ignore-missing
```

**Signature, Windows (PowerShell):**

```powershell
$sig = Get-AuthenticodeSignature .\Klytotech-1.0.1-windows-x64-setup.exe
$sig.SignerCertificate.Subject
$sig.SignerCertificate.Thumbprint
```

The subject must be `CN=Klytotech, O=Klytotech` and the thumbprint must be

```
1B0D72C0C03994D96CF1E773544A462936C348F2
```

(also published with each release; the certificate is valid until
December 2031). `$sig.Status` says `UnknownError` (or "not trusted"):
that is expected for a self-signed certificate, because Windows has no
authority vouching for it. The thumbprint check is what tells you the file
was signed by Klytotech's key. To do the same with the published
certificate file, `tools/dist/verify-signature.ps1` in the source checks
the signature, the thumbprint and the checksum together.

If you'd rather Windows trust the certificate (so `Status` says `Valid`),
you can import `klytotech-signing.crt` into your user's *Trusted People*
store; you don't need to for Klytotech to run.

## First steps

The welcome screen offers **Open the Example**: *Jac's First Session*, the
game the manual's walkthrough rebuilds. It opens as your own copy in your
projects folder, so you can change it freely; press **F5** to play it.

**New Project** makes a project from a template (Empty, First Person or
Third Person), with the starter content you tick copied in: the example's
architecture kit and tilesets, and the CC0 KayKit art packs. **File > Add
Starter Content...** adds packs later. **Help > About Klytotech** shows
the version, the licences and the credits.

Gameplay is written as [component scripts](scripting.md):
**Add Component > New Script...** in the Inspector makes one.

When your game is ready, **File > Build Game...** makes a folder for
Windows or Linux that players run without installing anything
([building your game](building.md)).

## Troubleshooting

- **"No Vulkan device"**: update the graphics driver (see
  [What you need](#what-you-need)). On a laptop with two graphics cards,
  make sure the dedicated card's driver is installed.
- **Check the install**: `klyto-editor --self-test DIR` (on Windows,
  `bin\klyto-editor.exe --self-test %TEMP%\kly-selftest` from a terminal)
  opens the example, builds and plays it, builds the game and runs it,
  and prints a line per step. On Linux run the AppImage with
  `--self-test /tmp/kly-selftest`.
- **Logs**: a game build's log is in your project's `.klyto/build/`.

## What's installed

The installer, the zip and the AppImage (under `usr/`) hold the same
folder. The programs find everything in it relative to their own
location, so the folder can live anywhere; nothing is written into it
while you work.

```
bin/                       klyto-editor, klyto-build (command-line game builds)
extensions/                editor extensions loaded at startup
include/kly/               the engine headers your scripts and modules use
players/x86_64-linux/      the game player for each system you can build for
players/x86_64-windows/
toolchain/zig/             Zig 0.17.1: compiles scripts, modules and games
toolchain/slang/           slangc: compiles shader graphs
examples/jac/              the example project (opened as a copy)
share/klytotech/packs/     starter content (File > Add Starter Content)
share/klytotech/licenses/  the licences every game build ships
share/klytotech/character/ the character creator's generated base
share/klytotech/blender/   the Blender helpers (Help > Open Blender Scripts Folder):
                           blend_export.py, the .kanim add-on, parts/ (the part scripts)
licenses/                  Klytotech's licence and every third-party notice
README.md, CHANGELOG.md, CREDITS.md, LICENSE, LINKING-EXCEPTION
```

What the editor writes goes to your user folders: preferences, recent
projects and window layouts to `%APPDATA%\Klytotech` or
`~/.config/klytotech`, projects to `Documents\Klytotech Projects`, the
script compiler's cache to Zig's usual cache folder, and each project's
own caches to its `.klyto/` folder.

To build Klytotech itself from source, see
[getting-started.md](getting-started.md#building-klytotech-from-source).
