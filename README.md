<h1 align="center">
  <a href="https://chrisvjrooyen.github.io/Drakan2PC/">
    <img src="docs/site/readme.svg" width="100%" alt="Drakan2PC — Drakan: The Ancients’ Gates">
  </a>
</h1>

<p align="center">
  <strong>Drakan2PC</strong> recompiles <em>Drakan: The Ancients’ Gates</em> from your own PlayStation 2 disc.<br>
  Play on Windows, Linux, Android or in a desktop browser.
</p>

<p align="center">
  <a href="https://chrisvjrooyen.github.io/Drakan2PC/get-started.html"><strong>Installation walkthrough</strong></a> &nbsp;·&nbsp;
  <a href="https://github.com/chrisvjrooyen/Drakan2PC/releases/latest">Latest release</a> &nbsp;·&nbsp;
  <a href="https://chrisvjrooyen.github.io/Drakan2PC/#features">Compare graphics</a> &nbsp;·&nbsp;
  <a href="https://chrisvjrooyen.github.io/Drakan2PC/browser.html">Browser player</a>
</p>

<p align="center">
  Enjoying Drakan2PC? <a href="https://github.com/chrisvjrooyen/Drakan2PC/stargazers">⭐ Star it on GitHub</a> so more Drakan fans can find it.
</p>

## Get started

Make a plain `.iso` from your **PAL (SCES-500.06)** or [**USA (SCUS-971.28, English only)**](docs/guides/install.md#usa-disc-support)
disc. Allow **one to two hours** for the first build. Keep the ISO in place because the game reads it while you play.

Download the [Windows installer][setup] (`DrakanPC-Setup.exe`) or [builder ZIP][builder] (`DrakanPC-Builder.zip`).
If you use the ZIP, extract it and open a terminal in the folder containing `scripts`.

| Platform | First step |
| --- | --- |
| [Windows](docs/guides/install.md) | Run [Setup][setup], choose your ISO and leave **Build the game now** selected. |
| [Linux](docs/guides/linux.md) | On Ubuntu or Debian, run `bash scripts/buildtool/Build-Drakan.sh` from the extracted [builder][builder]. |
| [Android](docs/guides/android.md) | For ARM64, select **Also build a private Android APK** in [Setup][setup]. For x86-64, use the [builder ZIP][builder]. |
| [Browser](docs/guides/browser.md) | Select **Browser version** in [Setup][setup] with WSL, or use `--web` on Linux. Open your build and ISO in the [browser player][player]. |

The downloads contain the tools to build the game locally. Keep your built games and APKs private.

[Windows requirements](docs/guides/install.md#before-you-start) ·
[Troubleshoot a build](docs/guides/troubleshooting.md) ·
[Back up or convert saves](docs/guides/saves.md)

[setup]: https://github.com/chrisvjrooyen/Drakan2PC/releases/latest/download/DrakanPC-Setup.exe
[builder]: https://github.com/chrisvjrooyen/Drakan2PC/releases/latest/download/DrakanPC-Builder.zip
[player]: https://chrisvjrooyen.github.io/Drakan2PC/browser.html

## What Drakan2PC adds

<p align="center">
  <a href="docs/guides/linux.md"><img src="https://github.com/chrisvjrooyen/Drakan2PC/releases/download/site-media-20261028/linux-gameplay.jpg" width="42%" alt="Rynn in Surdana in the native Linux player"></a>
  <a href="https://chrisvjrooyen.github.io/Drakan2PC/#new-inventory"><img src="https://github.com/chrisvjrooyen/Drakan2PC/releases/download/site-media-20261028/modern-inventory.jpg" width="56%" alt="The mouse-driven inventory in the Windows player"></a>
  <br>
  <sub>Surdana on Linux &nbsp;◆&nbsp; The new inventory on Windows</sub>
</p>

Drakan2PC runs the original game code, recompiled for your machine, so the story, levels and saves are the ones on
your disc. Everything it adds is optional. [See each addition in action](https://chrisvjrooyen.github.io/Drakan2PC/#features).

### Graphics

- **HD textures** generated on your PC from your own disc, or live upscaling. [Set up HD extras](docs/guides/extras.md)
- **30, 60 or uncapped** frame rate, with the game running at the same speed.
- **Up to 4K widescreen.**
- **Modern water, ray-traced reflections and soft shadows**, plus DLSS and DLAA on NVIDIA RTX cards.
- **4× upscaled movies** for the intro, ending and logo, and **subtitles** for the narration.

### Gameplay

- **Mouse and keyboard**: direct mouse look, WASD and rebindable keys. Controllers work too, and touch on Android.
  [Controls guide](docs/guides/controls.md)
- **Crosshair bow aiming**: hold to draw, release to shoot, while you walk, strafe or jump.
- **Dual wielding**: an optional second one-handed weapon instead of the shield.
- **Inventory and map** that open over the live game: a mouse-driven Tab inventory, an M map and an I quick strip.
- **F5 quicksave, F8 quickload** and a preview picture in every save.
- **PC Settings on F1**, anywhere in the game. [Every setting](docs/guides/settings.md)

### Beyond the original

- **Play anywhere**: Windows, Linux, Android and desktop Chrome or Edge, from a PAL or USA disc.
  Options [vary by platform](docs/reference/portability.md).
- **Multiplayer** supports campaign co-op, deathmatch, two to four teams, Quick Frags and imported
  Dragon's Duel, ground and Dragon Master arenas. [Host or join](docs/guides/multiplayer.md) on a trusted LAN
  or private VPN, including [dedicated servers for Windows and Linux](docs/guides/multiplayer.md#run-a-dedicated-server).
  Everyone needs the same release, disc region and required packs.
- **Level and mod editor**: place creatures, write dialogue and connect levels, follow the
  [editor task guides](https://chrisvjrooyen.github.io/Drakan2PC/guides/editor-tasks.html) to build a puzzle or an
  arena, then [share your mod pack](docs/guides/mods.md). [Editor guide](docs/guides/editor.md)
- **Save Game Editor**: change items, skills and quest progress in a local save. [Guide](docs/guides/save-editor.md)
- **Order of the Flame**: play the first Drakan in the same engine, [converted from your own copy](#order-of-the-flame).

To play it the original way, choose 30 FPS, the original menus and inventory and classic bow aiming in PC Settings.

### Order of the Flame

*Drakan: Order of the Flame* (1999) is the PC game that came before The Ancients' Gates. If you own it, Setup can
convert its campaign from your install folder into a local campaign pack that runs in this engine. Pick your Order of
the Flame folder in Setup (or pass `--ootf-source` on [Linux](docs/guides/linux.md#order-of-the-flame)), then choose
**Switch Campaigns → Drakan: Order of the Flame** in the game. Both campaigns keep separate saves, and the
Order of the Flame bow handling and twin-stick layout work in The Ancients' Gates too.

The conversion is still being played through and tested; see the [Order of the Flame status](docs/status/ootf-port.md).
No files from either game are included, and the pack you create stays on your computer.

## Get involved

[Build from source](BUILDING.md) · [Developer documentation](docs/README.md) ·
[Report an issue](https://github.com/chrisvjrooyen/Drakan2PC/issues/new/choose) ·
[Star the project](https://github.com/chrisvjrooyen/Drakan2PC/stargazers)

## Licenses

The project is licensed under the [GNU General Public License v3.0](LICENSE). Third-party components keep their own
licences; see [LICENSES.md](LICENSES.md) and [THIRD_PARTY.md](THIRD_PARTY.md).

## Legal notice

Drakan2PC is an unofficial fan project. It is not affiliated with, endorsed by or sponsored by Surreal Software,
Sony Interactive Entertainment, Warner Bros. Games or any other holder of rights in *Drakan: The Ancients' Gates*.

- **Bring your own game.** Source and installer packages contain no disc images, game executables,
  translated game code or playable game data. The game is built locally from a disc image you make from a disc you own.
  Documentation links to separately hosted screenshots and short demonstration clips; these are not game packs.
- **Use your own disc.** Do not download disc images you do not own, and do not share disc images, built games or
  files generated from your disc. This project does not support piracy.
- **Trademarks.** Drakan is a trademark of its respective owner. PlayStation and PS2 are trademarks of Sony
  Interactive Entertainment Inc. NVIDIA, RTX and DLSS are trademarks of NVIDIA Corporation. All other trademarks
  belong to their owners and are used only to identify the products they refer to.
- **No warranty.** The software is provided as is, without warranty of any kind, as set out in the GPL.
- **Rights holders** with concerns about this project can open an issue on this repository to contact the maintainer.
