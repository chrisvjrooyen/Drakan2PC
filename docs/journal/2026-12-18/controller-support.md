# Controllers beyond XInput, and their button icons

## Finding

Windows input was XInput only (`pollXInputGamepad`). PlayStation, Switch, Stadia and unbranded DirectInput pads did
nothing unless Steam Input or DS4Windows presented them as an Xbox pad. Button prompts had to be chosen by hand from
Xbox, PlayStation 5 and PlayStation 2.

## Change

* DirectInput 8 host (`runtime/input/src/DirectInputPads.cpp`) beside XInput, with SDL 3.4.22's DirectInput mappings as
  data (`third_party/sdl-gamepad-db`, zlib). One pad is in use at a time, never a merge of two.
* Icon sets by detected family, `ui_prompts = auto` and `custom`, labels per button and per controller.
* Current behaviour: [input.md](../../reference/input.md) "Controllers on Windows" and
  [ui-prompts.md](../../reference/ui-prompts.md) section 14.

SDL itself was not linked: the DirectInput API ships with Windows, so the builder kits need no new library, and the
part that knows the pads is the mapping table.

## Checked

* `controller_test`: mappings of DualSense, DualShock 4 (two ids), Stadia, Switch Pro and two ShanWan pads, resting
  triggers, guessed layouts, icon detection, labels. `settings_test`, `settings_schema_test` and `ui_test` cover the
  settings, the layout page and the text.
* In the game with a copy of the play folder's settings: `custom` labels in the original inventory's hints and the
  settings pages, and `auto` without a controller.

## Not checked

No pad of any kind has been tried on Linux, in the browser or on Android, nor the Bluetooth changes below.
No DirectInput pad has been tried in the running game. The test PC's ShanWan pad (2563:0526) has its game controller
interface disabled in Device Manager (code 22), so Windows offers it to no program. Open: button presses, hot plug and
`auto` icons with a real pad of each family.

## Bluetooth and the other platforms

Follow-up the same day. What was wrong, from reading the code:

* Windows: a pad that did not answer at once after connecting, or that Windows kept listed while it slept, was lost until
  the next plug event. A PlayStation or Switch pad that another program had switched to its long Bluetooth report looked
  connected and dead. The DualSense Edge has no line in SDL's DirectInput table and got the wrong guess.
* Linux: pads outside GLFW's table, which lists many only with their USB bus number, were ignored. The first pad always
  won, and `ui_prompts = auto` never found one at start.
* Browser: pads without the standard mapping were ignored, and no name reached the icons.
* Android: no name reached the icons, pads without a key layout did nothing, triggers needed half a pull, and a pad that
  went away kept its buttons held.

Current behaviour: [input.md](../../reference/input.md). Checked: `controller_test` on Windows and Linux (long reports,
Linux layouts, pad choice), `web_gamepad_cases.js`, and the changed sources compiled with the Linux, Emscripten and NDK
compilers. No full Linux, browser or Android game was built.
