Drakan: The Ancients' Gates source and builders for Windows, Linux and Android.


**You need your own PAL (SCES-500.06) or USA (SCUS-971.28) disc image.** The download contains source code, build scripts
and build tools only: run `DrakanPC-Setup.exe`, pick your `.iso`, and the game is built on your PC (one to two hours
the first time). No game files are included or downloaded.

PAL and USA are supported. USA is English only. Convert English saves between editions with
the save editor or builder tools. Build Order of the Flame with the ISO you play from.
The pack converter checks each replacement against both discs.

- `DrakanPC-Setup.exe`: guided installer (bundles PowerShell, Python and the prebuilt recompiler).
- `DrakanPC-Builder.zip`: the same builder as a zip, for people who already have PowerShell 7, Python 3.11+ and Node.js 22.18+ (no Git needed). It asks where the game goes on its first run.
- On Linux, extract `DrakanPC-Builder.zip` and run `bash scripts/buildtool/Build-Drakan.sh "/path/to/Drakan.iso"` from the extracted folder. Add `--appimage` to build a private x86-64 AppImage.
- **Android.** The installer builds for ARM64. For x86-64, use the builder ZIP with `-AndroidAbi x86_64`. On Windows, select **Also build a private Android APK** in the setup wizard. It downloads missing JDK and Android SDK tools on first use and prompts you to review the Android SDK licenses. It builds Windows first and writes the APK to `build/game-android` for PAL or `build/game-android-usa` for USA. The APK contains your own ISO. Keep it private. The guide also covers the CLI on Windows and Linux. Install the matching APK on a 64-bit ARM or x86 device with
  Android 8 or later and a Vulkan GPU. Open **Drakan PC** to start the game with touch controls or a controller.
  [Android build guide](https://chrisvjrooyen.github.io/Drakan2PC/guides/android.html)
- `DrakanEditor-Setup.exe` / `DrakanEditor-Portable.zip`: the level and mod editor. `DrakanSaveEditor-Setup.exe` /
  `DrakanSaveEditor-Portable.zip`: the save editor. They read your own disc image and saves; no game data is included.
- `DrakanServer-win64.zip` / `DrakanServer-linux-x64.zip`: the dedicated multiplayer server for co-op and deathmatch,
  for Windows or Linux (x86-64, glibc 2.35+). Unzip it, edit `server.ini` and run `DrakanServer.exe` (`./DrakanServer`
  on Linux); Windows players join either one with **Multiplayer > Join Game**. It needs no disc image and holds no game
  data.
  [Run a dedicated server](https://chrisvjrooyen.github.io/Drakan2PC/guides/multiplayer.html#run-a-dedicated-server)
- Browser version. Choose a PAL or USA ISO and enable the browser build in the installer (needs WSL with Ubuntu).
  Play with `Play-Browser.cmd` or on the [browser player page](https://chrisvjrooyen.github.io/Drakan2PC/browser.html).

**Antivirus warnings.** Windows Defender checks the downloads before publishing. The VirusTotal section below
reports the results from other engines, including any detections. A matching SHA-256 confirms that your copy matches
the release; it does not prove the file is safe. Compare `Get-FileHash .\DrakanPC-Builder.zip` with `SHA256SUMS.txt`,
or use `EDITOR-SHA256SUMS.txt` for the editor downloads. If your scanner blocks a file, do not bypass the warning.
[Open an issue](https://github.com/chrisvjrooyen/Drakan2PC/issues) with the exact filename, checksum and detection name
so the maintainers can investigate.

See the [README](https://github.com/ChristopherVR/Drakan2PC#readme) for requirements, controls and the legal notice.
