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

So DLSS frame generation stays out of the settings.

AMD FSR frame generation has no such smear: 0 of 209 images of an earlier recording at 1920x1080 with the display in
view. It was given the world without the HUD, as DLSS was.

## The likely cause and the change

NVIDIA's guide asks for two pictures: the world without the HUD, and how much the HUD covers each pixel. Only the first
was handed over, so the red of the health display could be taken for a part of the moving ground.

The second is now computed from the finished image and the one without the HUD (`src/framegen_interface.h`), handed over
as `kBufferTypeUIAlpha`, and DLSS is asked to generate the HUD on its own (`enableUserInterfaceRecomposition`). The
shader is tested off screen (`framegen_interface`). **Whether the smear is gone has not been seen yet**: that takes
another run on the real screen. `GSR_FRAMEGEN_INTERFACE=<s>` shows the three ways in turn within one run, to compare
them.
