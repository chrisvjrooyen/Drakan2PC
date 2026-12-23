# DLSS frame generation: the check on the real screen

One full-screen run on an RTX 5080 (driver 617.14), 3840x2160 at 60 Hz, VSync on, game limited to 30 fps, DLSS 2x.
The screen was recorded with desktop duplication at 120 samples per second while she ran and turned for 9.5 s.

| What | Result |
| --- | --- |
| Images on screen | 60.0 per second (30 of the game, 30 generated), none skipped, counted by Windows |
| Stops and starts at full speed | 10 of 10 clean, 56 to 76 ms to start, 68 to 107 ms to stop |
| Pixels of the health display itself | the same in generated images: 15.7 against 16.0 in sharpness, mean difference 0.5 of 255 |
| World beside the health display | **fault**: a dark red smear under it in 89 of 467 images, only in generated ones, while the camera turns |
| Settings menu over it | **not tested**: a scripted `key tap F1` never reaches the overlay's hotkey |

So DLSS frame generation stayed out of the settings until the second run below.

AMD FSR frame generation has no such smear: 0 of 209 images of an earlier recording at 1920x1080 with the display in
view. It was given the world without the HUD, as DLSS was.

## The likely cause and the change

NVIDIA's guide asks for two pictures: the world without the HUD, and how much the HUD covers each pixel. Only the first
was handed over, so the red of the health display could be taken for a part of the moving ground.

The second is now computed from the finished image and the one without the HUD (`src/framegen_interface.h`), handed over
as `kBufferTypeUIAlpha`, and DLSS is asked to generate the HUD on its own (`enableUserInterfaceRecomposition`). The
shader is tested off screen (`framegen_interface`).

## The second run

Same screen and settings, one run. She ran and turned while `GSR_FRAMEGEN_INTERFACE=3` changed what DLSS is told every
3 seconds; images within 0.7 s of a change are left out.

| What makes the images | Images | With the smear | Largest |
| --- | --- | --- | --- |
| DLSS, not told about the HUD (as in the first run) | 130 | 48 | 5964 pixels |
| DLSS, told what the HUD covers | 194 | 22 | 1936 pixels |
| **DLSS, told, and the HUD generated on its own (default)** | 188 | **0** | 0 |
| AMD FSR | 194 | 0 | 0 |

The coverage alone is not enough, the HUD has to be generated on its own. Two rows of eight consecutive images were also
looked at: the display is sharp and stands still, the ground beside it is clean. The settings menu and the pause screen
over it are clean as well; generation pauses there. DLSS showed 54 to 60 images per second (the changes of the test
switch cost some), FSR 60.

DLSS is therefore offered as a choice with VSync and as 2x. Automatic stays with FSR. Not seen yet: other places of the
HUD (compass, messages, the magic display on the right), long play, other cards, screens above 60 Hz.

## VSync is no longer required

DLSS was only allowed with VSync because without it neither the recording nor `GetFrameStatistics` saw its images
([frame-generation.md](../2026-12-22/frame-generation.md#dlss-seen-with-vsync-not-seen-without)). That was a rule of this
port, not of NVIDIA. NVIDIA's guide says that other tools may miss images that the graphics card spaces out itself, so
the measurement cannot prove that they are missing on the screen. The owner decided to drop the rule. DLSS now follows
the VSync setting like FSR, the Reflex row is open in both cases, and 2x stays the limit.
