---
title: Install and run the example
summary: Install the Klytotech editor on Windows or Linux, open the example game and play it.
time: 10 minutes
needs: Windows 10 or 11, or a 64-bit Linux desktop; a graphics card with a Vulkan 1.3 driver
platforms: Windows x86_64, Linux x86_64
---

In this guide you install the editor, open *Jac's First Session* (the
example game the rest of the manual builds on) and play it. Everything
comes in one download: the editor, the compiler that builds your scripts,
the shader compiler, the players your finished game runs on, the example
and some starter art. You don't need Visual Studio, a Vulkan SDK or
administrator rights.

:::shot editor
The editor on the example project: the Entrance Hall in the viewport, the Outliner on the left, the Inspector on the right and the Build panel below
caption: The example open in the editor.
:::

## Before you start

- **Windows 10 or 11** (64-bit), or **Linux** x86_64: Ubuntu 22.04,
  Debian 12, Fedora 36 or later.
- **A graphics card with a Vulkan 1.3 driver**: NVIDIA (driver 525 or
  later), AMD (Adrenalin 23 or later on Windows, Mesa RADV 23 or later on
  Linux) or Intel (Arc, or Iris Xe with a current driver). Update your
  graphics driver first: an old driver is the usual reason the editor
  says it found no Vulkan device. On Linux, install your distribution's
  Vulkan driver package (`mesa-vulkan-drivers` on Debian and Ubuntu,
  `vulkan-radeon` or `vulkan-intel` on Arch) or NVIDIA's driver.
- About 1.5 GB of free disk for the editor, plus room for your projects.

Downloads are on the
[releases page](https://github.com/aideendewinter/klytotech/releases) and
at [klytotech.dev](https://klytotech.dev/download).

## Install on Windows

You can use the installer (recommended) or a portable `.zip`.

### The installer

:::steps
### Download the installer
Download `Klytotech-1.0.0-windows-x64-setup.exe`. If your browser says the
file "isn't commonly downloaded", choose **Keep**.

### Run it
Double-click the file. Windows SmartScreen shows *"Windows protected your
PC"*, because Klytotech is signed with its own certificate rather than one
bought from a certificate authority. Click **More info**, check that the
publisher is *Klytotech*, then click **Run anyway**. (You can check the
download first: see [Check your download](start/install#check).)

### Follow the installer
It installs for your user only, so it never asks for administrator rights.
It adds Klytotech to the Start menu, offers a desktop shortcut, and makes
`.kproj` project files open in the editor.

### Start Klytotech
Start it from the Start menu. You should see the welcome screen.
:::

To uninstall, use **Settings > Apps > Installed apps > Klytotech**. Your
projects (in `Documents\Klytotech Projects`) and your preferences stay.

### The portable .zip

Unzip `Klytotech-1.0.0-windows-x64.zip` into any folder you can write to
(not `C:\Program Files`) and run `bin\klyto-editor.exe`. Nothing is
installed: delete the folder to remove it. SmartScreen may warn the first
time; click **More info**, then **Run anyway**, as above. If Windows marks
the unzipped files as blocked, right-click the `.zip`, choose
**Properties**, tick **Unblock**, and unzip it again.

## Install on Linux

:::steps
### Download the AppImage
Download `Klytotech-1.0.0-x86_64.AppImage`.

### Make it executable
In your file manager, open the file's properties and tick *Allow
executing file as program*. Or, in a terminal:

```sh
chmod +x Klytotech-1.0.0-x86_64.AppImage
```

### Run it
Double-click it (or run `./Klytotech-1.0.0-x86_64.AppImage`). You should
see the welcome screen.
:::

AppImages need FUSE 2. If the AppImage says `libfuse.so.2` is missing,
install `libfuse2` (Ubuntu 22.04, Debian) or `libfuse2t64` (Ubuntu 24.04).
For a menu entry, use an AppImage tool such as Gear Lever or
AppImageLauncher. Your projects go to `~/Documents/Klytotech Projects`.

## Open the example

:::steps
### Press Open the Example
On the welcome screen, press **Open the Example**. The editor copies *Jac's
First Session* into your projects folder (as `Jacs-First-Session`) and
opens the copy, so you can change anything: the installed original is
never touched.

### Look around
The editor opens in the Entrance Hall, the first room of Jac's house.
Hold the **right mouse button** in the viewport and move the mouse to
look around; while you hold it, **W A S D** fly, **E** and **Q** go up
and down, and **Shift** goes faster. Click an object to select it: the
**Inspector** on the right shows its components.

### Find the other worlds
Click the world name in the toolbar's breadcrumb (*Jac's First Session ›
Main › Entrance Hall*): the example has three worlds, *Main* (the house),
*Outdoors* (the Meadow) and *Spirit* (the house as a ghost sees it).
:::

[A tour of the editor](start/editor-tour) goes through every panel.

## Play it

:::steps
### Press Play
Press **F5** (or the play button in the toolbar). The **Play** panel
shows *Preparing* while the editor saves, builds the example's scripts
and gets its art ready, then *Starting*, then *Running*. The first time
takes longest; later starts reuse what was built.

### Walk around
Move the mouse over the viewport, then walk with **W A S D** and jump
with **Space**. A short intro cutscene plays first. Walk through the
portal at the back of the hall into the Meadow.

### Stop
Press **Shift+F5** (or the stop button). Your scene is exactly as you
left it: the game ran separately, so nothing it did is kept.
:::

:::shot meadow
The Meadow: grass and flowers, trees, and the house's portal frame
caption: The Meadow, in the Outdoors world.
:::

If your game code crashes during Play, only the game stops: the editor
stays open and the **Play** panel shows what went wrong, with a
**Restart** button.

## Check your download (optional) {#check}

Every release lists the SHA-256 checksum of each file in
`SHA256SUMS.txt`, and the Windows files are signed with the Klytotech
code-signing certificate.

**Checksum on Windows** (PowerShell):

```powershell
Get-FileHash .\Klytotech-1.0.0-windows-x64-setup.exe -Algorithm SHA256
```

Compare the `Hash` it prints with that file's line in `SHA256SUMS.txt`
(upper or lower case doesn't matter).

**Checksum on Linux:**

```sh
sha256sum -c SHA256SUMS.txt --ignore-missing
```

**Signature on Windows** (PowerShell):

```powershell
$sig = Get-AuthenticodeSignature .\Klytotech-1.0.0-windows-x64-setup.exe
$sig.SignerCertificate.Subject
$sig.SignerCertificate.Thumbprint
```

The subject must be `CN=Klytotech, O=Klytotech` and the thumbprint must
be:

```text
1B0D72C0C03994D96CF1E773544A462936C348F2
```

The thumbprint is also published with each release and on klytotech.dev;
the certificate is valid until December 2031. `$sig.Status` says
`UnknownError` (or "not trusted"): that is expected for a certificate
Klytotech signs itself, because no certificate authority vouches for it.
The thumbprint is what tells you the file was signed with Klytotech's key.

## Troubleshooting

| You see | What to do |
| --- | --- |
| *No Vulkan device* | Update your graphics driver. On a laptop with two graphics cards, make sure the dedicated card's driver is installed. |
| *Windows protected your PC* | Click **More info**, check the publisher is *Klytotech*, then **Run anyway**. |
| `libfuse.so.2` is missing (Linux) | Install `libfuse2` (or `libfuse2t64` on Ubuntu 24.04). |
| *Play could not start* | The **Play** panel says why; **Retry** tries again. Script errors are listed in the **Problems** panel. |
| No **Open the Example** button | The editor can't find its installed example: reinstall, or run the editor from the folder the download unpacked to. |

More rough edges are listed in [Known issues](reference/known-issues).

## Build Klytotech from source instead {#wsl}

You don't need to build the engine to make games. To work on Klytotech
itself, see `docs/getting-started.md` in the source repository and
[Build steps](reference/build). On WSL with the source on a Windows
drive, Zig's cache has to live on the Linux side (`--cache-dir`).

## Next

- [A tour of the editor](start/editor-tour): every panel, and what it's for.
- [Make a new project](start/new-project): start a game of your own.
- [Key ideas](start/concepts): zones, worlds and replays, explained for game developers.
- [The full walkthrough](walkthrough/index): rebuild the example step by step.
