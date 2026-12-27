# Graphics & PC settings

Press **F1** for PC Settings. Some options depend on your platform and GPU; Windows has the most.

![PC Settings categories in the native Linux player](https://github.com/chrisvjrooyen/Drakan2PC/releases/download/site-media-20261028/pc-settings.jpg)

## Apply changes

Use **Apply** or **OK** to keep changes. **Cancel**, F1 or Esc discard uncommitted edits. Display changes can prompt you to keep the new mode; if you cannot see it, allow the confirmation timeout to revert. A restart prompt identifies settings that cannot change during play.

For manual editing on Windows, close the game and edit `drakan.ini` or `drakan_input.ini` in `dist/DrakanPC`. Existing settings survive an incremental rebuild.

## Frame rate: 30, 60 or uncapped

**World frame rate** selects the game's world-update mode. Choose **30** for the original cadence, **60** for up to 60 FPS, or **Uncapped** to allow higher frame rates. The change requires a restart. Actual performance depends on the scene, CPU, GPU and enabled effects.

**VSync** and the **presentation limiter** govern display pacing separately. Setting the presentation limiter to 60 does not by itself select the 60 FPS world mode.

The supplied Windows `Play-Original30.cmd` launcher is another way to run the world at its original cadence.

<!-- media:frame-rate -->

## Resolution, aspect ratio and fullscreen

Choose a window size, internal render scale and aspect ratio. Widescreen widens the 3D view; menus and movies stay 4:3.

Use F11 or Alt+Enter for borderless fullscreen on Windows. On Direct3D 11 shared-memory GPUs, **Auto** renders at the original 1× internal resolution and scales the result to the window. A fixed scale lets you trade frame rate and memory for a sharper image.

![Display settings in the native Linux player](https://github.com/chrisvjrooyen/Drakan2PC/releases/download/site-media-20261028/display-settings.jpg)

## Optional visual enhancements

| Feature | Purpose | Requirement / control |
| --- | --- | --- |
| Texture filtering and anisotropic filtering | Improve texture sampling | Windows renderer settings |
| Live texture upscaling | Scale decoded textures at runtime | Select the filter/factor; disable for native textures |
| HD texture replacement | Use locally generated replacement images | A texture pack and the HD textures setting |
| Ground texture distance | Hills and mountains keep their ground textures further out before the coarse far colour map takes over | PAL and USA discs, `terrain_distance` 1 (original) to 4 in the Textures section; about twice the terrain drawing work at 2 |
| Terrain detail | Fine surface detail and large-scale variation on the ground and mountains, fixed in the world | Direct3D 11 renderer; `terrain_detail` (off by default) and `terrain_detail_strength` (0.25 to 2) in the Textures section; off shows the terrain as before |
| Cliff textures | Steep mountain faces take their texture from the side so it is no longer stretched into streaks; patches of grass and rock on such faces move | Direct3D 11 renderer; `terrain_cliffs`, off by default |
| Material detail | Shade the relief inside HD textures (stones, planks, rock) from the level's light; Off, Hard surfaces or All | The Direct3D 11 renderer, the HD texture pack and its material maps (made by the same build step) |
| Vertex processing | Where the 3D shapes are worked out: on the processor (the original way) or on the graphics card; the picture is the same and it can be switched back at any time | `vertex_processing` = `auto` (default: the graphics card on NVIDIA, the processor elsewhere), `gpu` or `cpu` in the Performance section; live. Until a renderer has the graphics card path, every value uses the processor |
| Upscaling: DLSS or FSR | Draws the 3D scene smaller and rebuilds the full size; DLAA and FSR's Native AA only smooth edges. It helps where the graphics card is the limit (large windows, heavy scenes) and does little or nothing where the processor is | DLSS: an NVIDIA RTX GPU. FSR: any GPU with Direct3D 12. A Windows build that has the vendor's files. `upscaler` = `auto` takes DLSS where it runs, else FSR |
| DLSS 5 neural rendering | NVIDIA's model gives faces, clothes, bark and rock more depth. It always costs frames: about a quarter at 4K with half resolution, about half at 4K with output resolution, about a fifth at 1080p. It never makes the game faster | An NVIDIA GPU and driver that support it, and NVIDIA's own `nvngx_dlssnr.dll` in the `nr` folder of the game. Off by default; the rows appear in Video once the file is there. "Keep the game's colours" is on; without it skin and clothes change colour |
| Frame generation | The graphics card adds an image between every two frames of the game, so movement looks smoother. The game itself does not run faster and does not react sooner | Any graphics card with Direct3D 12, the Direct3D 11 renderer and a build with AMD FSR or NVIDIA's frame generation files. It pauses by itself when the game alone fills the screen (from about 58 fps on a 60 Hz screen) and starts again below about 51 fps. With VSync the game itself then runs at no more than half of the screen's refresh rate. Off by default |
| Frame generator | What makes the extra images: Automatic takes AMD FSR, or NVIDIA DLSS in a build without AMD's files | NVIDIA DLSS needs a GeForce RTX 40 or 50 card, Windows' "Hardware-accelerated GPU scheduling" and a build with NVIDIA's Streamline files. Setup downloads them when you tick **DLSS Frame Generation**, or say Yes before an update. If movement with NVIDIA DLSS does not look smoother with VSync off, turn VSync on |
| NVIDIA Reflex | Keeps the delay between your input and the picture short while NVIDIA DLSS makes the extra images | Only with NVIDIA DLSS as the frame generator. DLSS cannot run without it, so Off acts as On |
| Ray-traced water and shadows | Optional rendering effects | Compatible DirectX Raytracing hardware and a build with DXR support |
| Living foliage (experimental) | Grass, flowers and ferns bend in the wind and away from you; with Grass and leaves the leaves of trees flutter too while trunks and branches stay still; Whole trees is the first version | PAL and USA discs, `foliage_wind` = `off`, `grass`, `all` or `classic` in the Display page's Vegetation section, strength 0.25 to 2 |
| Character detail distance, object draw distance | Characters keep their detailed model further away. People, plants and props are drawn further out before they fade. | PAL and USA discs. `lod_distance` (1 to 8) and `draw_distance` (1 to 4) are in Display under Models. Pickups use a fixed 4× multiplier up to the level's view distance. "Keep large objects at their distance" (`draw_distance_taper`, on) saves most of the cost of extending large props. |
| HD movies | Replace selected FMVs with locally upscaled video | Local movie pack and `hd_movies` enabled |

Every feature can be turned off. An option marked unavailable needs hardware or a build component you do not have.

<!-- media:rt-compare -->

<!-- media:dlaa-compare -->

See [HD textures, video & subtitles](extras.md) for local packs, and the [DLSS reference](../reference/dlss.md) for current integration status and historical notes.

## Gameplay and interface choices

<!-- media:modern-inventory -->

Under Gameplay, select the **Modern** or **Original** inventory, title, pause and save/load screens where supported. The Tab inventory setting applies the next time that screen opens. Dedicated I inventory-strip and M map views are configured independently.

With **Original** selected, click **PC Menu** below the title or pause menu, or press **P** (Y on Xbox,
Triangle on PlayStation). On the title screen, you can continue your latest save, choose a campaign,
open PC Settings or [start a multiplayer game](multiplayer.md#find-the-multiplayer-menus).
During a pause, the page shows your location, objective and character stats. **Quit** lets you choose
the title screen or the desktop. **Back** returns to the game's pause menu and keeps the game paused.
**F1** still opens PC Settings directly.

Dual wielding is optional. Modern bow aiming belongs to the mouse settings. See [Controls & combat](controls.md) for both.

Gameplay > Developer > **Developer debug menu** unlocks the game's own debug menu, left on the disc by its developers: press **F3** during play for cheats (invincible, fly, level up, spells, health, gold), teleport and render switches. Up/Down pick an option, Left/Right change it (hold Shift for 10, Ctrl for 100), Enter runs it, PgUp/PgDn turn the page, F3 or Esc closes it. Rynn stands still while it is open. On a controller, hold **L3 + R3** (click both sticks) for half a second to open or close it; the D-pad, Cross, Square/Circle and the shoulder buttons work inside. The key can be changed under Controls (Interface > Debug menu) and the controller shortcut under Controls > Gamepad. Save first: some options can break a game in progress.

## Sound, language and subtitles

In **Options → Audio**, **Game volume** controls the native mix, **Music volume** controls the music, and **Output volume** scales the final mix. PAL builds also offer independent **Voice volume** and **Effects volume** controls. Language selects the matching text and voice tree from your disc and may require restarting.

Gameplay dialogue uses the game's **Show Subtitles** option. **Narration subtitles** controls the added intro/outro SRT overlay, with an independent text-size setting. No narration text appears unless matching local SRT files are installed.

## Issue reporting

In the game's Options, open **Gameplay** and turn off **Show Report an Issue** to hide the shortcut in the title menu, pause menu and PC settings. Windows Setup offers the same choice under **Game options**, alongside the modern menus option. Crash prompts are controlled separately.

The reporting link opens an editable GitHub draft with the build, platform and disc version when available. A report from the pause menu also includes the current campaign and location. Review the saved session log before attaching it.

For more detail, change `deep_logging` to `1` under `[general]` in `drakan.ini` beside the game executable. Restart,
reproduce the issue, then choose **Report an Issue**. If the game freezes on Windows, attach `drakan.log` from the
game folder before starting the game again. Set `deep_logging` back to `0` and restart when you are done.

## CPU cores

Gameplay > Performance > CPU cores sets how much of your processor the game may use (Automatic, or 4, 6, 8, 12 or 16 cores). Leave it on Automatic unless you have a reason to change it. It takes effect the next time you start the game. For an exact set, write a hex mask in `drakan.ini` (or the environment variable `DRAKAN_CPU_AFFINITY`):

```ini
[general]
cpu_affinity = 0xFFF   ; the first 12 logical processors (bit 0 = processor 0)
; cpu_affinity = cores:8 ; the first 8 allowed processors
; cpu_affinity = auto    ; let Windows choose (default)
```

A mask is intersected with the processors Windows allows the game to use; a mask with none of them is ignored and the log says so (`[drakan] cpu_affinity: ...`). Only the first processor group (64 logical processors) is addressed, and the setting does nothing outside Windows. To limit the processors used while building the game, use `-CpuAffinity` on the build script instead.

## Original-style setup

Choose 30 FPS, 4:3, original menus and inventory, Classic bow aiming and no dual wielding, and turn off HD textures, upscaling, DLSS and ray tracing.
