# Ravenshold cave remounts and input (issue #51)

Both PAL quicksaves attached to [#51](https://github.com/chrisvjrooyen/Drakan2PC/issues/51)
reproduced the freeze with the v0.1.87 code. These runs used private copies of Slot33 on Windows,
`DRAKAN_WORLD_RATE=60`, `DRAKAN_PLAYTEST_HOLD=24` and `DRAKAN_DRAGON_TRACE=1`.
The harness placed Arokh outside each entrance, dismounted with Cross, placed Rynn near the entrance
on each side to walk through it, then had her approach Arokh on foot.

| Entrance | Arokh at remount | Rynn's approach into the cave (x, z) |
| --- | --- | --- |
| Lower cave | 798113, 130719, 943124 | 793450, 948750 |
| Torch and flag | 926870, 146741, 982632 | 921300, 985270 |

In both cases Mount finished, the camera saw Arokh's layer and the game kept updating. The input
trace showed `held=1 own=0`. Mouse turns, strafing, forward movement and Cross all left him in place.
The [view layer correction for #50](../2026-12-12/issue50-ravenshold-remount.md) covers a different
failure where Mount itself stalls.

## Update lists

One sequence was active throughout both runs, including before dismount. Arokh's handle flags changed
from `0x17001069` to `0x17001055` during the cave visit. The PAL engine uses the field at handle
`+4 & 0x30` to select the list indexed by `+0x9e` (see `0x14185c`). In both saves that index pointed
back to Arokh in the engine's `+0x464` list before entry and in `+0x470` on return.

`InputModule::sceneBlocksControl` previously treated any active sequence plus a clear `0x20` bit as
a scene stop. It now accepts either update list. A stopped actor (`0x1049`) still loses control during
a sequence, and camera flag `0x2000` still blocks mounted input during a staged landing.

## Checks

The input regression test exercises camera handoff with both list values while a sequence remains
active. On the previous code it failed yaw, pitch, stick and button checks for `0x1055`. All 3,961
input checks and all 19 targeted runtime tests passed with the change.

The rebuilt PAL game replayed the same inputs on both saves. At each entrance, while Arokh was
still on the second list with one active sequence, the mouse trace showed `own=1 held=0` and the
view turned with him. After the strafe and forward inputs he reached (798817, 130645, 946180)
at the lower cave and (927901, 146779, 983875) at the torch. Cross returned control to Rynn in
both runs. No changes to saves, actor flags or camera layers were needed.
