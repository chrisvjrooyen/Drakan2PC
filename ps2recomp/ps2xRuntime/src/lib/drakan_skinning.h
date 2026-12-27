// Native vertex skinning of the pose update. Addresses below use PAL as the profile key.
//
// 0x116990 (a0 model instance, a1 bone palette) poses the vertices of a model: for every vertex of every mesh group it
// blends the palette matrices of up to four bones (level of detail 0) or takes the first bone's (the others), writes
// the position and keeps the bounds, and then rotates the packed normals the same way. The palette is in the
// scratchpad. Both loops are VU0 macro code; in the Tundra test view the routine took 11 % of the game thread.
//
// The hook on 0x116990 does the position loop natively, writes the frame and the registers the routine would have at
// its resume point behind the bounds, and lets the original go on from there. The hook on 0x185a00, which returns the
// normal buffer right before the normal loop, does that loop and leaves it an empty range. Every operation goes
// through the runtime's PS2 vector helpers in the guest's order, so the results are the same bits, and the loops' EE
// cycles are charged as before. A model with cloth (Rynn's hair) keeps the original position loop, and so does any
// data outside main RAM and the scratchpad.
//
//   DRAKAN_NATIVE_SKINNING=0 = the recompiled loops (default on).
//   DRAKAN_NATIVE_SKINNING_VERIFY=1 runs both and compares every word (totals every 5 s, the first mismatches listed).
#pragma once

class PS2Runtime;

namespace drakan_skinning {

void install(PS2Runtime& runtime); // after drakan_vertex_lighting, which hooks 0x185a00 too

} // namespace drakan_skinning
