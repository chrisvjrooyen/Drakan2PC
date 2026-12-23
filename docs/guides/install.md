# Install on Windows

The installer builds Drakan locally from your own disc image. It supplies the tools and source code; the playable game is created on your computer.

If you already have the game, see [Update an existing installation](#update-an-existing-installation).

## Before you start

Use your own plain `.iso` image. Choose PAL SCES-500.06 or [USA SCUS-971.28 (English only)](#usa-disc-support). Other regions and BIN/CUE images are not supported. The builder validates the disc and stops if it does not match. Keep the ISO in a stable location: the game continues to read it during play.

There are two sets of requirements. **Building** the game is a one-time job that needs far more memory than playing it. **Playing** the finished game needs an ordinary gaming PC.

### Build specs (one time, about one to two hours)

| Requirement | What you need |
| --- | --- |
| Operating system | Windows 10 or 11, 64-bit |
| Memory | At least 8 GB; **16 GB or more recommended**. Each compiler process needs up to about 2 GB, and the builder starts fewer of them when there is less memory |
| CPU | Any 64-bit CPU. More cores build faster; the installer's **Build speed** page sets how many the build may use |
| Disk space | About 10 GB free: Microsoft's C++ Build Tools (about 3 GB), the build folder and the play folder |
| Network | Internet access for Microsoft's C++ Build Tools (first run only) and, if chosen, NVIDIA's DLSS files (about 60 MB, with frame generation 280 MB more) and AMD's FSR files |
| Time | **One to two hours** for the first build, depending on CPU and memory; rebuilds after an update take minutes |

### Game specs (to play)

| Requirement | What you need |
| --- | --- |
| Operating system | Windows 10 or 11, 64-bit |
| Memory | **8 GB** recommended. The game itself uses about 1 GB at the title screen and about 3 GB in a level with HD textures and ray tracing on |
| CPU | The Windows MSVC build targets **AVX2**. **4 or more cores** recommended. The game can keep two to three cores busy |
| Graphics | A GPU with **Vulkan or Direct3D 12** drivers for the default WebGPU renderer. A Direct3D 11 GPU can use the **Direct3D 11** renderer instead (PC Settings > Display > Renderer). The same list has **Vulkan**, which keeps the WebGPU renderer on Vulkan instead of letting it choose. Optional effects: DLSS needs an NVIDIA RTX GPU; hardware ray tracing needs a DirectX Raytracing GPU and the Direct3D 11 renderer; ray tracing on the WebGPU renderer runs on any GPU but costs much more frame rate |
| Disk space | About 0.5 GB for the play folder, plus about 1.2 GB if you generate HD textures; the ISO must stay where it is |

Measured on an RTX 5080 PC (29–30 October 2026); slower hardware will run the optional effects at a lower frame rate.

## Install and build

1. Open the [GitHub releases page](https://github.com/chrisvjrooyen/Drakan2PC/releases/latest) and download [**DrakanPC-Setup.exe**](https://github.com/chrisvjrooyen/Drakan2PC/releases/latest/download/DrakanPC-Setup.exe). If a release is unavailable, use the [source build instructions](../../BUILDING.md).
2. Run the installer. Choose an installation folder (the builder and its build files, about 2 GB once built) and your supported ISO.
3. On **Play folder**, choose where the built game goes, for example a folder on your games drive. The game keeps its saves and settings there; rebuilds refresh the game files and keep saves, settings, mods and HD textures, and uninstalling the builder leaves the folder in place. The default is `dist\DrakanPC` inside the installation folder.
4. Choose optional components if wanted. **NVIDIA DLSS** has a box for upscaling (any NVIDIA RTX card) and one for frame generation (GeForce RTX 40 or newer); each needs your acceptance of the NVIDIA licences it names. **AMD FSR** offers both on any graphics card with Direct3D 12. **Browser version** requires WSL with Ubuntu. **Keep the PC responsive** compiles at low priority, so other programs stay smooth while the build runs. **Start the game when the build has finished** launches it as soon as the build is done. **Compile the VU1 microcode as whole blocks** is the older build method: four files then need up to 17 GB of memory and 10 to 20 minutes each, and the game runs no faster, so leave it off unless you want to compare the two. `DrakanPC-Setup.exe /VUBLOCKS=whole` ticks it; Rebuild Drakan keeps the choice (`Build-Drakan.cmd -VuBlocks Chunked` switches back).
5. On **Build speed**, enter how many CPU cores the build may use, or leave it empty for the automatic choice (half the cores, at most 4). Memory still limits how many compilers run at once. These settings only affect the build, not the game, and **Rebuild Drakan** keeps them.
6. Leave **Build the game now** selected. The builder installs Microsoft's C++ Build Tools if they are missing; Windows may ask for permission.
7. Leave the build window open until it reports completion. Slow files say so when they start, and the window prints a "still compiling" line every few minutes while they run.
8. Launch **Drakan - The Ancients' Gates** from the desktop or Start menu shortcut.

The playable Windows folder is the play folder you chose (by default `dist\DrakanPC` inside the installation). Launch its `drakan.exe` or the installed shortcut.

Setup uses its own PowerShell, Python, and Node.js from the builder folder. It leaves your system Python and PATH alone.
For `DrakanPC-Builder.zip`, install PowerShell 7, Python 3.11 or newer, and Node.js 22.18 or newer. If you use Node.js 23, use 23.6 or newer.
Extract the ZIP and run `Build-Drakan.cmd` from the extracted folder. The builder asks for the play folder on the first run.

## Your first game

<!-- media:pc-settings -->

Press **F1** for PC Settings. Start with the current defaults, then choose your resolution, frame rate, mouse sensitivity and preferred interface. Use **F11** or **Alt+Enter** for borderless fullscreen, **Esc** to pause and **F10** to release the mouse.

Read [PC enhancements](enhancements.md) for the PS2 comparison, then [Controls & combat](controls.md) for movement, inventory, bow aiming and saves.

![PC Settings categories in the native Linux player](https://github.com/chrisvjrooyen/Drakan2PC/releases/download/site-media-20261028/pc-settings.jpg)

## Update an existing installation

Close Drakan and find your two folders before you start. The **builder folder** contains `Build-Drakan.cmd` and `build\game`. The **play folder** contains `drakan.exe`, `drakan.ini`, and your saves. By default the play folder is `dist\DrakanPC` inside the builder folder. It can also be elsewhere, such as `D:\Games\Drakan`. Back up your saves and settings from the play folder. See [Saves & updates](saves.md).

### Update with Setup or switch from the ZIP to Setup

1. Download `DrakanPC-Setup.exe` and run it from wherever you saved it. [Latest release](https://github.com/chrisvjrooyen/Drakan2PC/releases/latest)
2. In Setup, select the existing **builder folder** as the installation folder. Keep `build\game` so the builder can reuse its previous work.
3. Select the same PS2 ISO. On the **Play folder** page, select the existing **play folder** so the game keeps using your saves, settings, mods, and textures there.
4. If you use **Order of the Flame**, select its source again. Review the other Setup options, including HD texture generation, because the choices you make here apply to the rebuild. To add DLSS Frame Generation or AMD FSR to an existing game, tick its box here. Files from NVIDIA or AMD that an earlier build downloaded stay in use, ticked or not.
5. Leave **Build the game now** selected. If the builder offers to continue, press **Enter**. When it says **Drakan is ready to play**, launch the game from the play folder.

### Update with the builder ZIP

1. Download `DrakanPC-Builder.zip`. [Latest release](https://github.com/chrisvjrooyen/Drakan2PC/releases/latest)
2. Merge the extracted `DrakanPC-Builder` contents into your existing builder folder and replace matching files. `Build-Drakan.cmd` should be in the same place as before. Keep `build\game` so the builder can reuse it.
3. Run `Build-Drakan.cmd`. Confirm the **Play folder** line shows your usual play folder. Use the same ISO and press **Enter** if the builder offers to continue.
4. When you see **Drakan is ready to play**, start the game from that play folder. If HD texture generation stopped, see [Generate HD textures with the Windows builder](extras.md#generate-hd-textures-with-the-windows-builder).

If your PC has a GeForce RTX 40 or newer, the builder asks once whether to add DLSS Frame Generation. Answer `y` to accept the two NVIDIA licences it links to and download the files.

Both methods reuse compatible build files and rebuild what the release changed. An update can still recompile much of the game. If you choose a new builder folder, expect a first build. You can still point it at the same play folder.

### Update from the title screen

Automatic update checks are off by default. To enable them, select **Check for Drakan PC updates automatically** in
Setup's **Game options**, or set `check_for_updates = 1` under `[general]` in the play folder's `drakan.ini`. With checks
enabled, the builder and the modern title menu check GitHub for newer releases. **View changes** opens the release
notes in your browser. **Dismiss** hides that version.

If you installed with Windows Setup from a release that includes the updater, choose **Download and rebuild**.
Drakan checks the download against the release checksum. Windows may ask for approval before opening the unsigned
installer. The title screen stays responsive until Setup starts, then Drakan closes and rebuilds from your remembered
disc image. Keep the drive with your `.iso`
connected. The rebuild needs temporary free space on the play folder's drive for a second copy of the game and
its assets. Your saves, settings, mods, and textures carry over.

With a GeForce RTX 40 or newer, Setup asks once before the update whether to add DLSS Frame Generation. **Yes** accepts
the two NVIDIA licences it links to and downloads another 280 MB. The update goes on without it if that download fails,
and the next one tries again. After **No**, run the full Setup to add it. It stays off until you turn it on in
[PC settings](settings.md).

If the rebuild fails, open the game from its usual
shortcut and retry the update from the title screen. If an interruption leaves the shortcut unavailable, run **Rebuild
Drakan** from Start to recover the play folder.

## Resume a build

Use **Rebuild Drakan** in the Start menu for a Setup installation or run `Build-Drakan.cmd` for a ZIP installation. Both commands build the version already in the builder folder. If the builder finds a newer release, it can show you the release link. Follow the update steps above to install that version.

Setup saves your ISO, play folder and build options when it installs the builder, even if you skip **Build the game now**. Rebuild uses the saved selections and asks for the ISO if it can no longer find the file. To choose a different ISO, run `Build-Drakan.cmd -IsoPath "D:\Games\Drakan.iso"` from the builder folder.

The builder checks each step's files on disk and can show a prompt like this:

```text
Previous build
  Resume at           [5/6] Compiling the game
  On disk             212 of 368 files compiled
Press Enter to continue, or type S to start over:
```

Press Enter to continue from there, or type **S** to start over (`Build-Drakan.cmd -Fresh` does the same without asking). Starting over keeps the play folder with your saves and settings. When the files read from the ISO are incomplete, the build starts over by itself. Rebuild Drakan preserves saves, INI settings and existing texture packs, and builds into the same play folder. It uses the CPU cores and priority chosen in the installer; to change them, run `Build-Drakan.cmd -Cores 8 -Priority Low` from the installation folder (`-Cores 0` returns to the automatic choice, `-Priority Normal` to normal priority). `Build-Drakan.cmd -DistDirectory "D:\Games\DrakanPC"` moves the play folder for this and later rebuilds (`-DistDirectory default` goes back to `dist\DrakanPC`); the installer's shortcuts keep pointing at the old folder until you run the installer again. Avoid starting a second build against the same work folder while the first is running.

Before changing installations, back up your saves and settings as described in [Saves & updates](saves.md). For failures, see [Troubleshooting](troubleshooting.md).

## USA disc support

**USA (SCUS-971.28) is English only.** The game, level editor and save editor support both discs.
Open the same ISO you play from when editing levels, looking up items or building Order of the Flame.

- [Convert English saves between PAL and USA](saves.md#convert-english-saves-between-pal-and-usa) to carry your progress over.
- [Convert a mod pack](mods.md#convert-a-pack-between-pal-and-usa) to check which replacements work on the other disc.
- See the [test results by feature](../reference/regions.md#feature-matrix) for platform and campaign coverage.

### Switching discs

- **Where it goes:** `Build-LocalGame.ps1` puts a USA build in `dist/DrakanPC-usa`, next to the PAL `dist/DrakanPC`.
  The installer and `Build-Drakan.cmd` build whichever disc you choose into `dist\DrakanPC`; choosing the other
  release later rebuilds from scratch.
- **Wrong disc or build:** an incremental rebuild with the other release's ISO stops with an error (build it into a
  fresh work folder); a `drakan.exe` started with the other release's disc image shows "wrong disc for this build" and
  exits. Saves are region-specific: the USA game writes `mc0/BASCUS-97128…`, the PAL game `mc0/BESCES-50006…`, so each build lists its own slots.

## Build from source or on Linux

Linux users should start with [Install on Linux](linux.md). Developers should use the single supported pipeline in [Build from source](../../BUILDING.md). The [platform reference](../reference/portability.md) describes differences from the Windows renderer.
