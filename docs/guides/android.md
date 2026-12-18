# Install on Android

Use your own PAL SCES-500.06 or [USA SCUS-971.28 (English only)](install.md#usa-disc-support) ISO.
Build the private APK on an x86-64 Windows or Linux PC. The device needs Android 8 or later, Vulkan
and either ARM64 or x86-64. With Android platform tools and USB debugging enabled, check the device with

```sh
adb shell getprop ro.product.cpu.abilist
```

| Listed ABI | Build option | APK |
| --- | --- | --- |
| `arm64-v8a` | `-AndroidAbi arm64-v8a` (default) | `DrakanPC-arm64.apk` |
| `x86_64` | `-AndroidAbi x86_64` | `DrakanPC-x86_64.apk` |

32-bit devices cannot run these APKs. ARM64 has gameplay coverage. The x86-64 checks cover the runtime,
renderer link and launcher. Full gameplay on x86-64 still needs verification.

## Set up the builder

On Windows, run `DrakanPC-Setup.exe` from a release with Android support. For the CLI on Windows or Linux, extract `DrakanPC-Builder.zip` or use a source checkout with PowerShell 7 and Python 3.11 or newer.
[Windows installer](https://github.com/chrisvjrooyen/Drakan2PC/releases/latest/download/DrakanPC-Setup.exe) · [Builder ZIP](https://github.com/chrisvjrooyen/Drakan2PC/releases/latest/download/DrakanPC-Builder.zip)

Run commands from the extracted `DrakanPC-Builder` folder. If your release predates `-AndroidAbi`,
use a [recursive source checkout](../../BUILDING.md) for x86-64.

The Android builder downloads missing JDK and Android SDK tools on first use. Keep the build window open so you can review the Android SDK licenses and decide whether to accept. No system-wide JDK or SDK installation is required. Allow several gigabytes for the downloaded tools. The builder caches them for later builds next to the Android work folder, or in a shorter per-user cache on Windows if the build path is long. A download failure or declined license stops only the Android build when building both PC and Android from Setup. If you already have compatible tools, you can point the builder at them with `JAVA_HOME` and `ANDROID_HOME` (or `ANDROID_SDK_ROOT`).

## Build and install the APK

**Windows release installer (ARM64).** Run `DrakanPC-Setup.exe`, select your ISO, and tick **Also build a private Android APK** under **Other options**. Leave **Build now** selected. Setup builds Windows first and then the APK. Android is off by default. Find the private APK and signing key in `build/game-android` for PAL or `build/game-android-usa` for USA. Keep the key for future updates. If Android setup was cancelled or interrupted, run the **Rebuild Drakan** shortcut to retry.

**Command-line alternative.** From the extracted builder folder or source checkout, run the build command with the path to your ISO. Use a separate work directory per disc, such as `build/final-game-usa` for USA.

```sh
pwsh -File scripts/buildtool/Build-LocalGame.ps1 -IsoPath "/path/to/Drakan.iso" -TargetPlatform android -AndroidAbi arm64-v8a -WorkDir build/final-game -Jobs 4
```

For x86-64, change `arm64-v8a` to `x86_64` above and install `DrakanPC-x86_64.apk` below.

Copy the APK to your device and open it to install it privately (allow installation from the file manager if prompted). Alternatively, enable USB debugging, connect your device to your PC, and install with `adb`. Use the path to the APK produced by your build.

```sh
adb install -r build/final-game/DrakanPC-arm64.apk
```

Add `-Incremental` when reusing the work directory. Keep its `android-local.keystore` so updates install over your existing app and saves. The APK contains your ISO and locally compiled game code. Keep it private and allow space on the device for the full APK.

Open **Drakan PC** to start the game. It reads the ISO directly from the APK. The PAL and USA apps can be installed together and keep their memory cards in separate app storage.

## Play with touch

The map below shows the objectives you can tap. Its keyboard shortcut applies to the PC version.

<!-- media:fullscreen-map -->

Tap menu entries, inventory tabs, items and map markers directly. Tap an equipment item to use or equip it. In a shop, tap stock to buy it or tap an item in your Equipment tab to sell it, then tap the confirmation choice. Drag controls such as volume sliders and movable inventory items. Use the on-screen **Back** button in the upper right of the original game menus or the Android Back action.

Drag the lower-left control to move and swipe the right side to look or aim. Hold **Crouch** beside the movement
control. Tap **Lock** to acquire or release a target, and **Cycle** to switch to the next available target. The
three round buttons handle attack, jump and interaction on foot, and breath, climb and dive on Arokh. Tap **More**
beside movement for the remaining actions. You can move while holding another control with a second finger.
Touch prompts appear in the menus. Bluetooth and USB game controllers work, with their own button icons in the menus. Using a game controller hides the on-screen gameplay controls until you touch the screen.
Android uses the modern title menu for touch navigation. The Options menu includes settings for a connected controller.
In Options, swipe up or down to scroll the settings list. Swipe left or right across the list to switch tabs, or tap a tab directly.

Gameplay uses the phone's landscape aspect by default. The title artwork extends to the edges while keeping its
original proportions in the center. Movies keep their original framing. Change **Aspect ratio** in the display
settings if you prefer a narrower view. Vulkan defaults to PS2 internal resolution and scales the image to the display.

## Install HD textures

The Android builder stages your local HD texture pack in `build/final-game/android-hd/textures` when it finds a pack in `local/textures` or an existing PC play folder. Use `-TextureDirectory "/path/to/textures"` to select a different pack. The full desktop pack is too large to fit alongside the ISO in a single APK, so the builder stages it for a separate transfer.

After installing the APK, close the game and copy the staged textures to the app's storage over USB.

```sh
adb push --sync build/final-game/android-hd/textures /sdcard/Android/data/org.drakanpc.game/files/
```

For the USA APK, use `/sdcard/Android/data/org.drakanpc.game.usa/files/` as the destination. The game loads the replacements when you reopen it with **HD texture replacement** enabled under Display.

## Include Order of the Flame

The converted Order of the Flame campaign requires a pack built for the same PAL or USA disc as the APK.

Pass `-ModDirectory "/path/to/mods"` when the directory contains your locally converted `ootf-levels.zip`. For example, use `-ModDirectory dist/DrakanPC/mods` if the pack is already installed in your local PC play folder. The private APK installs the pack on the first launch and enables it for new installs. In **Switch Campaigns**, tap a campaign to see its cover and description, then tap **Play**. Allow space for the installed pack in addition to the APK.

Keep passing `-ModDirectory` on incremental builds that should include the campaign. The app keeps existing campaign saves and activation settings when you install an update.
