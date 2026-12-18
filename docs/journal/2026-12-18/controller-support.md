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

No DirectInput pad has been tried in the running game. The test PC's ShanWan pad (2563:0526) has its game controller
interface disabled in Device Manager (code 22), so Windows offers it to no program. Open: button presses, hot plug and
`auto` icons with a real pad of each family, and the Linux family detection (`drakan_input_glfw.cpp`), which was not
compiled here.
