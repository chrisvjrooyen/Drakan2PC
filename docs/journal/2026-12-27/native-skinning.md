# Vertex skinning in native code (2026-12-27)

Laptop of [issue59-intel-laptop-test.md](issue59-intel-laptop-test.md), `tundra-c`, the heaviest view found there. A
stack profile of the game thread (`PS2X_HOSTPROF_STACKS=1`, 5,595 samples) is flat: the largest single routine is the
skinning `0x116990` with 11 % inclusive, 2 % of it slow scratchpad reads of the bone palette. Everything else is at
4 % or less.

`drakan_skinning.cpp` does both loops of the routine (positions with bounds, packed normals) natively and lets the
original run the rest from its resume points; the header describes how. The operations and their order are the guest's,
through the runtime's PS2 vector helpers, and the EE cycles are charged as before. Models with cloth keep the original
position loop.

## Same values

`DRAKAN_NATIVE_SKINNING_VERIFY=1` runs both and compares every word written, GTX 1050 Ti:

| Scene | Words compared | Different |
|---|---|---|
| `tundra-c` | 24,684,212 | 0 |
| `surdana-fight` | 18,066,232 | 0 |
| `arena-1e` | 15,690,804 | 0 |

In the Tundra view 77 % of the model updates were done natively, the rest had cloth or data the hook does not take.

## Speed

No frame limit, 15 s windows, three runs each in turn, median (range), same build:

| Card | Skinning | fps | 1 % low ms | game thread ms |
|---|---|---|---|---|
| GTX 1050 Ti, 2x | original | 89.8 (89.7 to 94.7) | 15.6 (14.9 to 15.6) | 10.70 (10.32 to 10.78) |
| GTX 1050 Ti, 2x | native | 95.8 (95.1 to 97.8) | 14.9 (14.1 to 16.0) | 10.00 (9.92 to 10.30) |
| UHD 630, 1x | original | 75.5 (73.7 to 76.2) | 18.9 (18.8 to 19.1) | 11.03 (10.90 to 11.05) |
| UHD 630, 1x | native | 76.4 (75.4 to 77.6) | 18.0 (17.9 to 18.5) | 10.28 (10.11 to 10.55) |

The fps ranges overlap on Intel, where the vertex worker (11.3 ms) is the longer thread. At 60 fps with vsync the view
averaged 60.0 on both cards before this change, with a 1 % low of 18.6 (GTX) and 22.1 ms (Intel), one run each; that
was not repeated with it.
