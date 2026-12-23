DRAKAN: THE ANCIENTS' GATES - PC BUILDER
=========================================

This turns your own copy of the PS2 game into a native Windows game. It contains
only source code, build scripts and build tools; no game data. You supply the
disc image, and everything built from it stays on your PC. Please do not share
the built game.


WHAT YOU NEED
-------------
* Your own disc image as a plain .iso file for PAL (SCES-500.06) or USA
  (SCUS-971.28, English only). See docs/guides/saves.md for English save
  conversion between editions and docs/guides/mods.md for pack conversion.
  Build Order of the Flame with the same ISO.
* Windows 10 or 11, 64-bit, and an internet connection for the first build.
* About 10 GB of free disk space, at least 16 GB of memory (24 GB or more
  recommended: a few files need about 17 GB while compiling), and a DirectX 11
  graphics card to play.

Setup bundles its own PowerShell, Python and Node.js in the builder folder.
It leaves your system Python and PATH alone. On the first run the builder
downloads and installs Microsoft's free "Visual Studio 2022 Build Tools"
(the C++ compiler, about 3 GB). Windows asks for permission once.

(If you have the zip kit instead of DrakanPC-Setup.exe, it also needs
PowerShell 7, Python 3.11+ and Node.js 22.18+; the builder tells you what
is missing. Git is not needed. Unpack it somewhere with about 10 GB free:
the build files go into its build folder. On the first run it asks where
the game itself should go; Build-Drakan.cmd -DistDirectory <folder>
changes that later.)


BUILD
-----
DrakanPC-Setup.exe: choose a language, a folder and your .iso, and leave
"Build the game now" ticked on the last page. The build window uses the
language you chose. The ZIP builder follows the Windows display language.
Run Build-Drakan.cmd -Language en, de, fr, it or es to choose a language
for rebuilds. Use -Language auto to return to the Windows default.

The first build takes one to two hours; most of it is compiling the game code.
The activity indicator shows when a tool is still running. The file counter
advances as files finish, and some take several minutes. Use -Plain for
motion-free output. When the window says the game is ready, start
the game with the "Drakan - The Ancients' Gates" shortcut (Start menu or
desktop) or open Play.cmd in your chosen play folder. The default play folder
is dist\DrakanPC inside the builder folder.

The multiplayer map pictures ship with the builder. Only for a map without a
picture does the build start the finished game, in a small window that closes by
itself, to take it. This is normal: leave such a window alone (a picture is only
made once; later builds skip the ones that exist).

The game reads the disc image while it runs (its path is in
dist\DrakanPC\drakan.ini), so keep the .iso where it was.

Closing the build window (or pressing Ctrl+C) also ends the compilers it started,
so nothing keeps compiling in the background. "Rebuild Drakan" in the Start menu (Build-Drakan.cmd in the install folder)
runs the build again. It continues where a stopped build left off and keeps
your saves, settings (*.ini) and textures.


UPDATE
------
Close the game. The builder folder contains Build-Drakan.cmd and build\game.
The play folder contains drakan.exe, your settings and your saves. Keep both
folders in place to reuse the previous build and keep your progress.

* Setup, including a switch from the ZIP: run the new DrakanPC-Setup.exe
  from Downloads or wherever you saved it. In Setup, choose your existing
  builder folder, your PS2 ISO and your existing play folder. Select the
  Order of the Flame source again if you use it. Leave "Build the game now"
  selected.
* ZIP: merge the new ZIP contents into the existing builder folder and
  replace matching files. Keep build\game and run Build-Drakan.cmd again.

Press Enter to continue if the builder offers to resume. The update can
recompile files that changed. Launch from the play folder once the builder
says "Drakan is ready to play", even if optional HD generation stopped.
Full guide: https://chrisvjrooyen.github.io/Drakan2PC/guides/install.html#update-an-existing-installation


PLAYING
-------
  F1               PC settings (video, controls, mouse, frame rate)
  F10              release / recapture the mouse
  F11, Alt+Enter   borderless fullscreen
  Esc              pause menu
Keyboard, mouse and XInput gamepads work; bindings are editable in F1 or in
drakan_input.ini. Saves go to the play folder (dist\DrakanPC unless you chose
another): mc0, mc1 and mc0_ootf for Order of the Flame. Versions up to 0.1.11
saved into build\game\mc0 (and mc1, mc0_ootf) instead; the build copies those
saves into the play folder. Nothing is deleted; if a save existed in both
places, the other one is in save-backups in the play folder.

Play-Original30.cmd in dist\DrakanPC runs the world at the original 30 fps.


OPTIONAL EXTRAS
---------------
* Drakan: Order of the Flame (the first game, PC): give the setup the folder
  it is installed in, a copy of its disc, its disc image (.mdx / .iso, or a
  .cue with its .bin tracks) or a .zip holding one (the setup's "Drakan: Order
  of the Flame" page; Build-Drakan.cmd -OotfSource <path> does the same). The
  choice is checked before the build starts; one that does not work is left out
  with the reason shown, and the game is still built. The builder converts
  its 13 levels and 10 multiplayer arenas, with scenes and music, into a mod pack
  before the game build and installs it; the title menu then offers both
  games. Allow 3 to 8 minutes and about 1 GB with the included English or German subtitles.
  Choose "Generate subtitles from my recordings" in setup or pass -OotfSubtitles generate
  to transcribe on this PC (about 145 MiB to download and 5 to 15 minutes the first time).
  -OotfSubtitles bundled restores the default. -OotfSource none removes
  the campaign from later rebuilds.
* HD textures: the builder automatically reuses a pack in local\textures or
  an existing play folder's textures directory. Use -TextureDirectory <folder>
  to choose a pack elsewhere. If you have no pack, the game uses the original
  textures. To make a pack from your disc, tick "Generate HD textures after
  the build" in the setup (or run
  Build-Drakan.cmd -HdTextures on). Every texture of the disc, and of Order of
  the Flame when chosen, is upscaled 4x with the free Real-ESRGAN AI upscaler on
  your graphics card (any Vulkan card). The builder downloads the tools once
  (about 75 MB, checked against pinned SHA-256 hashes) and prints the estimated
  time for your own graphics card before it starts: about 17 to 32 minutes
  on a fast NVIDIA or AMD card, 23 to 43 minutes with Order of the Flame, several
  times longer on an older card and hours on integrated graphics. It needs about
  2 GB (4 GB with Order of the Flame). The step can be stopped and resumed: run the
  build again. -HdGpu <n> picks the Vulkan device when the first one is not your
  graphics card.
* NVIDIA DLSS (NVIDIA RTX GPUs): tick the DLSS box in the setup, or answer "y"
  when the build asks. The SDK is then downloaded from NVIDIA under the NVIDIA
  RTX SDKs License, which you accept by doing so.
* DLSS Frame Generation (GeForce RTX 40 or newer): its own box and question.
  "y" accepts the NVIDIA RTX SDKs License and the NVIDIA Reflex SDK license
  and downloads about 280 MB from NVIDIA. Turn it on in the game under F1 >
  Display > Frame generation, together with VSync.
* Renderer (F1 > Display > Renderer, or renderer = ... under [video] in
  drakan.ini; a restart applies it): webgpu is the default and uses Vulkan when
  your graphics driver has it, otherwise Direct3D 12. vulkan is the same
  renderer held to Vulkan. d3d11 is Direct3D 11, the only one with NVIDIA DLSS
  and hardware (DXR) ray tracing.
* Browser version: tick "Also build the browser version" in the setup (needs
  WSL with Ubuntu: wsl --install -d Ubuntu). Play it with Play-Browser.cmd in
  dist\DrakanPC-web, or on the project's browser player page by choosing that
  folder and your .iso (nothing is uploaded).
* Game options (setup page "Game options", -MenuStyle modern|original,
  -BowCombat ootf|native, -DualWield on|off): the starting values of the modernised
  PC menus, the Order of the Flame bow combat (left click fires with auto-aim) and
  dual wielding (experimental). They are written into drakan.ini and
  drakan_input.ini after the build; change any of them later in the game with F1
  or in those files. A plain "Rebuild Drakan" leaves your settings alone.
* VU1 build method (setup page "Other options", -VuBlocks Chunked|Whole): the
  PlayStation 2's second vector processor (VU1) runs much of the game's 3D
  geometry code; the builder translates it to C++ and compiles it. Chunked (the
  default) uses small pieces of about 2 GB of memory per compiler and suits any
  PC. Whole is the older method: four very large files of up to 17 GB of memory
  and 10 to 20 minutes each, one after another. The game runs at the same speed;
  choose Whole only with 24 GB or more of memory and a reason to.
* Ray-traced water and shadows are built automatically (the Build Tools include
  the DirectX Shader Compiler).


IF SOMETHING GOES WRONG
-----------------------
* "Unsupported disc ...", "ELF hash differs ..." or "Not a 2048-byte-sector
  ISO9660 image": the image is not a supported PAL or USA disc, or it is not
  a plain ISO. Nothing was written; run "Rebuild Drakan" and pick the right
  file.
* The build stops while compiling: it already retries once with less parallel
  work. Close other programs and run "Rebuild Drakan".
* "The Build Tools ask for a restart": restart Windows, then "Rebuild Drakan".
* Everything the build printed is in build-log.txt in the install folder.
* Full details of the build are in BUILDING.md.


LICENSES
--------
The recompiler and runtime are based on PS2Recomp (GPL-3.0); see licenses\ and
THIRD_PARTY.md. The full source is included in this folder. Bundled tools:
PowerShell (MIT), Python (PSF license), raylib (zlib), FFmpeg (LGPL, prebuilt
by github.com/System233/ffmpeg-msvc-prebuilt). Drakan is a trademark of its
respective owners. This project is not affiliated with or endorsed by them.
