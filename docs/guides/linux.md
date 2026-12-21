# Install on Linux

Build and play the native Linux version from your own PAL or USA disc image. Use `DrakanPC-Builder.zip` or a Git checkout and run the Linux bootstrap directly in your terminal. The bootstrap uses native Linux tools and requires no Wine. `DrakanPC-Setup.exe` is the Windows installer and invokes the Windows build toolchain.

The Linux builder produces an x86-64 play folder at `dist/DrakanPC-linux` for PAL or `dist/DrakanPC-usa-linux` for USA. The release builder ZIP can also package your local build as an AppImage. The [Android guide](android.md) covers ARM64 and x86-64 builds from the same builder kit.

![Rynn in Surdana in the native Linux player](https://github.com/chrisvjrooyen/Drakan2PC/releases/download/site-media-20261028/linux-gameplay.jpg)

## Before you start

Use your own **PAL (SCES-500.06)** or **USA (SCUS-971.28)** release as a plain `.iso` file. The builder detects the
edition and verifies the boot executable. USA is English only. The guided builder converts Order of the Flame for the selected disc. See [USA disc support](install.md#usa-disc-support).

### Build specs (one time)

| Requirement | What you need |
| --- | --- |
| Architecture | **x86-64 Linux**; this bootstrap does not support ARM |
| Distribution | Ubuntu **22.04 or newer** is the validated environment; automatic dependency installation supports Debian/Ubuntu |
| Memory | 16 GB or more; compiling the generated game code is memory-heavy (use `--jobs 1` with less) |
| CPU | Any x86-64 CPU; more cores build faster. `--jobs` sets how many build jobs run (see below) |
| Disk space | About 10 GB free, plus your ISO |
| Network | Internet access for the source checkout, packages and pinned build tools |
| Permissions | `sudo` access if required system packages are missing |

### Game specs (to play)

| Requirement | What you need |
| --- | --- |
| Desktop | A graphical desktop (X11, or Wayland with XWayland) with audio |
| Graphics | A GPU with **Vulkan** drivers for the shared WebGPU renderer (an OpenGL fallback exists but is slower) |
| Memory | 8 GB recommended |
| CPU | 4 or more cores recommended |

The Linux player uses the same WebGPU renderer as Windows, including the portable temporal AA and compute ray tracing. DLSS and hardware (DXR) ray tracing are Windows Direct3D 11 only. Performance varies by scene, GPU and CPU; see [Platforms & portability](../reference/portability.md).

## Get the builder

Download and extract **DrakanPC-Builder.zip** from a [Drakan PC release](https://github.com/chrisvjrooyen/Drakan2PC/releases/latest).
Use the extracted directory for the build commands below. Release ZIP installs can check for and install updates from
the game. A Git checkout is useful for development and manual builds.

### Build from a Git checkout

Install Git if your system does not already have it. On Debian/Ubuntu:

```sh
sudo apt update
sudo apt install git
git clone --recursive https://github.com/chrisvjrooyen/Drakan2PC.git
cd Drakan2PC
```

`--recursive` also checks out `editor/packages/formats`, which the build uses to prepare character motion.
The builder initialises it if a checkout lacks it. GitHub's **Source code** downloads leave it out as well, so the
builder downloads the revision pinned for that release. That needs internet access during the build; the builder ZIP
already contains it.

If you already have a checkout, use it instead of cloning a second copy. Keep the ISO in a stable location; the game continues to read it during play.

## Build from your ISO

Run this from the builder folder to start guided setup:

```sh
bash scripts/buildtool/Build-Drakan.sh
```

The builder asks for your ISO and whether to **generate HD textures**. With either disc it also asks for an optional
**Order of the Flame** source. Press Enter to skip either extra. Supplying an option skips its question. For example,
this selects both extras with either ISO:

```sh
bash scripts/buildtool/Build-Drakan.sh "/path/to/Drakan.iso" \
  --ootf-source "/path/to/Order of the Flame" --hd-textures on
```

For unattended builds, supply the ISO and pass `--non-interactive`. Unspecified extras are skipped when input is redirected.
You can also answer individual questions on the command line with `--ootf-source none`, `--hd-textures auto` to reuse
available textures, or `--texture-dir "/path/to/textures"` to select a specific pack.

The bootstrap checks for the compiler, CMake, Ninja, Python, PowerShell, Node.js and runtime dependencies. On Debian/Ubuntu it installs missing public packages through `apt-get`, including the audio, graphics and FFmpeg development libraries. It downloads checksum-pinned Python, PowerShell and Node.js tools when required.

When run from a release ZIP, the builder checks its own version against GitHub and shows the release page if a newer
builder is available. The local build continues.

It validates the disc, prepares the generated game code, compiles the Linux runtime and stages the playable installation.
The default work directory is `build/final-game` for PAL or `build/final-game-usa` for USA. Allow substantial time for the
first compilation and leave the terminal open until it finishes.

The default is two build jobs. If memory is tight, or to leave the PC free for other work, use one:

```sh
bash scripts/buildtool/Build-Drakan.sh "/path/to/Drakan.iso" --jobs 1
```

Do not run simultaneous target builds against the same work directory.

## Launch the game

```sh
./dist/DrakanPC-linux/Play-Drakan.sh
```

For USA, run `./dist/DrakanPC-usa-linux/Play-Drakan.sh` with the USA ISO still available.

Launch from the deployed folder through this script rather than a bare executable in the build tree. Modern title, pause, save/load and PC Settings screens have a portable rendering path; full Windows inventory/map overlay parity remains unfinished.

If you see the memory card screen, press Enter on the keyboard or Cross on the controller to continue.

The portable controls include WASD movement, mouse look, Shift to walk, Space to jump, E to use, Q for Quick Inventory, Tab for inventory and arrows for menus. F10 releases mouse capture. Use the in-game controls and key prompts for the current portable mapping; some bindings differ from Windows.

### Controllers

Controllers work through GLFW's built-in copy of the [SDL game controller database](https://github.com/mdqinc/SDL_GameControllerDB).
Connect it by USB or Bluetooth before or during play; the one you press drives the game. `drakan.log` lists every
controller found, with its GUID. One the database does not know gets a likely layout, which the log mentions, and takes
over at its first button press. If its buttons are mixed up, save the
[current database](https://raw.githubusercontent.com/mdqinc/SDL_GameControllerDB/master/gamecontrollerdb.txt) as
`gamecontrollerdb.txt` next to `drakan_input.ini` and restart the game. The game also reads the
`SDL_GAMECONTROLLERCONFIG` environment variable, which Steam sets for its controller configurations.

![Display settings in the native Linux player](https://github.com/chrisvjrooyen/Drakan2PC/releases/download/site-media-20261028/display-settings.jpg)

## Build a local AppImage

Use a checkout with `--appimage` support or a builder ZIP that includes it. On x86-64 Linux,
add `--appimage` to the same build command and pass your ISO on the first launch.

```sh
bash scripts/buildtool/Build-Drakan.sh --appimage
./build/final-game/DrakanPC-x86_64.AppImage "/path/to/Drakan.iso"
```

The AppImage build asks the same setup questions. It stores optional packs in the AppImage data folder so they are
available when you replace the image. `--texture-dir` points the AppImage at an existing external pack.

When you open the image from a file manager without a remembered ISO, it asks for the disc with the desktop's
file picker (`zenity` or `kdialog`). Without either it needs a terminal for the first launch.

The AppImage needs the matching external ISO and the host libraries used for the native build. The example above
uses the PAL output. For USA, run `./build/final-game-usa/DrakanPC-usa-x86_64.AppImage "/path/to/USA.iso"`.
If FUSE is unavailable, run the image with `--appimage-extract-and-run` before the ISO path.
The launcher remembers that path for subsequent launches. Pass a new path if you move the ISO.

Saves, settings, `drakan.log` and mods live under `$XDG_DATA_HOME/drakanpc/appimage` for PAL and
`$XDG_DATA_HOME/drakanpc/appimage-usa` for USA. The default for `XDG_DATA_HOME` is `~/.local/share`. Put `gamecontrollerdb.txt` there for extra controller
mappings. The same data folder is used to configure [HD textures](#hd-textures) and install
[Order of the Flame](#order-of-the-flame).
To update, rerun the build command with `--appimage`. Replacing the image keeps these files.

## HD textures

Select HD texture generation when prompted or pass `--hd-textures on`. The builder downloads the upscaler and any
missing Python dependencies, then generates the pack from the selected ISO. It also upscales the installed Order of the
Flame campaign when present. Generation needs a Vulkan-capable GPU and can be resumed by running the builder again
with HD generation selected. You can also reuse the `textures` folder from a Windows build of the same disc edition.

To generate a pack separately, use Python 3.11 or newer with NumPy and Pillow, and unpack the Linux
`realesrgan-ncnn-vulkan` release with its `models` directory beside the executable. Run these commands from the builder folder:

```sh
python3 -I analysis/scripts/hd_pack.py extract --iso "/path/to/Drakan.iso"
python3 -I analysis/scripts/hd_pack.py upscale --exe "/path/to/realesrgan-ncnn-vulkan" --out "$PWD/local/textures"
```

To use a pack in an existing installation, close the game and edit `drakan.ini` in your native play folder
(`dist/DrakanPC-linux` by default) or in the AppImage data folder. Set these keys in the existing `[video]` section:

```ini
[video]
texture_dir = /absolute/path/to/textures
hd_textures = 1
```

Point `texture_dir` to the folder that directly contains the pack's images. The setting is **HD texture replacement**
in PC Settings. If you are already rebuilding the native version, you can also pass `--texture-dir "/path/to/textures"`
to `Build-Drakan.sh`. This stages the pack in the play folder so the default `texture_dir = textures` will find it.

## Order of the Flame

You can play the original PC game's campaign in the same launcher. Use your own **Drakan: Order of the Flame** install
folder (the one containing `Dragon.rrc`) and your **The Ancients' Gates** PAL or USA ISO to create a local campaign pack.
Enter the source when prompted or pass `--ootf-source "/path/to/Order of the Flame"`. The builder converts the campaign,
installs the ZIP and enables it. For a manual install without rebuilding, set `play_dir` from the builder folder:

```sh
# Native Linux (use your actual path if you built with --play-dir)
play_dir="$PWD/dist/DrakanPC-linux"
```

```sh
# AppImage
play_dir="${XDG_DATA_HOME:-$HOME/.local/share}/drakanpc/appimage"
```

Run the converter with Python 3.11 or newer and Node.js 24. If the Linux builder downloaded Node.js, pass `--node`
with the path to its `bin/node` under `build/tools`. Supported disc images and archives are listed in
[Optional extras](../../BUILDING.md#optional-extras-order-of-the-flame-and-hd-textures).

```sh
python3 scripts/buildtool/extras.py ootf --iso "/path/to/Drakan.iso" \
  --source "/path/to/Order of the Flame" --play "$play_dir"
```

With the game closed, install and enable the generated pack. If you already converted your copy on Windows, use the
path to that build's `mods/ootf-levels.zip` as `--source` instead.

```sh
python3 scripts/buildtool/install_private_mods.py --source build/ootf/mods/ootf-levels.zip \
  --target "$play_dir/mods" --activate ootf-levels
```

Launch the game and choose **Switch Campaigns → Drakan: Order of the Flame**. Both campaigns stay selectable and keep
separate saves. The base HD pack covers The Ancients' Gates. Instructions for generating replacements for
Order of the Flame are in [Converted levels](../reference/hd-textures.md#converted-order-of-the-flame-levels).

## Rebuild and keep your saves

Run the same bootstrap command again. When the existing work directory has been prepared, it automatically requests an incremental build:

```sh
bash scripts/buildtool/Build-Drakan.sh "/path/to/Drakan.iso"
```

Native Linux saves live in the deployed `mc0` folder, with `mc1` used if present. Back up the card folders and INI files with the game closed before updating or moving your installation. See [Saves & updates](saves.md).

## Update the Linux game

Automatic update checks are off by default. Set `check_for_updates = 1` under `[general]` in the play folder's
`drakan.ini` to enable them in the game and the native build script. When a newer release is available, the modern
title screen offers **View changes** and **Download and rebuild**.
The updater checks the GitHub ZIP against the release checksum and rebuilds from the disc image used for the original
build. Keep the ISO drive connected and leave room for a temporary build. The first update creates a managed build
folder, which later updates can reuse. The current game stays available if the rebuild fails. Its saves and settings
carry over when the replacement is ready. The build log is next to the play folder, at `dist/DrakanPC-linux.update.log`
with the default layout.

## Build the browser version on Linux

The same bootstrap can prepare WebAssembly from a PAL or USA ISO:

```sh
bash scripts/buildtool/Build-Drakan.sh "/path/to/Drakan.iso" --web
./dist/DrakanPC-web/Play-Browser.sh
```

Keep the local server running during play. Follow [Play in your browser](browser.md) for hosted-launcher use and browser save-storage rules.

## Common Linux setup problems

- **`ERR_MODULE_NOT_FOUND` for `editor/packages/formats`:** older builders did not fetch the formats sources for a
  GitHub **Source code** download or a checkout made without `--recursive`. Use the builder ZIP, or run
  `git submodule update --init` in a checkout.
- **Stuck at "press X" on the memory card screen:** rebuild with the current Linux builder. If Enter or Cross still
  fails on a USA build, include the disc edition and `drakan.log` in your report.
- **Controller does nothing or its buttons are mixed up:** check its line in `drakan.log` and add a
  `gamecontrollerdb.txt` as described under [Controllers](#controllers).
- **Unsupported architecture:** the bootstrap currently requires x86-64; ARM devices need a separate porting effort.
- **Missing packages on another distribution:** automatic installation is Debian/Ubuntu-specific. Install equivalent compiler, OpenGL/X11, ALSA and FFmpeg development packages; use [Build from source](../../BUILDING.md) for the supported build layout.
- **Compiler killed or out of memory:** retry with `--jobs 1`, close memory-heavy applications and check available RAM/swap. Reuse the same work directory.
- **No display:** the native player needs a graphical session. A headless shell alone cannot show the game. WSL additionally needs a working GUI environment such as WSLg.
- **No sound under WSLg:** check the host sound configuration and the ALSA PulseAudio plugin. The bootstrap includes `libasound2-plugins` for the native target.

For disc validation, moved ISO paths and reproducible bug reports, see [Troubleshooting](troubleshooting.md).
