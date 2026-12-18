# Input: pad -> game data flow and mouse + keyboard hook plan

Status: static analysis only (Ghidra 12.1.4 headless, no runtime verification yet). Confidence labels:
**[H]** read directly from decompiled code, **[M]** inferred from code + data, **[L]** guess, must be confirmed at runtime.
All addresses are EE virtual addresses in `SCES_500.06`. Function names are applied in the Ghidra project and listed in
`analysis/input/names.csv`; decompiled C of every named function is in `analysis/input/*.c`; data tables dumped to
`analysis/input/tables.txt`.

Note: `docs/reference/iop-and-io.md` quotes libpad entry points 4 bytes off for some functions. Ghidra function entries are:
`scePadInit` 0x4b0948, `PortOpen` 0x4b0ba8, `Read` 0x4b0ef8, `GetState` 0x4b0f78, `SetMainMode` 0x4b1490, `SetActDirect` 0x4b1548.
Use the `functions.csv` entry addresses for hooks.

## Controllers on Windows (2026-12-18)

`pollHostGamepad` (`runtime/input/src/HostInput.cpp`) gives gameplay and the settings overlay one controller:

| Source | Devices | Notes |
|---|---|---|
| XInput | Xbox pads and everything that presents itself as one (Steam Input, DS4Windows, most "X / D" switch pads in X) | USB ids come from `xinput1_4.dll` ordinal 108, for the icons only |
| DirectInput 8 (`DirectInputPads.cpp`) | Every other HID game controller | Devices with `IG_` in their path are XInput pads and skipped; so are those in `SDL_GAMECONTROLLER_IGNORE_DEVICES` (Steam sets it for pads it wraps) |

* Pads are never merged. The current one stays until it is idle and another is used; a button press also beats a stick.
* The DirectInput thread opens devices background / non-exclusive and sleeps on their events and on
  `WM_DEVICECHANGE` (hot plug). Only a device that reports `DI_POLLEDDEVICE` is polled, every 4 ms.
* Layouts (`ControllerMap.h`): SDL's DirectInput mappings (`third_party/sdl-gamepad-db/dinput.inc`), then for an unknown
  pad a guess: 15 or more buttons = the Android order, fewer = the PlayStation order. `gamecontrollerdb.txt` next to
  `drakan_input.ini` and `SDL_GAMECONTROLLERCONFIG` win over both. Buttons are numbered in DirectInput order, axes by
  rank among X Y Z Rx Ry Rz slider slider, as in SDL, so SDL's lines apply unchanged.
* Mappings are by position: `a` (bottom) is Cross. Analog triggers press at 30 / 255 and are ignored until they leave
  their power-on value, which reads as half pressed.
* A guessed "joystick" (not a gamepad by Windows' own class) counts after its first button press, because a throttle's
  axes rest off centre. Wheels, flight sticks and the like are ignored unless a mapping names them.
* Bluetooth pads come through the same two interfaces, the two Xbox Bluetooth kinds through XInput. A pad that stops
  answering is disconnected at once and tried again every second while Windows still lists it; one that is listed
  before it answers is tried ten times.
* PlayStation 4 / 5 and Switch Pro pads have a second, long Bluetooth report (`ControllerReports.h`; DualShock 4 0x11 to
  0x19, DualSense 0x31, Switch Pro 0x30 / 0x21). Steam, DS4Windows and emulators switch a pad to it, and DirectInput then
  sees no movement until the pad is turned off. The thread reads the reports itself beside DirectInput and uses the long
  one when it comes. It never writes to the pad, so it does not switch the mode for other programs.
* Not supported: Switch Pro over USB (needs a handshake DirectInput cannot send; Bluetooth works), a PlayStation 3 pad
  without a driver, rumble.
* `controller_probe [seconds]` (runtime tests build) prints the pad the game would use, its icons and what it sends.

### Linux, browser, Android

All of them use one pad at a time by the rule above (`PadChoice.h`; `choose` in `gamepads.js`; Android follows the device
that sent the last event) and report its name and ids for the icons. USB and Bluetooth pads come the same way.

* Linux (`drakan_input_glfw.cpp`): GLFW's built-in table matches the whole GUID with its bus number, so it misses many
  pads over Bluetooth. `guessLinuxMapping` then builds the line: the kernel drivers' order for PlayStation, Switch and
  Xbox pads, otherwise a likely one. A guessed pad counts after its first button press. Keyboards, touchpads, motion
  sensors, wheels and flight controls are left out by name.
* Browser (`runtime/web/gamepads.js`): the Gamepad API, with a guessed layout when the browser has none. A page sees a
  pad only after a button press, so `ui_prompts = auto` starts with keys in the game's own text.
* Android (`drakan_window_android.cpp`): key and motion events; name, ids and axes from `android.view.InputDevice`.
  Numbered buttons (`BUTTON_1` ...) are read in the PlayStation order. A pad that is gone is noticed within a second.
  The game's own text names the touch controls.

Which icons belong to a pad: [ui-prompts.md](ui-prompts.md) section 14.

## Gamepad layout on foot

In Settings > Controls > Gamepad, **On-foot stick layout** defaults to **Automatic**. Order of the Flame uses left
stick for forward/back and strafe, and right stick for turning Rynn and looking up/down. Other campaigns use the
selected native controller scheme. Select **Twin-stick** to use the new layout in any campaign or **Native** to use
the game's controller scheme. The same choice is saved in `drakan_input.ini` as `[gamepad] layout = auto | native |
twin_stick`.

Twin-stick takes the horizontal turn sensitivity from the native turn axis and uses **Camera follow** to carry the
view with Rynn as she turns. Vertical look uses the game's controller inversion setting. The native Next Target/Strafe
command can rewrite just the turn stick during a pad update. The scoped twin-stick mapping restores the untouched
entry after the update so a combat transition cannot leave both sticks turning Rynn. Menus, spell gestures and mounted
play use the native stick mapping.

## Controller combat layout (issue #18, 2026-11-28)

The controller layout keeps both thumbs on the sticks in combat. All of it works on foot only. Arokh and menus get the
pad unchanged. The scheme's buttons are read from the live keymap (`nativePadButton` for Attack 0x4006 and Crouch
0x4012) on each `beforePadMgrUpdate`, so schemes A, B and C all work.

| Key | Default | Meaning |
| --- | --- | --- |
| `[gamepad] directional_attack` | `modifier` | When the left stick with the scheme's Attack makes a D-pad special move. `modifier` (2026-11-29): while `directional_modifier` is held the left stick is the D-pad. The first held sample is neutral (an Attack pressed with it waits one sample), then the stick is centered and its 8-way direction (0.5 per axis) is sent as D-pad bits on every sample, so Rynn stands, each Attack is the move in the held direction, and the direction can change between attacks without returning the stick to the middle, as with the real D-pad. Releasing the modifier gives the stick back to movement at once. `tap`: the stick crossed 0.5 within 0.25 s of the attack. `always`: any stick push. For `tap` / `always` (`PadSynth`) the choice is made when Attack is pressed, a new attack gets one neutral sample, then Attack plus the D-pad bits, and the left stick is centered for that press. A plain attack leaves the stick alone. `off`: the D-pad only. Needs a drawn melee weapon, like the keyboard version. |
| `[gamepad] directional_modifier` | `L2` | Button (combination) held for `modifier`. It is passed through, so in scheme A L2 still sends Next Target / Strafe and the move faces the target. `NONE` turns the modifier off. |
| `[gamepad] stick_click_crouch` | 1 | L3 also presses the scheme's Crouch button (Cross in A, L2 in B / C). L3 has no native command. Holding L3 + R3 for the debug menu also crouches. |
| `[gamepad] quick_bar_stick` | 1 | While the Quick Inventory button is held (the 250 ms hold) and the bar is shown, the right stick's X axis steps the bar with D-pad Left / Right taps (`QuickBarStickStepper`: push past 0.5, back below 0.3; repeats after 0.4 s, then every 0.18 s; 2 pressed and 2 released samples per step). The right stick is centered in the game's sample meanwhile, so Rynn does not turn. While the stick owns the bar, the bar's other inputs are held released in the game's sample (L1, R1, D-pad Left / Right and the scheme's Attack and Crouch, minus the Quick Inventory button itself), so the native step and confirm paths cannot run beside it. Releasing the button commits (2026-11-29): `QuickSlotDriver::tick(..., fromBar)` confirms the highlighted item with the scheme's Attack whatever it is (a weapon is drawn, or put away when it is the drawn one, a consumable is used). When nothing can be used (an empty index, a refusal, the list changed) the driver presses the scheme's Jump, the bar's native close without use, so the bar never stays open after the release. With `quick_bar_stick = 0` the release equips only a different highlighted weapon, as before. |

## Arokh on mouse and keyboard (2026-11-16)

`[mouse] dragon_mode = mouse` (default from controls v3; `direct` is the same value) steers the controlled Arokh like
mouse look on foot. `InputModule::beforePadMgrUpdate` (`steerDragon`) takes the counts since the last world tick and,
before his controller runs, turns his world transform (`handle + 0x20`, rows of the 3 x 3) about the world up axis
by `-dx x sensitivity_x x dragon_sensitivity` and about his own right axis by `-dy x sensitivity_y x
dragon_sensitivity` (`input/DragonSteer.h`, pure and unit tested). The mouse no longer reaches the right stick
in flight. A count is a fixed angle: there is no dead zone, no full-deflection clamp, no squared response, no rate
lag and no coasting, at any world rate. The game's flight model is unchanged and still integrates keys and pads, so
he flies where the nose points (W while nose up climbs, nose down dives).

| Key | Default | Meaning |
| --- | --- | --- |
| `[mouse] dragon_mode` | `mouse` | `stick` = the 2026-10 path: the mouse is fed into the right stick (rate based, `stick_full_counts`). |
| `[mouse] dragon_sensitivity` | 1.0 | Multiplier of `sensitivity_x` / `_y` while steering Arokh. |
| `[mouse] dragon_smoothing` | 0 | Exponential ease of the counts (ms); every count still arrives. |
| `[mouse] dragon_camera_carry` | 1 | Turns the view with the mouse in the same tick. In flight it also swings the camera position around Arokh. On the ground the native camera controls the eye position, which keeps it from swinging through low ceilings on a mouse turn. |
| `[mouse] dragon_pitch_up` / `_down` | 0.75 / 1.53 rad | Nose limits for mouse pitch. Both Windows editions hold steep downward mouse aim while Arokh hovers. This gives him the angle for the Volcanic sanctum roof shot. |
| `[keyboard] dragon_strafe` | 1 | A / D slide him sideways (left stick X on axis 3, the flight model's lateral input) while the mouse turns him, in flight and on the ground while mounted, with `dragon_mode = mouse` and `stick` and either `look_mode` (issue #11; before 2026-11-16 `stick` kept the PS2 mapping). 0, or `[keyboard] strafe = 0`, keeps the PS2 mapping (A / D turn). |

The keys were already right: W / S = forward / back (axis 2), Space (Triangle) climbs, Ctrl / C (Cross) dives. Mouse
up raises the nose (mouse-look sense) and `invert_y` reverses it. The stick path had the opposite sense: mouse up put
the nose down, as a pad's stick does. Steering stops while a physical right stick or an `RSTICK` binding is active,
in menus, while host-owned or uncaptured, during scripted control (`0x4fbafc`), and while his `+0x94` bit 0 is set
(controller A reads no player input then). With a sequence running, mounted input is held while Arokh is off both
controller update lists (handle `+4 & 0x30` is zero) or the camera remains under scene control (`+0x48` bit `0x2000`).
Either list allows control. At the [Ravenshold caves](../journal/2026-12-13/issue51-ravenshold-cave-input.md),
Arokh can switch from `0x20` to `0x10` while Rynn is on foot and a background sequence keeps running.
The camera keeps the lock through the landing in Alwarren's Meeting Tuiri scene, where the actor's updates resume
before the cinematic ends. While held, all stick axes are centred, queued gameplay presses are discarded, and the pad
keeps Start and Select. Cross is suppressed because it makes Arokh dive. With no active sequence, the list flags
alone never block controls.
His `+0x94` bit 3 (the branch where A does not pitch him) stops the mouse
pitch. Both bits are [M] and were not seen set in flight. Bit 3 is set during a landing but not while he stands or
walks, so the mouse pitch is also held while his instance data `+0x9c` is 1 (on the ground: Ready, Walk, strafe; 0 in
the air; layout field `dragon_grounded`, RAM dumps of Rift World and Wartok Canyons; before 2026-11-16 a 400-count flick
on the ground bobbed his nose by 40 degrees for about a second, [journal](../journal/2026-11-16/save-state-fix.md)). Counts are discarded on mount and dismount. Camera_UpdateLook and its after-hook leave Arokh alone in both modes: controllers A / B call it only in
camera mode 6, and the camera look pitch is not his attitude. On PAL, two native pitch corrections yield while the
mouse owns a steep downward aim. Native movement and collision still run, and the controller resumes pitch correction
when mouse ownership ends. The old `direct` path therefore never steered the
flight. `DRAKAN_DRAGON_MODE` / `_SENS` / `_SMOOTHING` / `_STRAFE` override the file for one run, and
`DRAKAN_DRAGON_TRACE=1` logs one `[dragon]` line per tick ([env flags](env-flags.md)). Older files are upgraded in
place: `dragon_mode = stick` (the default every earlier file was written with) becomes `mouse`, and
`controls_version` becomes 3. F1 > Controls > Arokh has the rows.

With Arokh under control, the default wheel bindings `ACT:0x114` / `ACT:0x115` resolve to the native previous/next
breath commands `0x4034` / `0x4035`. The callbacks run in order on the guest scheduler so the resource loader can wait
and resume during a breath change. Each wheel notch still sends a press and a release.

Target lock on Arokh ([journal](../journal/2026-11-29/arokh-target-lock-indicator.md)): Toggle Targeting (`0x400b`, R2:
`F` and the middle mouse button) calls `0x45ef50` and the dragon's target search `0x45f568` (from `0x27ef30`) locks the
controlled actor's data: `+0x90` bit `0x4000`, target slot `+0x4da`, camera flag `0x10000`. While locked his controller
turns him toward the target every tick, so the mouse steering is undone (0.03 rad from 600 counts). The only indicator
is the native ring of arcs around the target. Natively the search keeps the target while it is within the class range
(property `0xa2` x 2048: 45 x 2048 = 92160 units for the OotF Arokh) and the screen box (properties `0xa3` / `0xa4`), and
unlocks (`0x45ef50(data, 0, 1)`) when no candidate is left. Its sight test (`0x372b70`, ray flags 2) runs only for new
candidates and skips terrain layers (flag 2 skips cell type 2 in `0x374ed0`), so a locked creature behind cave rock stayed
locked at any distance up to the range. Since 2026-11-29 the port releases it through the same `0x45ef50(data, 0, 0)`
(posted to a guest thread; `dragon_lock` in `drakan_input_glue.cpp`, decisions in `input/DragonLock.h`):

* out of sight for 1 s without a break: the target's terrain layer (`+0x7c`) is not on the view layer's `visible` list
  (`0x4dad58 +0x8c`), or the engine ray `0x372b70` with terrain included (flags 0, the lock search's filter) is blocked;
* beyond the native range for 1 s (normally the native search has already let go);
* mount: within 0.5 s of play after Rynn mounts or dismounts him, or after a level load or save restore (a quick save
  keeps the lock, and the quick load restored it before this).

In Order of the Flame, the native candidate check (`0x460238`) also skips Ground Objects (`0x10011`) with no health.
This applies on foot and on Arokh, including after loading a save. The hit handler already treats those objects as
indestructible. [Rift Crystal quicksave verification](../journal/2026-12-02/ootf-rift-quicksave-playability.md)

Each release logs `[dragon] lock released: out of sight|range|mount`; `DRAKAN_DRAGON_LOCK_TRACE=1` logs every locked tick
(distance, range, visible, hidden seconds) and `DRAKAN_DRAGON_LOCK_RAYFLAGS` overrides the ray flags. The stock
watchdog uses the PAL or USA profile for the native unlock, visibility ray and its collision filter. In the
Ravenshold replay, property `0xa2` read zero on both discs. Both acquired the same target and cleared it after
quickload. [Target-lock disc parity replay](../journal/2026-12-11/arokh-target-lock-disc-parity.md)

Flight model facts used here ([M], `FUN_003a5210`, called by controllers A, B and C with the player object):
`+0xc` pitch rate and `+0x10` yaw rate are first-order lags `rate += min(1, dt x k) x (gain x input - rate)` with
`k` = `+0x38` / `+0x3c`. Controller A pitches the transform by `2 x (+0xc) x dt` about its axis 0 and rolls
it about axis 2. The roll feeds a turn of its own (`+0x14 = k x sin(roll)`) and speed scales the direct yaw. So a stick turn
builds up, banks and coasts.

Measured on Ravenshold (Rynn on Arokh) with the same private exe in both modes. Numbers are per probe of the recipe:
"t90" is the number of world ticks until 90 % of the final heading change, "coast" is the change after the last count.
Logs are in `docs/journal/2026-11-16/arokh-mkb-controls.md`.

| Probe (30 Hz) | stick (old): rad, mrad/count, t90, coast | mouse (new): rad, t90, coast | view t90 old / new |
| --- | --- | --- | --- |
| 30 counts in one tick | -0.027, 0.90, 28, all of it | -0.060, 0, 0 | 38 / 0 |
| 360 counts in 3 ticks (flick) | -0.080, 0.22 (clamped), 3, -0.036 | -0.720, 2, 0 | 20 / 2 |
| 10 counts x 30 ticks | -0.446, 1.49, 28, -0.016 | -0.600, 26, 0 | 40 / 26 |
| 1 count x 60 ticks | -0.114, 1.90, 55, -0.002 | -0.120, 53, 0 | 64 / 54 |

## Keyboard directional attacks (2026-11-05)

`PadSynth::synthesizePad` projects active `LSTICK_*` bindings onto matching D-pad buttons while a
keyboard/mouse binding supplies `SQUARE` and the current native Rynn has a drawn melee weapon. The keyboard
left stick centers during that attack: native analog movement otherwise selects a moving attack ahead of the
requested special move. A new directional attack first emits one neutral sample, then its direction and attack:
native button callbacks precede stick processing, and an analog direction's release otherwise clears the new
D-pad command. A short attack tap is buffered for that next sample; held attacks do not repeat the delay.
Ownership/menu loss and actor/weapon changes cancel pending taps. Movement returns on attack release;
opposing bindings cancel on each projected axis.
Bow mode, mounted control, active spell gestures and unknown actors exclude this conversion. The profile supplies
the native left/right weapon-holder offsets. Explicit D-pad bindings remain independent. The projection follows
custom movement/attack bindings, includes between-frame press taps, and stops when attack releases.
It is disabled in the menu layer and runs before the physical controller merge, preserving native controller
input. `testDirectionalAttacks` verifies synthesis, melee gating and movement release. The maintained
`directional_attack_check.py` compares actual upper-body skeleton clips and advancing clip times with an arrow
baseline and neutral attack, then checks attack/movement release. A locomotion selector or delivered pad bits
cannot establish directional parity. PAL native gameplay passed all four pairs on the deployed build:
W/Up `0x20684`, S/Down `0x2069c`, A/Left `0x2069d`, D/Right `0x2069e`, each distinct from neutral
attack `0x20691`; native attack clocks, release, idle stability and subsequent movement/release also passed.
Investigation: [issue #1 directional attacks](../journal/2026-11-05/issue-1-directional-attacks.md).

**When movement makes an attack directional (2026-11-07).** Projecting every held movement key made walking or
strafing through ordinary attacks impossible. `[keyboard] directional_attack` now decides it, once per attack press
(kept until release): `modifier` (default) only while a `DIRECTIONAL_ATTACK` binding is held (`LALT` by default,
migrated into older files unless `LALT` is bound / `NONE` or the action is already bound); `tap` when a movement
direction turned on at most `kDirectionalTapSeconds` (0.25 s) before or with the attack; `always` the 2026-11-05
behaviour above; `off` arrow keys only. A plain attack adds no D-pad bits and leaves the keyboard left stick as it is.
The native melee gating, preparation sample, tap buffering and cancellation are unchanged, and the controller merge
is unaffected. Settings > Controls > Keyboard movement > **Directional attacks**. Tests: `directional_attack_mode_tests.cpp`.
Notes: [directional attack modifier](../journal/2026-11-07/issue-1-directional-attack-modifier.md).

## Keyboard spell gestures (2026-11-05)

Native spell gesture input (`0x38a548`, PAL) reads axes 0/2, whereas PC A/D strafe
normally redirects left-stick X to axis 3. `beforePadMgrUpdate` temporarily restores
the saved native X mapping and scale during summon states 1..4, so A/D reaches the
horizontal gesture axis while W/S continues reaching the vertical axis. It resumes
strafe at state 0/5 and reads the current actor every update, including after RMB
release. The bounded actor-chain read uses profile offset `player_summon_state`
(PAL `0x1040`, USA `0x103c`); a zero offset is skipped. Menus, Arokh, host ownership
and physical-stick mapping behavior remain intact. `testSpellMovementAxes` verifies
axis routing and state transitions. Deployed PAL paired native Fireball checks now
verify matching WASD/arrow gesture prefixes including both horizontal directions,
a fresh selected-spell reset during preparation, and native full-match ready state
with the correct selected spell. Both controls enter native casting state 4 and
spend mana from 100 to 85. Successful recognition clears the processed string;
`spell_gesture_check.py` checks that native transition. Projectile travel and damage
remain unobserved in the sampled frames and are reported separately. See
[investigation](../journal/2026-11-05/issue-1-spell-directions.md).

## Runtime disc integration (2026-10-30)

The historical analysis below describes PAL addresses. The basic SDK input backend now resolves its hooks and
flow globals through `configs/regions/*.json`; it polls at the native PadMgr frame boundary, shares the F1/native
pause handshake with PAL, and suspends pad output while PC settings is open. Cursor menu masks, screen IDs and
camera-chain offsets are profile data. See [disc support](regions.md#pc-settings-and-input-flow) for validation
and remaining gaps. Right-stick mouse emulation is enforced at initialization and every configuration reload
when direct camera hooks are unavailable. The `DRAKAN_INPUT_INI` override is shared with the settings host.

`DirectMouseLook` is now independent of `AdvancedInput`. Both integrations install
`drakanInstallDirectMouse`, use the same `InputModule` camera code, and take the camera layout, native pitch
predicates, turn function/vector and PadMgr fields from the disc profile. Profile addresses remain authoritative
through initialization and settings reloads. Direct pitch/yaw, persistent pitch, free-combat eligibility and camera
follow work on USA, as does modern bow aim. An active physical right stick
or RSTICK binding owns native look; raw mouse counts are discarded during that ownership. Camera eligibility no
longer mistakes the native Auto Mount Dragon option for a gameplay-enable flag.

Run `python scripts/harness/settings_check.py --region usa --mode camera --resume 1` for measured raw yaw/pitch,
idle stability and a live sensitivity Apply/reload. `--mode title` covers F1, Options entry and persistence;
`--mode gameplay --resume 0|1` covers native pause, input isolation and close ownership. Use `--region pal` for the
same regression checks. Runs use the existing `play_run` subprocess runner, isolated INIs/card, scripted input,
RAM dumps and render-thread commands under `DRAKAN_OVERLAY_SHOT_DIR`; they never send desktop input or take focus.


`MovementInput` separately enables keyboard strafing and the native walk command on both discs. The runtime
pins PadMgr, callback and timer addresses from the profile; `afterMovementInput` shares the PAL walk helper
without enabling unmigrated action/menu hooks. Both paths use native look activity to distinguish Rynn control
from the opening scripted walk, and the controlled actor's profile class to retain mounted input.

`disc_combat_check.py` runs the same native-save melee and movement recipes on each release. The paired checks
cover target damage, block release, walk press/release, strafe without rotation and direct yaw. Native Ravenshold
starts establish real mounted climb/forward movement and mouse yaw/pitch on both discs, plus native attack
request release. Flight then kept `dragon_mode = stick` (since 2026-11-16 the default is `mouse`, see
"Arokh on mouse and keyboard"); breath damage and landing remain outside this evidence. Observer offsets and serialized fixture classes also live in the disc profiles.
See [the combat/flight journal](../journal/2026-10-30/usa-combat-flight.md) and [harness commands](../../scripts/README.md#disc-combat-and-flight-checks).

## 1. Big picture

The game engine is a PC-lineage engine (DirectInput-style key ids, "L-MOUSE" ids, command codes `0x40xx`). On PS2 a thin
"pad manager" object translates the DualShock into the same abstractions the PC build used:

```
padman DMA ring --scePadRead(0x4b0ef8)--> PadMgr_Update (0x1e3970, once per Engine_Tick 0x135c40)
   |  per sample: 32B -> button mask (active high) + 4 stick bytes
   |
   |-- sticks --> PadMgr_ProcessStickAxis (0x1e4b30) --> float axes[19] at padmgr+0x44c        (analog path)
   |-- buttons -> PadMgr_DispatchActionEvents (0x1e40f0) -> device callback -> Game_OnInputCommand (0x23ce18) (digital cmds)
   |-- buttons -> PadMgr_DispatchGuiKeyEvents (0x1e3f78) -> GUI event manager (DAT_005565d8) keydown/keyup  (menus)
   '-- cheat-sequence detector (0x1e4528)

Gameplay consumers
  analog:  Player_GatherInput (0x44c2f8) reads axes via InputDev_GetAxis(vslot +0x54) -> float out[5]
           -> Controller_Update_* (0x271e18 / 0x274c18 / 0x311220) movement
           Camera_UpdateLook (0x44e4a8) reads axes 0,1,5 -> camera pitch/yaw + player turn
           Player_AxesToDigitalCommands (0x243f98): axes 2,3,4 -> also emits digital move commands
  digital: Game_OnInputCommand (0x23ce18)  (cmd, actionId, pressed, timeMs)
```

The engine's debug menu has its own command callback (0x131ff0), dead in retail; see [debug-menu.md](debug-menu.md).

The pad manager is the single global object `PadMgr` at **0x4e90c0** (`PadMgr_GetInstance` 0x1e48a8). The game context
pointer lives in the variable at **0x5565d4** (`PTR_DAT_005565d4`); the input device is `*(ctx+0x358)` (== &PadMgr).
Every access is a C++ virtual call: `vt = *(u32*)(dev+0x434); fn = *(vt+slot); fn(dev + *(s16*)(vt+slot-4), ...)`.
The vtable for PadMgr is at **0x51f148** (pairs of {s16 this-adjust, fn}); base class `InputDev` ctor 0x131da8.

## 2. The raw pad sample (a)

`scePadRead(port, slot, buf)` copies 32 bytes (length in padman ring entry +0x60) and returns the length (<=0 = no data). [H]
`PadMgr_Update` requires `scePadGetState(0,0)==6`, otherwise it resets. First time it calls `scePadSetMainMode(port,0,1,3)`.
Sample layout used (standard Sony layout) [H]:

| byte | meaning |
|---|---|
| 0 | status (0), 1 = mode id (0x73 DualShock analog), not checked |
| 2,3 | buttons, **active low**: mask = `(~((b2<<8)|b3)) & 0xffff` |
| 4 | right stick X (0x80 centre) |
| 5 | right stick Y |
| 6 | left stick X |
| 7 | left stick Y |
| 8.. | pressure bytes - **not read by the game** |

Button mask bits (Sony SCE_PAD*): L2 0x1, R2 0x2, L1 0x4, R1 0x8, Triangle 0x10, Circle 0x20, Cross 0x40, Square 0x80,
Select 0x100, L3 0x200, R3 0x400, Start 0x800, Up 0x1000, Right 0x2000, Down 0x4000, Left 0x8000.

Samples are pushed in an 8-deep ring per port (0x20 B each, `padmgr+0x714` port0 / `+0x720` port1, counts at +0x71c/+0x728,
guarded by semaphore at +0x72c). Port 1 is polled too but is not required (missing sample => zeros/0x80). Per-port button
mask stored at `padmgr+0x700/+0x704`; last stick bytes at `+0x4c8 rx, +0x4c9 lx, +0x4ca ry, +0x4cb ly`.

Stick processing `PadMgr_ProcessStickAxis(this, byte, |delta|, stick)` (stick 0=lx 1=ly 2=rx 3=ry) [H]:
`v = byte-128`; if `byte in [0x51,0xaf]` and `|byte - lastbyte| < 4` then `v = 0` (jitter filter, **not** a real dead zone);
`f = clamp(v/128, -1, 1)`; **`out = sign(f) * pow(|f|, 2.0) * scale`** with `scale = padmgr+0x4a0+12*stick` (sensitivity set by
options, see 3.2); `out` stored to `padmgr+0x49c+12*stick`. Then, per sample, for each of the 4 sticks
`axes[ map.axisId ] += out` where the 4 records at `padmgr+0x498` are `{axisId (-1 = unused), out, scale}`; `axes` = floats
at `padmgr+0x44c` (19 slots, cleared each sample by vslot +0x2c = `PadMgr_ClearAxes`).

So the squared response, the jitter filter and the per-axis sensitivity are all applied before any gameplay code sees a value.

## 3. Virtual action / binding layer (b)

### 3.1 Is there a PC keyboard/mouse binding system compiled in?  Partly.

* **Key/mouse/joy name tables** at 0x521724 (DIK keys: "ESCAPE","BACKSPACE","L-SHIFT","NUMPAD7" ...; 0x20 B records
  `{u32 DIK scancode, u16 char, u16 shifted char, ..., name}`), 0x522450 mouse (`L-MOUSE R-MOUSE M-MOUSE MOUSE03..15
  MOUSEX+ MOUSEX- MOUSEY+ MOUSEY-`) and 0x5226b8 joystick (`JOY00..JOYRZ-, JOYPOV*`) are **dead data**: a lui/addiu/lw scan
  of the whole .text found **no references** into 0x521700-0x522b00. There is no DirectInput/keyboard/mouse polling code; no
  USB keyboard/mouse (libusbkb/libmouse) IOP modules either. The strings `UserControl.h`/`PlayerControlState.h`/`FlankingAI.h`
  are in the ELF header page (file offset <0x1000), not loaded, so they give no code anchor.
* **What IS live is the action/command layer** built for it:
  * *Action ids*: PC-style ids. `0x01..0xd3` are DirectInput scancodes (Esc=1, Enter=0x1c, Up=0xc8, Down=0xd0, Left=0xcb,
    Right=0xcd, Home 0xc7, Del 0xd3, PgDn 0xd1, '\\' 0x2b ...); `0x100,0x101,0x102` = mouse buttons L/R/M (matching the mouse name
    order); `0x114/0x115` extra; `0x120..0x12c` and `0x13c..0x13f` = DualShock buttons (see tables.txt); `0x130..0x135` =
    synthetic "stick as dpad" (from `Player_AxesToDigitalCommands`).
  * *Keymap*: `InputDev` keeps `u16 keymap[512]` at device+8 (`SetKeymap` vslot +0xfc, `GetKeymap` +0x104) mapping action id ->
    **command id** (`0x4002..0x4069`).
  * *Callback*: device+0x410 = `Game_OnInputCommand` (0x23ce18), registered by `Input_RegisterGameCallbacks` (0x243e88)
    via vslot +0xec (second callback +0x414 = 0x2cc7c0 via +0xf4). `InputDev_InvokeCallback` (0x131fa8, vslot +0x144) calls
    `cb(command, actionId, pressed, timeMs)`; time = `FUN_004af7f8()` (ms timer).
  * *Binding tables* applied by `Options_ApplyButtonScheme` (0x3fa258):
    1. **Default keyboard map** (0x54b6c8, 56 entries `{DIK, command}`) is loaded into the keymap first. This is a complete PC
       keyboard binding, still shipped (Up/Down 0x4019/0x4020, Left/Right 0x4013/0x4014, Space/Enter 0x4009, A 0x4007,
       LShift 0x4010, RShift/T 0x4011, RCtrl/G 0x4012, Del 0x400c, PgDn 0x400b, '[' ']' 0x4034/0x4035, digits+Backspace
       0x403a-0x403f, Z/X 0x4058/0x4059 ...; full list tables.txt).
    2. Then the DualShock scheme (A/B/C; ground & air; normal or alt) overrides pad ids 0x122..0x129,0x13c-0x13f (12 entries each,
       tables 0x511ed8 / 0x511ee8).
  So **any host key can be injected as its DIK action id** and the shipped default keymap resolves it to a game command.

### 3.2 Stick -> axis mapping and options (b/c)

`Options_ApplyStickAxisMapping` (0x3fa4a0): options object (global `0x4fb6d0`) `+0x7c..+0x88` = 4 signed ints `cfg[stick]`;
for stick i: `SetStickAxisMap(2, i, |cfg|)`; scale = `Options_LookSensitivity` (0x3fa8d0 = `10^(opt+0x78*x - 1.45)`) for
axisId 0 and 1, else 1.0; negated if `cfg<0`; axis 1 also negated if "invert Y" (opt+0x64). Tables at 0x511ef8 (ground=Rynn) and
0x511f08 (air=Arokh), selected by controller scheme A/B/C (`opt+0x2e8`) and loaded by `Options_LoadStickScheme` (0x3fa830).
Records `{axisId, stickSlot}`:

| scheme | lx | ly | rx | ry |
|---|---|---|---|---|
| ground A,B | axis0 | -axis2 | axis5 | axis1 |
| ground C (twin stick) | axis3 | -axis2 | axis0 | axis1 |
| air A,B,C (C: lx axis3) | axis0 | -axis2 | axis0 (A,B) | axis1 |

Axis meaning [M]: **axis0 = turn (yaw) rate; axis1 = look pitch; axis2 = forward/back; axis3 = strafe; axis4 = extra (sidestep/
vertical, fed by L2/R2-type digital commands); axis5 = camera orbit yaw (right stick X in A/B)**.

## 4. Player controller input (c)

* `Player_GatherInput` (0x44c2f8): `(player, float out[5])` [H]: `out0 = -GetAxis(0)`, `out1 = GetAxis(1)`, `out2 = GetAxis(2)`,
  `out3 = clamp(GetAxis(3),-1,1)`, `out4 = GetAxis(4)`; if scripted input flag `DAT_004fbafc` is set all outputs are 0.
  Scripted nudges (`DAT_004fbb0c/10` -> `SetAxis(0,+-0.6)`, `AddAxis(1,+-0.2)`) when `DAT_004fbb34&0x40`. Divides out0/out1 by
  time-scale `_DAT_00512db4`, multiplies all by product of `player+0x4bc..` (movement modifier floats). Called by three
  controller update functions: 0x271e18, 0x274c18, 0x311220 [M: ground vs dragon variants; not yet identified which].
* `Player_AxesToDigitalCommands` (0x243f98): axes 2/3/4 thresholded (+-0.1 / +-0.2 / +-0.25) -> synthesizes commands via
  `Game_OnInputCommand`: axis2 -> 0x4019(+)/0x4020(-) ids 0x134/0x135; axis3 -> 0x4014(+)/0x4013(-) ids 0x130/0x131; axis4 ->
  0x4011(+)/0x4012(-) ids 0x132/0x133. (So movement is both analog and "key" driven; double-tap detection <350 ms in the
  0x4011-0x4020 handlers triggers dodge/roll states `player+0xc4`.)
* `Game_OnInputCommand` (0x23ce18): giant switch; held-state flags kept in `player+0x504/+0x510` (bit0/1/8 per direction).
  Command guesses [L]: 0x4006 primary attack (Square), 0x4007 secondary/block (Circle; sets player flag 0x20), 0x4009 jump/use
  (Space/Enter/L1), 0x400a camera view toggle (R3/V; it acts on the camera object `ctx+0x4b4`, not a mount
  toggle: journals 2026-10-17 combat-encounters, 2026-10-23 world-rate-audit), 0x400b/0x400c (R2/L2, PgDn/Del) target/aim modes (0x400c calls
  `Input_SetAimAxisMode` 0x457390), 0x4011/0x4012 sidestep L/R, 0x4013/0x4014 turn L/R, 0x4019/0x4020 forward/back, 0x4015/0x4016
  strafe?, 0x4030 inventory/map, 0x4034/0x4035 prev/next (context-dependent: handlers 0x270818/0x2707d8; steps the
  breath in flight), 0x403a-0x403f item/weapon slots, 0x4056 abort, 0x4058/0x4059
  camera zoom. Confirm with a runtime log of (cmd,pressed) while pressing each pad button.
* Pad -> command default scheme A (normal): Square 0x4006, Circle 0x4007, L1 0x4009, L2 0x400c, R1 0x403a, R2 0x400b,
  Triangle 0x4011, Cross 0x4012, Up 0x4019, Down 0x4020, Left 0x4015 (full 12-entry lists for all schemes in tables.txt).
* **Scheme and Arokh tables (issue #7, 2026-11-16).** `Options_ApplyButtonScheme` loads the 12-entry table
  `(&0x511ed8)[opt+0x2e8]` on foot and `(&0x511ee8)[opt+0x2e8]` while the dragon-mode predicate `0x3d2798(0x4fbac8)`
  holds [H]. The scheme (0 = A, 1 = B, 2 = C) is `JoyConfig_Scheme` in `Drakan 2.cfg`. Commands per button
  (Triangle, Cross, Square, Circle, L1, L2, R1, R2; D-pad the same in all six):

  | Table | Tri | Cross | Square | Circle | L1 | L2 | R1 | R2 |
  | --- | --- | --- | --- | --- | --- | --- | --- | --- |
  | foot A | 4011 | 4012 | 4006 | 4007 | 4009 | 400c | 403a | 400b |
  | foot B | 4009 | 4006 | 403a | 4007 | 4011 | 4012 | 400b | 400c |
  | foot C | 4009 | 400b | 403a | 400c | 4011 | 4012 | 4006 | 4007 |
  | Arokh A | 4011 | 4012 | 4006 | 4007 | 4034 | 400c | 4006 | 400b |
  | Arokh B | 4009 | 4006 | 4034 | 4007 | 4011 | 4012 | 400b | 400c |
  | Arokh C | 4009 | 400b | 4034 | 400c | 4011 | 4012 | 4006 | 4007 |

  The port's keys are bound to pad buttons, so a key's command follows this table. `dsettings::padCommand` /
  `actionLabel` / `actionLabelOnArokh` (`runtime/settings`) hold the same table; `drakan_menus.cpp` publishes
  `opt+0x2e8` each tick (`setControllerScheme`) and seeds it from `drakan_native_options.ini`, so F1 > Controls labels
  every key for the running scheme with the Arokh meaning beside it. The button prompts (`runtime/ui`) map a pad
  button to its key and are scheme independent. Static only: schemes B / C and the Arokh labels other than climb /
  dive were not exercised in play.
* Rumble: `PadMgr_UpdateRumble` 0x1e4278 -> `scePadSetActDirect`.

## 5. Camera (d)

`Camera_UpdateLook` (0x44e4a8) `(player, float limits[1..], bool dragonMode)` [H]; called by `Player_CameraLookTick` 0x44de40
(foot: limits[0]=0.6283 rad, dragon: 1.0472 rad) and 0x327700. Let `ctx=*(u32*)0x5565d4`, `dt = *(float*)(ctx+0x24)` (seconds,
already time-scale adjusted, see 7), `camHandle=*(u32*)(ctx+0x4b4)`, `cam = *(*(camHandle+0xfc)+0x10)` (`Cam_GetObjFromHandle` 0x283ac8):

| field | meaning |
|---|---|
| cam+0x84 | camera/look **pitch** (radians, float) |
| cam+0x90 | camera yaw offset relative to player heading (radians) |
| cam+0x94 / +0x98 | alt yaw/pitch accumulators when mode (FUN_00423790) active |
| cam+0x9c | smoothed pitch rate (`+= min(1,dt*player+0x38)*(axis1*player+0x28*... - cur)`) |
| cam+0xa0 | smoothed turn rate (axis0 * player+0x2c * 0.75) |
| cam+0xa4 | smoothed orbit rate (axis5 * player+0x2c * 0.5) |
| cam+0x48 | flags (bit5: "direct/first person" -> no smoothing; bit 0x1000, 0x80000 ...) |

Integration (no libm; plain floats): `pitch += cam9c * dt * 2.2 * ...`; `yaw_off += (cam a0 + cam a4) * dt * 2.2`; the **player
heading is rotated by `FUN_0013ee90(cam+0xa0 * dt * modifier, *(player+0x80)+0x14, 0x4e8c48)`** (axis-angle -> matrix via
`FUN_0016ffc8`, uses sinf 0x4b2518 / cosf 0x4b2430); pitch clamped at the end to
`[-limits[0]*1.0, +limits[0]*0.7]` (foot) or `[-limits[0]*0.45, +limits[0]*0.55]` (dragon). Then `Player_CameraLookTick`
applies `cam+0x84`/`+0x90` to head/torso bone matrices (`FUN_0016ffc8` at player+0x3b4/+0x390). Angles are radians; units
and 2.2 rad/s factor consistent. Camera follow/collision uses the property block "Camera Horz/Vert Distance, Tilt Factor"
(defaults in table 0x500260) elsewhere (not input related).

"Look" modes: lock-on/aim (`Input_SetAimAxisMode` 0x457390 remaps stick 2 to axis 3 or 0), dragon flight (limits 1.047),
cutscene (`DAT_004fbafc`, forces inputs off), `cam+0x14c==6` = player-controlled camera state.

## 6. Menu / UI cursor (e)

* GUI buttons come from `PadMgr_DispatchGuiKeyEvents` (0x1e3f78): table 0x4e98d0 maps Cross/R1/R2 -> id **0x100 (L-MOUSE)**,
  Circle -> **0x101 (R-MOUSE)** plus DIK ids (Up/Down/Left/Right/Enter/Esc/Home/Del/PgDn/Backspace/'\\'), delivered to the GUI
  event manager `DAT_005565d8` (vslot +0x4c keydown(id), +0x54 keyup(id|0x10000)). Menus are therefore already driven by
  "key + mouse button" events.
* `Gui_PollMouseState` (0x3af500) [H] builds a mouse state: `InputDev_GetCursorPos` (vslot +0x114) -> x,y at 0x51013c/0x510140;
  `IsActionDown(0x100/0x101)` -> flags `DAT_00510108` (bit0/1 down L/R, 2/3 pressed 4/8, 0x10/0x20 released, 0x40 sticky);
  drag-start at 0x510144; consumers at least 0x33d9d8 and 0x3b1af0. The cursor position lives in the device (`InputDev_SetCursorPos`
  0x131e88 clamps to the screen size at `DAT_005565c8+0xf8/+0xfc`; set to (W/2, H-128) when a cutscene/map starts at 0x33c660).
  Nothing in the pad path moves it, so **on PS2 this cursor is effectively unused**. **Update 2026-10-17: the GUI screens DO have a full mouse path (`FUN_002cc7c0` -> hit test, press / release on the widget); it was just never called. Now driven by `runtime/input` `MenuMouse`, see `docs/reference/mouse-menus.md`.** Circle alone is not "back" in the GUI (it is the R-MOUSE id 0x101); START (= Esc id) is. The "Mouse Cursor" sprite (resource name
  string 0x53d4a8, table entry 0x5053e8) exists. Whether the pointer is rendered and hit-tested in real menus is **not verified**.

## 7. Timing dependencies

* `PadMgr_Update` runs once per `Engine_Tick` (0x135c40; vslot +0x1c via `gp-0x7f68`), reads at most one sample per tick (ring
  supports up to 8 per tick if the poller thread ran faster). It is frame driven, not vblank driven.
* Gameplay uses `dt = *(float*)(ctx+0x24)` (seconds; written by 0x43dee8/0x43df50 from timer `ctx+0x2b0`, scaled by slow-mo
  `_DAT_00512db4`==1.0 normally). Analog axes are **rates** (multiplied by dt downstream). Mouse deltas are **angles**: do not multiply by dt.
* Double-tap windows and command timestamps use ms from `FUN_004af7f8` (0x15e = 350 ms); keep that clock monotonic.
* Stick jitter filter compares with the previous *sample*; if you fake sticks at high frame rates keep per-tick output stable.
* The game polls `scePadGetState` before every read; return 6 forever. Vibration (`SetActDirect`) can be mapped to XInput/ignored.

## 8. Hook design

Hook framework terms: *replace* (host function instead of EE function), *after* (run after original returns), *before*.

### (i) Minimal: replace the pad read, synthesize DualShock (configurable bindings)

* *replace* `scePadInit` 0x4b0948 (return 1), `PortOpen` 0x4b0ba8 (return 1; remember buf), `GetState` 0x4b0f78 (return 6),
  `SetMainMode` 0x4b1490 (return 1), `SetActDirect` 0x4b1548 (rumble -> host), `Read` 0x4b0ef8:
  for port 0 write 32 bytes `{0x00,0x73, ~(mask>>8), ~(mask&0xff), rx, ry, lx, ly, 0..}` and return 32; for port 1 return 0.
  (Simplest: `padmgr` never touches the padman IOP at all; the recompiler's IOP/RPC layer need not emulate padman.)
* bindings: keyboard/mouse button -> pad mask bit (use the scheme in 4; e.g. LMB=Square, RMB=Circle, Space=L1, ...);
  WASD -> left stick bytes (`0x00/0xff` on an axis; note ly is inverted via the `-axis2` mapping, verify sign at runtime);
  mouse delta -> right stick: the response is `pow(|v/128|,2)`, so to get linear control encode
  `v = 128*sqrt(min(1,|desired|))`; outside +-47 of centre the "jitter filter" no longer blanks, inside it blanks if the change
  between consecutive frames is <4 counts, so clamp tiny deltas to 0 or to >= 5.
  Use controller scheme C (twin-stick: rx -> axis0 turn, ry -> axis1 pitch, lx -> strafe) so mouse X turns Rynn; scheme A/B
  maps rx to camera orbit instead.
* Downsides: mouse becomes a *rate* (floaty, extra smoothing from the `cam+0xa0/+0x9c` lerps, squared curve, clamped to 1.0 rate,
  frame-rate dependent).

### (ii) Better: raw mouse angles into camera/player (no stick deadzone/accel)

*after* `Camera_UpdateLook` 0x44e4a8 (args `a0=player`, `a1=float* limits`, `a2=dragonMode`), per frame with accumulated mouse
counts `(dx,dy)` since last call, `sens` radians/count:

```
ctx   = *(u32*)0x5565d4;  camH = *(u32*)(ctx+0x4b4);  if(!camH) return;
cam   = *(u32*)(*(u32*)(camH+0xfc)+0x10);
// pitch (radians). sign: +axis1 (stick up/forward) moves pitch via cam+0x9c; verify; invertY via option
float p = *(float*)(cam+0x84) - dy*sens;
float lim = limits[0]; float hi = dragon?lim*0.55:lim*0.7, lo = dragon?-lim*0.45:-lim;
*(float*)(cam+0x84) = clamp(p, lo, hi);
// yaw: rotate player heading like the game does for stick turn (only if allowed: vcall player->+0x57c +0x174 != 0 && +0x17c == 0)
FUN_0013ee90(-dx*sens, *(u32*)(player+0x80)+0x14, 0x4e8c48);   // call the recompiled function directly
```
Because this runs after the game's own stick code with stick = 0, there is no deadzone, no squaring, no smoothing, and mouse
turn composes with any stick. Also *replace* (or force to 0) cam+0x9c/+0xa0/+0xa4 when the mouse is active to avoid drift.
Airborne/dragon uses the same function (a2=1). First-person/aim and lock-on states that read axes elsewhere (Controller_Update_*
via `Player_GatherInput` out0/out1) can be handled by *after* `Player_GatherInput` 0x44c2f8 (`a1 = float out[5]`): add
`out[0] += -dx*sens/(dt*K)` only if you need turn-based vehicle control (K = the player turn modifier; calibrate), but prefer the
direct angle path where the game exposes one.

For digital input use the command layer instead of faking pad bits where possible: *call* `InputDev_InvokeCallback`
(0x131fa8; `a0=&PadMgr 0x4e90c0`, `a1=command (keymap[id])`, `a2=actionId`, `a3=pressed`, `a4=ms`) or directly `Game_OnInputCommand`
(0x23ce18). Because `Options_ApplyButtonScheme` installs the **PC default keymap**, host keys can be sent as DIK scancode action
ids (`cmd = *(u16*)(0x4e90c0+8+2*dik)`), always sending both press and release (the handlers use release to clear
`player+0x504/+0x510` hold flags; double-tap logic uses `a4`). For analog movement keep W/S/A/D as sticks via (i) or call
`InputDev_SetAxis`/`AddAxis` (vslots +0x64/+0x6c on 0x4e90c0) from an *after* hook of `PadMgr_Update` 0x1e3970 (axes are cleared at
the start of each sample, so writing after Update is the right place; `Player_AxesToDigitalCommands` will then emit the matching
digital move commands automatically). Mouse buttons: ids 0x100/0x101/0x102 can be added to the keymap with
`InputDev_SetKeymap` (0x131e60) (e.g. 0x100 -> 0x4006 attack, 0x101 -> 0x4007 block - names guessed, confirm).

### (iii) Menus / cursor

Feasible but needs runtime confirmation: after `PadMgr_Update`, call `InputDev_SetCursorPos` (0x131e88, vslot +0x10c) with the
host mouse position scaled to the game framebuffer (`DAT_005565c8+0xf8/+0xfc`), and press L/R mouse by sending key events 0x100/0x101
to the GUI event manager (`DAT_005565d8` vslots +0x4c/+0x54, `id|0x10000` for release) and by setting pad bits so that
`IsActionDown(0x100/0x101)` (bitmask `padmgr+0x444` bits 0/1) is true for `Gui_PollMouseState` consumers. Keyboard menus work today by
sending the DIK ids in table 0x4e98d0 (Up/Down/Left/Right/Enter/Esc). Unknown: which screens read `DAT_00510108`/the cursor and
whether they draw/hit-test the "Mouse Cursor" sprite; instrument 0x3af500 (`before` hook log) and 0x33d9d8 / 0x3b1af0.

## 9. Open items / risks

1. Sign conventions of axis0/axis1 -> player turn / pitch need one runtime check each (log `cam+0x84`/heading vs stick).
2. Which of 0x271e18/0x274c18/0x311220 is Rynn vs Arokh vs other (all call `Player_GatherInput`); command ids 0x4006..0x403f roles.
3. `FUN_0013ee90` 3rd arg `0x4e8c48` is zero in the ELF image; it is an up-vector filled at runtime (read it before calling).
4. Locking states (`DAT_004fbafc`, `cam+0x48` bits, `player+0x90` flags) can ignore mouse input; same gating as the stick path
   should apply (use the same conditions as in `Camera_UpdateLook`).
5. Static analysis: ~12k functions; non-virtual callers of `PadMgr_Update`/`Game_OnInputCommand` are indirect (vtable/callback), so
   xref counts in Ghidra read 0 for them.

## 10. Reproducing the analysis

`analysis/input_run.sh [-w] Script.java args...` (run from `decomp/`; `-w` writes to the project) wraps `analyzeHeadless`.
Scripts (`analysis/ghidra_scripts/`): `InputDecompile.java <outdir> addr...` (C + callers/callees per function),
`InputDecompAll.java <outdir>` (every function, ~19 MB; used for the greps), `InputXrefs.java <outfile> addr...`,
`InputRename.java names.csv`. Helper Python: `analysis/input/elf.py` (read ELF by vaddr), `scanref.py lo hi` (finds
lui/addiu/lw references into an address range, needed because Ghidra has no xrefs for string/table addresses here).
Note: paths passed to the headless launcher must not contain spaces; use paths relative to `decomp/`.

## 11. Runtime verification (recompiled game, 2026-10-16)

Everything below was measured in the running native port with scripted host input (`DRAKAN_INPUT_SCRIPT`, see `runtime/input/README.md`):
player position = floats at `*(player+0x80)+0x14` (x,y,z; y is height), heading = rows at `*(player+0x80)+0x20`, camera pitch `cam+0x84`.
`player` is `$a0` of `Camera_UpdateLook`; its address changes between runs (0x7c.... - 0xbd....).

| Question | Result |
|---|---|
| `FUN_0013ee90(float angle, vec3* pos/matrix, vec3* axis)` calling convention | **EABI**: angle in `$f12`, `$a0 = *(player+0x80)+0x14`, `$a1 = 0x4e8c48` (`turn_call_abi = fpr`, the default, works: 400 mouse counts x 0.002 = exactly 0.80 rad of heading change). The function checks `$f12 == 0` itself and calls `FUN_0013c888` first. |
| Value at `0x4e8c48` | `{0.0, 1.0, 0.0, 0.0}` (floats `00000000 3f800000 00000000 00000000`): the **up axis**. The ELF image has zeros there; the game fills it during start-up. |
| Mouse X sign | `yaw_sign = -1` is right: positive `dx` (mouse right) turns the player right, the same direction as the `D` key (heading angle `atan2(row0.z,row0.x)` decreases; `A` increases it). |
| Mouse Y sign | `pitch += pitch_sign*dy*sens`. The game's stick convention (option "invert Y" `*(0x4fb6d0+0x64)` = 0 by default, scheme A `ry -> axis1`, stick up = byte < 128 = negative axis = pitch decreases) makes **`pitch_sign = +1`** (mouse up -> pitch decreases = look up, mouse down -> look down) the default. The 3D world renders now (section 4e of docs/status/recomp-status.md; `build/screenshots/world_neutral|lookdown|lookup|lookup2|walking|turned.png`, script `build/input_tests/nb5.txt`), but a *visual* confirmation of the pitch direction is still inconclusive: as soon as the camera leaves the default orientation polygons that cross the frustum come out as large wedges (open VU1 clipper issue, RECOMP_STATUS 4e), so look-up/look-down frames are dominated by artifacts. The numeric derivation stays: nothing in the screenshots contradicts it (the default view looks slightly downward at the player; after the mouse-up phases the sky shows at the top of `world_turned.png`). |
| Pitch behaviour | The game **re-centres `cam+0x84` within ~20 frames** when no stick is held (Camera_SoftLimitAxis); the module therefore keeps the mouse pitch for `pitch_hold_ms` (default 1200 ms) after the last vertical movement and continues from its own value. |
| Left stick | `W` -> left-stick Y byte < 128 moves the player; `S` moves back (position along the heading reverses). `A` / `D` **turn** (scheme A: `lx -> axis0 = turn`, options `stickCfg = {0,-2,5,1}`, scheme 0 = A, sensitivity 0.8). Use controller scheme C in Options for strafing on A/D. |
| `W`/`S` speed | Full deflection after pre-inverting the squared response (`curve_compensation`): ~85 position units per frame at 40 fps. |
| Walk / run | `LSHIFT = WALK` scales the keyboard left stick by `[keyboard] walk_scale` (default 0.5) and sends native command `0x4010` down/up through `InputDev_InvokeCallback`. That command sets/clears bit 1 of `0x4fbb34`, selecting the native walking pace; analog scaling alone leaves the running profile active. Settings > Controls > Keyboard movement > **Toggle run** (`[keyboard] toggle_run = 1`, default 0) makes each press switch between running and walking. It starts running and resets to running on menus, focus loss, settings ownership and config reload. A physical left stick and Arokh retain their native gait selection. The speed slider scales stick input, not an exact fraction of world movement speed. |
| Jitter filter dither | Not needed for the keyboard (full-deflection bytes are outside +-47); the dither is only exercised by small stick-mode values. |
| Command meaning (default scheme A, measured by logging `Game_OnInputCommand` while tapping each pad button) | Triangle -> **0x4011** (Jump: player y rises ~700 units and returns over ~45 frames), Cross -> 0x4012 (Crouch), Square -> **0x4006** (Attack), Circle -> **0x4007** (Magic/Parry), L1 -> 0x4009 (Call Arokh/Use), L2 -> 0x400c (Next Target/Strafe), R1 -> 0x403a (Quick Inventory), R2 -> 0x400b (Toggle Targeting), R3 -> 0x400a, Select -> 0x4030 (Inventory/Map), L3 -> none (cmd 0). Action ids are 0x120.. (`a1` of the callback: Select 0x121, Triangle 0x122, Cross 0x123, Square 0x124, Circle 0x125, L1 0x126, L2 0x127, R1 0x128, R2 0x129, R3 0x12b, L3 0x12c). The earlier guesses in section 4 (0x4011/0x4012 "sidestep") are superseded: the Controller screen labels say Jump/Crouch. |
| Default ini bindings | `Space` = Triangle (jump), `Ctrl`/`C` = Cross (crouch), LMB = Square (attack), RMB = Circle (magic/parry), `E` = L1, `Q` = R1, `F`/MMB = R2, `R` = L2, `Tab` = Select, `M` = VIEW_MAP (full-screen map, `[menu] map_view`; added to older files that do not mention M), `I` = VIEW_STRIP (Equipment strip along the bottom, `[menu] inventory_strip`; an older file's `I = ACT:0x17` becomes it; both in `docs/reference/mouse-menus.md` section 12), `Esc` = Start. Menus: Enter/Space = Cross, `E` = Square, `Q` = Triangle, `[`/`]`/PgUp/PgDn = L1/R1, Backspace = Circle, `Esc` = Circle + Start. On the inventory / map (screen 0x15) a keyboard/mouse-bound Start is sent as **Select** instead (the screen closes with Select; Start opens the pause menu over it), and stays Select until the key is released so the frame between the screen closing and the layer switch cannot raise a Start edge (`InputModule::fillPadSample`). A controller's own Start is unchanged. |
| Menu / gameplay detection | `Camera_UpdateLook` is only called while the player camera runs: "gameplay" = it was called in the last 3 `PadMgr_Update` frames, otherwise "menu" (titles, cutscenes, pause menu). The module uses it to release the cursor and to switch to `[menu_bindings]`. |
| Which gather-input caller is Rynn vs Arokh | Not determined (Level 0 and the following area are on foot; the dragon is not reachable by script yet). `Camera_UpdateLook`'s third argument (`dragonMode`) selects the pitch limits and is passed through unchanged. |
| Guest call from a hook | `PS2Runtime` runs a recompiled function with `ctx->pc == entry` and expects `pc = $ra` when it returns; a nested call therefore uses a **copy of the context**, `pc = entry`, `$ra = 0` (0 = "finished"), and a thread-local "no preemption" guard in `EeScheduler::checkpointDue` (a callee that unwinds at a checkpoint would otherwise leave a resume pc nobody continues). |

## 12. Controls v2: Order-of-the-Flame style controls (2026-10-17, branch `drakan-ctl`)

Goal: mouse look / strafe like Drakan: Order of the Flame (PC, 1999): mouse X turns Rynn (camera follows behind her), mouse Y looks up / down and the camera stays tilted,
W / S forward / back, A / D **strafe**, Space jump, Ctrl / C crouch, LMB attack, RMB magic / parry (the PS2 game has no separate "block"). Everything below was measured in the
running port with real `SendInput` (mouse_event / keybd_event) and `PrintWindow` screenshots (`build/screenshots/r4_ctl_*.png`).

| Item | Result |
|---|---|
| **Pitch sign (CORRECTION of section 11)** | A **negative** `cam+0x84` looks **down** (screenshot: pitch -0.628 = grass filling the view, +0.44 = sky). The old derivation ("stick up -> pitch decreases = look up", `pitch_sign = +1`) was wrong, so the mouse was inverted. Default is now `pitch_sign = -1` (mouse up = `dy < 0` raises the pitch). Old ini files are upgraded (`pitch_sign = 1` -> `-1`). The foot limits agree: `[-lim, +0.7 lim]` = more range down than up. |
| Yaw | unchanged and verified again visually: mouse right turns right (the scene moves left; 300 counts x 0.002 = 0.6 rad of heading, `FUN_0013ee90`). Raw counts -> angle, no acceleration, no smoothing, independent of the frame rate (the Raw Input deltas are accumulated between frames). |
| Why the pitch snapped back | `Camera_UpdateLook` runs in two modes selected by `InputDev` vslot `+0x3c(2)` = `*(PadMgr + 0x4d4)` (set to 1 in the PadMgr constructor): non-zero ("stick position mode", `uVar7 = 1`) calls `Camera_SoftLimitAxis` and eases `cam+0x84` towards the position given by the stick (0 when centred) every frame; zero = pure rate mode (`pitch += cam+0x9c * dt * 2.2`, `cam+0x9c` follows axis 1), which has no re-centring. The module now clears that word (`addr_stick_mode_flag = 0x4e9594`) **only for the duration of the `Camera_UpdateLook` call** while the mouse looks (direct mode, no pad right stick deflected) and restores it afterwards (pad users keep the stock behaviour). This also holds while the capture is dropped by focus loss (Alt, Alt+Tab) or an Esc release, as long as the mouse / keyboard last owned the view: before 2026-11-08 the uncaptured frames left the flag set and a lowered pitch swung back up to level in the background. The old `pitch_hold_ms` hack (re-writing the pitch for 1.2 s) is gone. Verified: pitch -0.6283 stayed -0.6283 for 3 s with the mouse idle. |
| Strafe on A / D | Scheme A maps the left stick X to axis 0 (turn). The stick records at `PadMgr+0x498` (`{s32 axisId, float out, float scale}` per stick: lx, ly, rx, ry) are rewritten before every `PadMgr_Update`: lx -> axis 3 (the strafe axis, what scheme C uses), scale 1.0, on foot and on the controlled Arokh (flight and mounted ground, any `dragon_mode`, since issue #11 on 2026-11-16); in menus, while casting a spell gesture, while a physical left stick is deflected, with `[keyboard] strafe = 0` and on Arokh with `[keyboard] dragon_strafe = 0` the game's own record is put back (the options code reinstalls it, the module re-detects that). No change in Options > Controller is needed. Verified: `D` moves the player along the heading's side vector and the tent in view drifts left (`r4_ctl_s1_strafeD.png`), `A` returns. |
| Arokh flight | Superseded 2026-11-16 by "Arokh on mouse and keyboard" (`dragon_mode = mouse`). Camera mode (`dragonMode` argument of `Camera_UpdateLook`, limits 1.047) is exposed to the module. In flight the mouse went through the game's own right-stick path (`[mouse] dragon_mode = stick`, rate based, same `stick_full_counts` / `invert_y` as the stick look mode) instead of the direct heading / pitch write; `direct` was available but never steered the flight. Mounted Ravenshold movement was checked on both releases with the 2026-10-30 disc harness (see Runtime disc integration). Which of `Controller_Update_A/B/C` (0x271e18 / 0x274c18 / 0x311220) is the dragon one is still unknown; all three call `Player_GatherInput`, and the stick mapping tables (`Options_LoadStickScheme`, air table 0x511f08) feed the same axes, so the stick path works for whichever it is. |
| Capture vs menu | New `InputModule::setMenuContext`: the mouse is released and the brass cursor drawn only while a game menu / message box (screen ids 1 2 3 4 5 8 9 10 13 0x17 0x1b 0x1c), the inventory / map, or the F1 overlay is up. Cut scenes, loading screens and gameplay (the "menu layer" for the pad bindings) keep the mouse captured and hide the cursor, even right after the mouse moved. |
| Menu clicks | The click-on-empty-area -> Cross fallback of `MenuMouse` is removed: a click that is not over a focusable widget does nothing (it activated the highlighted row on pages without widgets). |

## 13. Test runs without a save (2026-10-22)

`scripts/harness/play_run.py` starts the game from `dist/DrakanPC` on a fresh, empty memory card and reaches
controllable gameplay in any level in about 30 s, without save games and without touching the player's cards or logs:

```
python scripts/harness/play_run.py --name surdana                       # New Game -> intro -> Level 1A
python scripts/harness/play_run.py --name raven --level 4a --shots 0,300 # Level 4A - Ravenshold (Rynn on Arokh)
python scripts/harness/play_run.py --name walk --recipe scripts/harness/recipes/fps_movement_wall.txt
python scripts/harness/play_run.py --list-levels
```

| Piece | What it does |
| --- | --- |
| `DRAKAN_MEMCARD_DIR` | Memory card root (`ps2_runtime.cpp`, `configureIoPathsFromElf`). The runner points it at `build/harness/<run>/card/mc0`, so Load Game is greyed out and the title's Cross is New Game. Without it the card is `<folder of drakan.exe>/mc0` (`drakan_card_root.h`; up to v0.1.11 it was `<elf dir>/mc0`, here `iso/mc0`, which holds the Surdana save the combat fixtures use, and a start without the variable copies the save folders the exe's card lacks from there, until the builder's note `iso/saves-copied-to-play-folder.txt` names that play folder). |
| `DRAKAN_AUTOPRESS` + `DRAKAN_INPUT_AUTOSTART` | Start/Cross taps through the title, the memory-card prompts and the intro cut scene. In free gameplay the taps stop (they opened the pause menu every 3 s and kept resetting the control count in slower levels). "Under control" = 100 camera-look calls and 80 gameplay frames, or 240 uninterrupted gameplay frames (mounted on Arokh the on-foot look hook is not called). |
| `DRAKAN_START_LEVEL` | New Game plays `Level 0 - Intro`, whose transition opens `cdrom0:/English/Levels/Level 1A - Surdana/Level 1A - Surdana.lvl`. The HLE file service rewrites that level name in every opened path (`FileService::setLevelRedirect`), so the engine loads another level under the original name; it even builds the follow-up paths (`<folder>/<level>_splats.*`) through the redirect. Verified: Level 1B Kragmor, 2 Shadowmire, 3B Crystal Mine, 4A Ravenshold. Saves made in such a run carry the Surdana name. Level names: `play_run.py --list-levels` (strings in the `.lvl` files on the disc). |
| `shot <label>` | Script command: besides the old desktop BMP (invalid for hidden / covered windows) it asks the renderer for the next presented image (`gsr::requestWindowShot`) and writes `<DRAKAN_SHOT_DIR>/<label>.png`. |
| `DRAKAN_AUTOPRESS_STOP_AFTER_LOAD` (`play_run.py --keep-cutscene`) | Stops the autopress taps once the first level after the intro has loaded (the first loading screen 29 ends), or, in a campaign start (`DRAKAN_GAME=d1`, no screen 29), at the first world screen (-1) after the title (8): the Ruined Village opening then plays in full. Without it the taps keep skipping, so a cut scene level (`--level transition`) ends in seconds; with it `Level 6 - Transition to Desert` plays its full two minutes, then the end movie, then the title with "Save Failed!" (the Desert level is not on the disc). Use a recipe with no `sync play` for such levels (nothing becomes playable) and `clock milliseconds`. |
| `DRAKAN_LOG_DIR` | `drakan.log` goes to the run folder; the runner keeps the full log as `stdout_<attempt>.log` and retries when the script never reaches `quit`. |

Teleport: the input script's `place <x> <y> <z> [yaw]` command moves the controlled actor (Rynn, or Arokh while she
rides him) to a world position at run time (`drakan_playtest.cpp`, `requestPlace`; the same machinery as
`DRAKAN_PLAYTEST_POS`). Notes for recipes:

* Coordinates are the level-object units of `analysis/scripts/lvl_objects.py` (`build/lvl-objects/<LEVEL>.json`). `y` is
  up and the engine does not snap to the floor, so add about 600 to the y of the ground or of a nearby object, or she
  starts inside the floor; a larger offset is a fall (60000 above the ground is a lethal-looking fall test).
* `yaw` is optional (omitted = unchanged). The convention is `yaw = atan2(-dx, -dz)` for facing along the world
  direction `(dx, dz)` (forward is `(-sin yaw, -cos yaw)`).
* After a placement the actor is held on the spot for about 240 sample boundaries (4 to 5 s) while the terrain
  streams in; `DRAKAN_PLAYTEST_HOLD=<boundaries>` changes that. Walk or fight only after the hold, and give each
  waypoint at least 5 s before the next `place`.
* The "Trigger Detector" objects of a level are the boxes that fire exits and scripted events: to test an exit,
  `place` next to the box and walk into it (then tap Cross on the level-change screens 2 and 5) instead of
  walking the whole route. `DRAKAN_PLAYTEST_GOD=1` keeps her alive through a tour.
* A placement into the void does not kill her (she keeps falling); a fall from a height onto ground does, and a
  death reloads the last quick save (F5) in about 2 s with no loading screen 29 when a save exists, else it ends at
  the title screen.
* `place` is a no-op while the player is not materialised: the opening scene of Level 3A (about 90 to 130 s, the position reads as the -15474 sentinel or 0 0 0) and of Level 6 Valley (about 60 s) reset her to the level start afterwards, so wait for the opening (a long `DELAY`, not `sync play`, which counts cut scene samples too) before the first `place`. Placements above about 132000 in Level 5 hover (no fall) and a placement into solid ground is lifted to the top surface (Surdana: 160498).
* The input script's time axis is input samples, not frames; menus and loads do not advance it, so a recipe written
  for gameplay frames needs `sync play` first and shots queued behind a load can fire together.

## 14. Jump direction (2026-10-23)

Space / Triangle (`0x4011`) -> `FUN_002f90c8`: a strafe bit in `player+0x508` gives a side jump; otherwise the jump is
a **running jump (type 2) only if the measured forward speed `player+8 > 1000`**, else a standing jump straight up
(type 1, `player+0xaf0`). The speed comes from `FUN_00325d30`, which assumed a 30 Hz world; at the uncapped / 60 world
rates it under-reported speed by `30 / rate` and running jumps went straight up. Fixed by a rate correction in
`drakan_frame_rate.h` (see `docs/reference/perf.md`, "World-rate velocity correction", and
`docs/journal/2026-10-23/running-jump.md`). The harness `[in-pos]` log line carries `spd=` (`player+8`),
`mv=` (`+0x504/+0x508/+0x50c` move bits) and `jt=` (jump type) for this.

Follow-up (2026-11-03): the native keyboard Walk command (`0x4010`, now sent by Shift / toggle-run) also forces
vertical dodge state 19 **before** the speed test. `walkActionHook` redirects only that jump-start call to the native
type-2 jump when forward is held, back/strafe are not, and measured speed exceeds 1000. Stationary, blocked,
backward and side actions keep their native behavior. Separately, at high rates a vertical ground snap can mask
forward motion in the velocity chooser: for the forward-speed query only, `velocityHook` restores the existing
collision-resolved motion when the chosen vector and position history are vertical-only. The old rate correction
then applies. The velocity hook also covers its pause-query resume boundary so a scheduler yield cannot skip it.
Live run/walk/standing checks pass at 30, 60 and uncapped; details in
[forward-jump-regression.md](../journal/2026-11-03/forward-jump-regression.md).

Regression check (isolated fresh card, player's settings unchanged):

```sh
python scripts/harness/play_run.py --name forward-jump --recipe scripts/harness/recipes/forward_jump.txt --env DRAKAN_GAME=d2
python scripts/harness/jump_check.py build/harness/forward-jump
```

Repeat with `--env DRAKAN_WORLD_RATE=30|60|uncapped` on the runner. The checker requires the native jump type,
actual horizontal travel and ascent, plus a stationary type-1 jump; a completed script alone is not a pass.

Jumping during a melee swing keeps the attack on an animation layer (`player+0xaec`, `ab0` bit 2) over the jump; at
60 / uncapped the in-air switch froze that layer in the jump pose (`docs/journal/2026-10-25/attack-jump-freeze.md`,
fixed in `drakan_frame_rate.h`). The `[in-anim]` line next to `[in-pos]` logs that layer's record (`anim`, `spd`, `t`,
`rf` flags), the base layer 0 (`base=anim/speed/time/flags`) and the player flags `+0x90/+0x94/+0xab0/+0xab4/+0xb28`.

Stick-mode mouse (`[mouse] dragon_mode = stick`, `look_mode = stick`): `stick_full_counts` is counts per 1/30 s, not
per update. `FrameInput::frameSeconds` (host time between `beginFrame` calls, one world tick) scales it, so the same
physical mouse motion turns Arokh the same amount at any world rate (`docs/journal/2026-10-23/world-rate-audit.md`).

## 15. Mouse feel review: camera rubber band and pitch gain (2026-10-24)

Review of why direct mouse look did not feel like a PC game (Order of the Flame target). The input path itself is
sound: Raw Input counts accumulate between world ticks, there's no acceleration or smoothing, the native rates
`cam+0x9c/a0/a4` are cleared, and the turn reaches the camera in the same tick (trace: `44de40` -> `13ee90` ->
`41f848`). What was left came from the camera.

Camera chain: the camera object handler `FUN_002180b0` (msg 4) -> tick `FUN_00218350` -> `case 6`: `FUN_0041f848`
(cam+0x48 bit5 clear) or `FUN_0032a608` (bit5 set, a view attached to player +0x54c/+0x558; probably aim, not
confirmed).

| Finding | Detail |
| --- | --- |
| Orientation snaps | `0x41f848` copies the player matrix, rotates it (yaw `cam+0x90`, pitch `cam+0x84`, auto-tilt `cam+0xb4`, collision tilt `cam+0x214`) and writes it to `*(cam+0x148)+0x20..0x40`. The exception is while `cam+0x21c > 0`, when it blends with `cam+0x210 * dt`. |
| **Position lags (rubber band)** | `cam+0x210 += min(1, dt * prop[2]) * (cam+0x20c - cam+0x210)`, with `cam+0x20c = prop[1]` (x0.75 into both after a collision push). Then `k = min(1, cam+0x210 * ctx+0x3c)` (8-frame average dt), or 1 with flags 0x80 / 0x20000, and `pos += (target - pos) * k`. Camera properties (class table `0x509b28`): 1 Rubber Band Strength **2.0**, 2 Rubber Band Acceleration 0.4, 8 / 9 AutoTilt Acceleration / Max Velocity 2.5 / 0.65. A ~0.5 s time constant: the view turns at once, then the camera body slides round behind Rynn. |
| **Pitch gain 1.8** | Plain on-foot branch (`cam+0x168 == +0x170`, `cam+0x1c4 == 0`, bit25 clear, player94 bit2 clear): yaw rotate `-(0.9 / -0.5) * cam+0x90`, pitch rotate `1.8 * cam+0x84 - cam+0xac`. The heading reaches the view 1:1, so equal mouse counts tilted the view 1.8x as far as they turned it. The view range is `1.8 * [-0.628, +0.44]` = about -65 / +45 degrees. Other gains: player94 bit2 1.0; target swing branch 0.8 (0.3 in the alternate channel). |
| Auto-tilt | Updates only while `cam+0x84 == playerObj+0x110`, so it holds its last value while the mouse owns the pitch. |

Changes (`runtime/input`, glue hook on `0x41f848`, `DRAKAN_INPUT_SKIP` bit 32 disables it):
`[mouse] camera_follow = 5` (while mouse / keyboard steer on foot, the camera's previous position is turned round
Rynn's anchor by her heading and view-pitch change before each tick, and its travel eases at 8/s with the native collision handling;
0 = native). A rigid follow made the camera inherit every uneven gait step and one-tick collision hit
(microstutter) and is not used and `[mouse] pitch_view_gain = 1.8` (vertical counts are divided by the plain-branch gain, 1 = old
ratio). F1 > Controls > Camera follow edits `camera_follow`. Details and limits: `runtime/input/README.md`,
`docs/journal/2026-10-24/mouse-camera-follow.md`.
Travel lag (2026-11-12, issue 6): the camera trails the native target by a travel lag (about 600 units behind a running Rynn at the default rate), and the carry used to turn that lag round her with everything else. A quick turn in a narrow place then swung the camera up to 500 units further out than the native target ever goes, through the corner of a room and out of the interior's terrain layers (the Surdana cellar fault: `docs/journal/2026-11-12/issue6-cellar-glitch.md`). Now the offset is split at the native camera target: the part from the pivot to the target turns with her as before, and the lag behind it turns too but is shortened by the size of the turn (about exp(-turn / 0.5 rad) of it is left, at any tick rate), so a quick turn brings the camera onto the native, world-tested target within a few ticks (`input/CameraCarry.h`, `[mouse] camera_lag_in_place = 1`, 0 = as before; the key keeps the name of the first version, which left the lag fixed in the world and was worse in winding tunnels). The glue reads the target from the native tick's own world tests (`0x21ad48`, `0x21b280`, PAL; hooks in `drakan_input_glue.cpp`, off with `DRAKAN_INPUT_SKIP` bit 32 like the follow hook); on a disc without those hooks the whole offset turns as before.
Seam (2026-11-15, issue 6 item 3): the heading change of a tick is taken the short way round (`carryYaw` in
`input/CameraCarry.h`). Before, a small turn across the +/-pi seam of her heading (facing world -x) read as a turn of
nearly a full circle; the lag shortening then took the whole travel lag away in one tick and the camera snapped up to
about 350 units sideways while strafing and turning (traces in `docs/journal/2026-11-15/issue6-save-cam.md`;
`DRAKAN_CAMERA_TRACE=1` logs every follow tick). A heading change above 2.5 rad in one tick is not carried: the game flips Rynn's transform by 180 degrees ~0.5 s after the inventory closes (`300468`), and carrying the camera with it threw it to her far side a second time (`docs/journal/2026-11-08/inventory-camera.md`).

## 16. Bow aiming (2026-10-24, default revised 2026-11-04)

`[mouse] bow_aim = ootf` (default; `classic` is an alias), `native` (alias `ps2`: the PS2 game's own bow, every OotF
adapter below off), `modern` (optional hold/release adapter), `[mouse] bow_zoom = 0.85` (modern only); Options >
Gameplay > Combat > "Bow combat" (Order of the Flame / Original (PS2) / Modern). Code: `runtime/input/src/BowAim.cpp`, glue hooks in `drakan_input_glue.cpp`, crosshair in
`drakan_settings_host.cpp` (`SettingsOverlay::drawCrosshair`). `DRAKAN_INPUT_SKIP` bit 64 disables the launch hook.

Hold to aim (2026-11-09): the default `ootf` style now draws and aims on the held left button and shoots on release,
as in Drakan: Order of the Flame; `modern` is the same minus the OotF sight adapters, `native` keeps press-to-fire.
The hold is `InputModule::bowHoldAim()` (`ootf` or `modern`, not `native`, and only with the advanced input hooks).
With the sight closed LMB belongs to the aim; with the RMB sight open it still fires on press. Walking: the hold itself
touches no guest state, so every direction already moves; the release tap used to start the whole-body archer clip on
channel 0 and so stopped the legs. `bowShotChannel` now also moves that first clip to the torso channel when a shot
released from the hold starts while `player+0x504` / `+0x508` (forward-back / strafe command) are non-zero, exactly as
for airborne shots. The arrow flies along the crosshair ray (`beforeBowLaunch`), so the third-person auto-aim
(`bowAutoTarget`) stands aside for it (`bowAimedLaunch_`); it only serves non-LMB fire bindings. The crosshair is the
centre of the game image, the point the arrow is aimed at 8000 units down the camera ray (nearer targets sit slightly
off by the shoulder offset). Held draw (`[mouse] bow_draw = 1`, default, revised 2026-11-12 for issue 6): while the
button is held the torso channel plays the bow's own stand motion (native cached Stand `player+0xabc` mapped by
`0x325650`; clip `0x20895` for Rynn's bow), her aiming stance with the arrow drawn to the chin, over whatever the legs
play; native locomotion that replaces it is answered by starting it again. Release fires natively (the tap's attack
plays the archer clip `0x20896` over both channels). A refused tap (12 frames without `player+0x94` bit 0x80) or an aim
cancelled without a shot hands the torso back to the base channel's clip at its phase. No launch is muted any more.
The clips are started after the module lock is released (`runBowDrawAction`): the motion setter `0x32cf30` is not a
leaf function. Do not put the archer clip `0x20896` on the torso for the hold: its presence alone makes the player's
weapon update `0x303d18` take the arrow off the string (`arrow+4` bit 0x400000 cleared) and request the launch every
frame (return `0x303ea8`). The 2026-11-09 version did that (frozen at 0.20 s, launches muted while held): the arrow hung
in the air behind Rynn during every draw, and a freeze was caught with the EE thread inside that launch call (issue 6, see
`docs/journal/2026-11-12/issue6-modern-bow-aim.md`). Animation records: `*(model+0xe8) + i * 0x80` (`+0x50` clip,
`+0x54` rate, `+0x58` phase); the channel map `*(model+0xdc)` holds 16-bit record indices, and Rynn's torso channel 2
uses record 8, so scans must go past the first 8 records.

Empty quiver (2026-11-28): after the quiver's last arrow the bow's weapon check (`0x303d18`) sends the player "no arrows"
(message `0x104c`, handler `0x2113b8`), which puts the Stand on every channel and sets `+aec` to 0 but leaves the bow
shot running (`+0x94` bit 0x80, `+0xab0` bit 0x200000). The bow update `0x20ff00` only ends a shot when the archer clip
on the torso channel finishes, so it asked for a new arrow every frame, got "no arrows" again, and Rynn stayed in the
attack for good (no walking, turning, jumping or weapon change). Native PS2 behaviour, in every bow mode and at 30 fps
too. `hookNoArrows` now ends such a shot with the bow's own end of shot `0x305460` before the handler runs
(`DRAKAN_BOW_EMPTY_QUIVER=0`: native).

In Order of the Flame, the right HUD orb for an external-ammo bow uses the quiver selected by the firing path
(`0x49cac8`). It displays that quiver's stack count (`instance +0x2c`), including zero when no quiver is available.
The native counter read the drawn bow's durability (`instance +0x14`, PAL load `0x3add94`).
See [the OotF bow HUD investigation](../journal/2026-11-29/ootf-bow-hud-count.md).

Crossbows use holder mode 4. They keep the native press-to-fire and already allow jumping during attacks.

The original [publisher manual](https://www.arokhslair.net/downloads/Drakan_Manual.pdf), printed page 15, specifies
press-to-fire in third person with automatic aiming near the screen centre; alternate attack toggles a zoomed
first-person sight and toggles back. The default now delivers LMB on press and leaves the native sight open after RMB
release. Holding LMB no longer delays the initial shot until release. Existing explicit `modern` settings are retained.

Third-person automatic selection uses the native homing-arrow target finder (`0x49ec60`) around the camera centre,
borrows the selected handle during the native launch, then restores the player's target. Explicit
target lock retains native aiming. Native/unmapped bows use the original PC Long / Heavy / Speed baseline:
25-degree cone and 16000-unit range. Converted original bows carry their authored automatic-aim cone/range through
`gameplay/bows.ini`; the input module reads the exact registered Bow resource ID and passes these values to the
native selector. Newly converted Energy Bow therefore uses 35 degrees, and FlameBow uses range 18000. Existing
packs require re-export to carry this sidecar; without it the baseline remains unchanged. The converter emits only
verified scalar source fields and Resources bank 3 targets; unknown/shared-conflicting layouts are omitted.

The optional sidecar has `format = 1`, then `[bow 0x<resource>]` sections containing `cone_degrees` and
`maximum_range`. Enabled packs are read in load order (later valid values win), with a 64 KiB file and 4096-profile
limit. Invalid/nonfinite/out-of-range values and invalid IDs are rejected. Reload/removal clears stale metadata.
Only the existing local-player automatic-aim path consumes it; manual sight, explicit target locks, NPCs, controller
ownership and modern-mode exclusions retain their existing behavior.

No runtime damage, velocity, gravity, acceleration, lifetime or ammunition policy is added. Temporary stat/flight
experiments were removed following the user's clarification that the issue is the way aiming and shooting work.
Exact original draw/reload and reattack timing, ray-origin/basis parity, sight FOV/accuracy and remaining special-bow
effects remain open. Original code uses the shooter's position and its arrow pose; the current third-person adapter
uses the camera ray, so preserving cone/range does not establish complete original targeting parity.

With default `ootf` and direct keyboard/mouse input, the sight accepts movement, real jumps, mouse aiming and firing
together. Native cached stand/run/walk motions start and stop through native root-motion callbacks; no movement
speed or actor physics flags are invented. The view keeps native eye position/bob and uses player yaw plus the
original/native -1.5 pitch multiplier, avoiding run-animation tilt. Ordinary non-tracking arrows (native class95,
audited field reader, SeekType0) launch parallel to the sight ray while retaining their native origin, axis magnitudes
and all flight properties. Intentional tracking arrows retain their native solver. Physical sticks, explicit native-look
bindings, stick-look mode and `modern` retain their existing sight path as a whole. The former private test gate is
removed. This is a validated controls/aiming checkpoint, not complete1:1 original combat.

Airborne shots keep the jump (2026-11-08). The jump gate above lets a bow attack start while `player+0x94` bit
0x10 is set, now in `modern` too (its release tap mid-jump was refused and the aimed shot lost). Native attack start
`0x3016e8` then clears the shot channel `player+0xaec` to 0 and plays the archer clip through the motion setter
`0x32cf30` first on that channel (return `0x301b7c`) and then on the torso channel (player property `0x52`).
Channel 0 is the base motion, so mid-jump the archer clip replaced the jump clip and its velocity-driven travel: a
running jump turned into a vertical one. `InputModule::bowShotChannel` moves only that first call, for the local
player's airborne bow shot, to the torso channel and stores it in `+0xaec` (as the sight branch does), so the legs
keep the native jump and the attack completion check in `0x31da90` follows the torso clip. This matches the original
PC jump transition, which keeps the bow pose on torso channel 2. Grounded shots keep the native whole-body clip.

Crosshair: the host crosshair is also drawn while the native first-person sight is open (camera mode 6, `cam+0x48`
bit 0x20, bow out, gameplay), the manual's "targeted first-person view". The native HUD (`0x3ac540`) only centres a
sight texture taken from bow property `0x11` when that texture is loaded. Third person stays without a reticle
(automatic aim). Fake-guest checks only so far; the jump-shot and crosshair need a live run with a bow save.

Live default Short/Long Bow combined and launch-direction evidence, native call sites and remaining limits:
[bow-cadence-and-airborne-evidence.md](../journal/2026-11-04/bow-cadence-and-airborne-evidence.md).

Native bow (static analysis, live-checked where noted):

| Piece | Detail |
| --- | --- |
| Bow out | `player+0xe90 == 5`; the bow sits in the `player+0xEAC` channel (live: e90 5, EAC 0x4c0 after equipping the Short Wood Bow). |
| Sight (Circle) | `FUN_003016e8` toggles it: camera flag `cam+0x48` bit 5 (0x20), view `FUN_0032a608` from the bone frame at player+0x54c/+0x558, FOV target `cam+0x60` = bow prop 0x1e (current `cam+0x5c`, eased by the camera tick `FUN_00218350` at camera prop 6 x dt), reticle `FUN_003ac540`. Flag 0x800 / `cam+0x94/98` is not the sight. |
| Shot (Square) | Press sets attack bit 2 (`0x307198`); `FUN_003016e8` plays the draw animation 0xe1 (0xe7 crouched) on channel `player+0xaec` (0 = base) and on the torso channel (property 0x52). The arrow leaves on the animation event, not on button release: `FUN_0020e6c8(bow)` launches `*(bow+0x158)` and sets the cooldown `player+0xb38`. |
| Launch direction | `FUN_0020e6c8`: with a locked target (`player+0x4da`) or a homing arrow (prop 0x10) it solves a ballistic direction and rewrites the arrow matrix (column 0 = -dir); otherwise the arrow flies along its own matrix (the hand pose). Live: an arrow whose column 0 was set to -d flew exactly along d with no visible drop over 7400 units. |

In OotF and modern bow modes, holding the left mouse button aims when it is bound to the current scheme's Attack button
(Square in A, Cross in B, R1 in C). This requires a drawn bow on foot, the native sight closed and mouse control.
While aiming, the camera moves over Rynn's shoulder, the host draws a centred crosshair and the FOV target
at `cam+0x60` is multiplied by `bow_zoom`. Release taps Attack for two frames and restores the FOV unless the
game has changed it. Changing schemes during the draw cancels the shot.
Over the shoulder (revised 2026-11-12, issue 6): after each native follow tick `0x41f848` the glue's
`afterCameraFollow` moves the camera transform (`*(cam+0x148)+0x14`) 210 units along its own right axis and 40 along
its up axis, eased in and out at 8/s (engine dt `ctx+0x3c`) and scaled down when the camera is nearer than 700 units to
Rynn (collision pulled it in); `beforeCameraFollow` takes the shift back out first, only if the camera is still where
the shift put it, so the native easing, collision and the mouse orbit never see it. The crosshair and the arrow's aim
ray use the shifted view. The earlier camera target offset `cam+0x10c/+0x114` did not hold: the camera eased about
110 units out and back to Rynn's back within half a second while the button was still held, which is why the crosshair
sat on her (v0.1.10 and v0.1.11).
Within 120 frames, the launch hook points the arrow from its position at the camera's centre ray 8000 units ahead,
keeping the matrix handedness; only bows owned by the current player are retargeted, and a locked target keeps the native
ballistic aim. Other actors' launches leave the pending player shot intact (fake-guest regression, 2026-11-04).
Live (Surdana, fixture-bow-item): FOV
80 -> 68 while aiming and back, Square only on release, the arrow converged on the centre ray (101 -> 36 -> 20 units
off it) and stuck where the ray met the ground. Renderer `shot` frames do show the host crosshair (checked
2026-11-12).

## 17. Quick-slot hotkeys (2026-10-25)

`[bindings] 1 = QUICK1` .. `5 = QUICK5` (actions `QUICK1..QUICK9`, `[bindings]` only; key / mouse sources). Key N uses or
equips the Nth item of the game's own Quick Inventory: weapons are drawn, potions drunk, as the native bar's confirm.
Items are marked with Cross in the native inventory or F on the modern Tab screen / I strip (slot record `+4`).

While the Quick Inventory bar is open, the wheel browses it. The previous / next item wheel bindings (`0x4034` /
`0x4035`) send the bar's native D-pad Left / Right commands (`0x4015` / `0x4016`) until it closes. This also works
with the gamepad disabled. [Issue #32](https://github.com/ChristopherVR/Drakan2PC/issues/32)

* **Order** = the native bar's list (`ctl+0x214`, `ctl = player+0x584`): the hot-slotted items column by column, top
  to bottom (cells 0, 8, 16, 1, 9, ...), rebuilt when the inventory closes. The Tab screen and the strip number their
  quick-slot pills in that order (`gameui::quickSlotItems`).
* **Route**: `QuickSlotDriver` (`runtime/input/include/input/QuickSlots.h`, glue `quickSlotsTick` + `hookPadRead`)
  sets the bar index `ctl+0x220` and overlays the scheme's Quick Inventory and Attack pad buttons (resolved from the
  live table at PadMgr+0x740 and the keymap, never Start / Select) on the next samples, so the use runs in the native
  PadMgr dispatch on the EE thread; no guest call from the input tick. A refused open (weapon swap / drink playing) is
  retried 6 times, 15 frames apart.
* **Gates**: free gameplay only (no GUI screen, cut-scene flag `0x4fbafc`, inventory open, Arokh, focus loss or
  suspension); an empty slot, a running summon or a busy controller does nothing; an already equipped weapon is left
  alone (the native Use would put it away); a press while one runs (key repeat) is ignored. Swimming / climbing are
  refused by the native `0x403a` handler.
* **Migration**: `Config::migrate` turns `ACT:0x02..ACT:0x06` (the old defaults: keymap commands `0x403b..0x403f`
  that the game never handles) into `QUICK1..QUICK5` on whatever source carries them; the F1 Controls page lists
  "Quick slot 1..5". 6 = `ACT:0x0e` stays the keymap's Quick Inventory (`0x403a`, the same as Q / R1).
* Log: `[quick-slot] slot N -> cell c, item h` ... `confirmed` / `empty` / `already equipped` / `refused`.

Details, native fields and the live runs: [quick-slot-hotkeys.md](../journal/2026-10-25/quick-slot-hotkeys.md).
Also verified in game ([ui-test-pass.md](../journal/2026-10-25/ui-test-pass.md)): a key during a club combo and while
aiming the bow (LMB held; the release then gives one attack with the new weapon), controller schemes B and C, the hot
slots after save -> load (the first press after the load equips), keys ignored on the Tab screen, the strip, the map and
the pause menu, and in water (no quick items can be set there; keys report empty). Not run: climbing, a running summon,
a cut scene.


## Harness profile isolation

Direct-dist tests can set `DRAKAN_MULTIPLAYER_INI` to a private multiplayer profile, alongside `DRAKAN_INI`,
`DRAKAN_INPUT_INI`, `DRAKAN_NATIVE_OPTIONS_INI` and `DRAKAN_MEMCARD_DIR`. Without the override, the game retains
its normal executable-local `multiplayer.ini`. Give paired instances separate profiles so menu character/name
edits do not affect the player's configuration or the other participant. `play_run.py` resolves its run directory
before exporting paths, so relative `--out-root` arguments remain valid when the child runs from `dist/DrakanPC`.
