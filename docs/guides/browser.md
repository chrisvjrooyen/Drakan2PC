# Play in your browser

The browser player opens a **browser build you created locally** plus your own ISO. The website is a launcher; it does not provide a prebuilt game or upload the files you choose.

![Rynn in Surdana in the browser player](https://github.com/chrisvjrooyen/Drakan2PC/releases/download/site-media-20261028/browser-gameplay.jpg)

## What you need

Building the browser version has the same build specs as the [Windows](install.md#build-specs-one-time-about-one-to-two-hours) or [Linux](linux.md#build-specs-one-time) game (16 GB of memory or more), plus WSL with Ubuntu on Windows. To play it:

- A current desktop Chrome or Edge browser with WebGPU, local folder access, WebAssembly threads and SIMD support, on a GPU the browser enables WebGPU for, and 8 GB of memory.
- Your locally built `DrakanPC-web` folder for PAL or `DrakanPC-usa-web` folder for USA. It contains `index.html`, `drakan.js` and `drakan.wasm`.
- The same ISO you built the game from. [USA disc support](install.md#usa-disc-support)
- Optionally, a locally generated HD texture folder.

Mobile browsers and browsers without the required folder-access API cannot use the hosted launcher. The launcher will show a compatibility message.

## Create the browser build

On Windows, select **browser version** in the installer; this requires WSL with Ubuntu. From a source checkout, use the existing build pipeline:

```powershell
pwsh scripts/buildtool/Build-LocalGame.ps1 -IsoPath "D:/MyDiscs/Drakan.iso" -TargetPlatform web
```

Use `-Incremental` when rebuilding an already prepared work directory. Build one target at a time. Linux instructions and additional requirements are in [Build from source](../../BUILDING.md#linux-and-browser-iso-builds).

## Open your local files

1. Open the [Browser player](../../runtime/web/pages/index.html) on the project website.
2. Choose the folder for your build under `dist`.
3. Choose your ISO. Optionally choose an HD texture folder.
4. Press **Play** and allow read access if the browser asks again.
5. Follow the game's initial click prompt to enable audio and mouse interaction.

<!-- media:browser-launcher -->

The website remembers file handles in this browser profile. Access can be revoked by browser settings or after moving files; reselect the folder and ISO if needed.

## Play through the local launcher

Run `Play-Browser.cmd` on Windows or `Play-Browser.sh` on Linux from your build folder. The launcher provides the HTTP headers the threaded build needs.

## Saves belong to the browser profile and site

Browser saves and settings live in IndexedDB. Each disc keeps its own settings and saves. Keep the **same disc, browser profile and origin** when returning to them. The GitHub Pages player and a localhost player have separate storage. Clearing site data or using a temporary/private profile can remove progress.

When a storage error appears, use **Retry** and resolve storage access before closing the page. See [Saves & updates](saves.md).

<!-- media:browser-title -->

## Feature differences

The browser uses the shared WebGPU renderer through the browser's own WebGPU. Modern menus, PC Settings, quicksave / quickload (F5 / F8), narration subtitles, modern bow aim and the FPS counter (F2) work as on Windows; DLSS and hardware (DXR) ray tracing are Windows only, and widescreen and the modern Tab inventory are Windows only for now. See [Platforms & portability](../reference/portability.md).
