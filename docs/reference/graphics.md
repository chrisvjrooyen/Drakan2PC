# Drakan PS2 (SCES_500.06) - graphics pipeline analysis and PC replacement design

Scope: how the game drives the GS through VIF1 / VU1 / DMA, what the VU1 microcode does, which EE
functions build and kick the packets, and how to replace all of it on PC.
Confidence tags: **[confirmed]** = read directly from the binary, **[inferred]** = deduced from code
shape, **[unknown]** = needs a runtime capture.

All addresses are PS2 virtual addresses in the ELF (`iso/SCES_500.06`, .text 0x100000-0x4d73f4).

## 0. TL;DR

* There is exactly **one VU1 microprogram**: 1523 instructions (0x2f98 bytes), loaded once at start-up
  from a prebuilt DMA/VIF packet that sits in `.vutext` (0x4d7400). The six `.DVP.overlay` entries are
  just six consecutive 256-instruction `MPG` chunks of that one program (overlay k is loaded at micro-memory
  instruction 256*k); the six `.DVP.overlay` ELF sections themselves are zero-filled placeholders. **[confirmed]**
* The program is a deterministic "uber vertex shader + triangle clipper + GIF packet builder":
  transform, optional lighting / UV transform / distance fade / bounding-box frustum cull / full
  Sutherland-Hodgman clipping against 5 planes (+z,+x,-x,+y,-y; the CLIP -z bit 0x20 is never tested), then `XGKICK` of packed-mode GIF packets
  (`REGS = ST, RGBAQ, FOG, XYZ2`, `PRIM = TRISTRIP` or `TRIFAN`). No `JR/JALR/BAL`, no M/D/T bits, no
  EFU use except one `ERLENG`/`MFP` pair. **[confirmed]** It is trivially interpretable (and statically
  recompilable); cycle accuracy is not needed (one branch-hazard site to test, see 3.6).
* On the EE side the game has a thin "Surreal PS2 Display" driver (GS register/primitive/packet-buffer
  helpers, `sceDma`-style send/sync) and a "VU renderer" object (global at 0x4e9ac0) that builds
  per-object VIF packets (`UNPACK`, `MSCAL`, `MSCNT`, `DIRECT`) in uncached DMA buffers and kicks them with
  DMA channel 1 (VIF1, chain mode with TTE). Texture uploads / 2D / screen effects use the "core"
  EE-side GIF path (also through the same chains and DMA ch.2 / PATH3). **[confirmed/inferred]**
* Recommendation: **option A (low-level: VU1 interpreter + GIF/GS parser + GS renderer)**, first with a simple
  *GS software rasterizer on emulated GS local memory* (correct-by-construction, exposes every texture format
  and framebuffer feedback trick), then swap the back end for a D3D11/Vulkan hardware renderer while keeping
  the VU1/GIF front end unchanged. Option B (hook the render functions) is attractive only as a later
  enhancement layer (widescreen, higher-res, better filtering) because the game's draw API is not a mesh API
  (see section 7).

## 1. Files produced

| path | what |
|---|---|
| `analysis/scripts/vudis.py` | VU0/VU1 disassembler (upper+lower, all FMAC/EFU/branch/flag ops, I/E/M/D/T bits, LOI). `python -I vudis.py --elf iso/SCES_500.06 --outdir analysis/vu` regenerates the dumps; `python -I vudis.py <file> --offset N --size N --base A` disassembles any raw microcode blob. Tables cross-checked against PCSX2 `VUops.cpp`. |
| `analysis/vu/vu1_all.txt` | whole microprogram (instr 0..1522), labels `L_xxxx`, flags `{IEMDT}` |
| `analysis/vu/vu1_ovl{0..5}_*.txt` | the six MPG chunks / "overlays" (micro-mem byte offsets 0x0000,0x0800,0x1000,0x1800,0x2000,0x2800) |
| `analysis/vu/vu1_micromem.bin` | the reassembled 0x2f98-byte microprogram image (what VU1 micro-mem contains) |
| `analysis/vu/vu1_summary.txt` | opcode histogram, E-bit sites, XGKICK sites, constants, absolute VU-memory addresses touched |
| `analysis/vu/vu1_branch_hazards.txt` | integer-register write->branch read pairs (see 3.6) |
| `analysis/scripts/vu_analyze.py`, `vu_hazards.py` | the two analyzers above |
| `analysis/scripts/gfx_scan.py` | scan .text for MMIO bases (DMA/VIF/GIF/GS privileged/IPU/SPR) |
| `analysis/scripts/gfx_vifscan.py` | scan .text for VIF-code / UNPACK immediates |
| `analysis/scripts/gfx_dis.py` | capstone-based R5900 disassembler wrapper (adds lq/sq/COP2 decoding) |
| `analysis/scripts/gfx_xref.py`, `gfx_callers.py`, `gfx_funcsum.py`, `gfx_adregs.py` | address xrefs, callers of `jal` targets, per-function summaries, GS A+D register histogram |

Note: `.DVP.ovlytab` (0x45786c, 6 entries x 12 bytes) = `{name string ptr, image address in .vutext, VU micro-mem byte offset}`
= `{0x5b85fd,0x4d7410,0x0000} {0x5b861d,0x4d7c18,0x0800} {0x5b8641,0x4d8420,0x1000} {0x5b8666,0x4d8c28,0x1800}
{0x5b868b,0x4d9430,0x2000} {0x5b86b0,0x4d9c38,0x2800}`; names in `.DVP.ovlystrtab` are
`.DVP.overlay..0x0...`, `..unknvma...` x5. **[confirmed]** The image address points at the first instruction after
the `NOP, MPG` VIF-code pair of each chunk.

## 2. How the microcode is stored and uploaded

`.vutext` (0x4d7400, 0x2fe0 bytes) is a ready-to-DMA chain **[confirmed]**:

```
0x4d7400  DMA tag  {QWC=0x2fc, ID=1 (CNT)} , vifcode0 = NOP , vifcode1 = MPG(num=0 (=256), addr=0x000)
0x4d7410  256 instr (0x800 B)
0x4d7c10  NOP, MPG(num=256, addr=0x100) | 256 instr (0x4d7c18..)
...       addr 0x200, 0x300, 0x400, and finally MPG(num=0xF3, addr=0x500) (243 instr, 0x798 B)
end       DMA tag 0x70000000 (ID=7, END)
```

(MPG addr/num are in 8-byte instructions; a single MPG packet is limited to 256 instr, hence six of them.)

Upload: the renderer constructor `0x1e88f8` ends with `jal 0x1f13b8(a0=0x4e9b70, a1=0x4d7400)` which sends this
chain on the VIF1 channel (`0x1f1750`, CHCR = 0x145 chain+TTE). It also stores the two **entry points** into the
renderer object: `renderer+0x14 = 0x0000`, `renderer+0x18 = 0x26e0` (see 3.2). The program is uploaded once and
never replaced. Static hardware setup that goes with it (`0x4af9b0` area): VIF1_FBRST reset (`0x10003c10`), `VIF1_ERR=6`
(`0x10003c20`), and a 2-qword init packet written straight into VIF1_FIFO (0x10005000) from 0x5153c0:
`STCYCL CL=4 WL=4, STMASK 0, STMOD 0, MSKPATH3 0, BASE 0, OFFSET 0, ITOP 0` - i.e. **no VU1 double buffering
(BASE/OFFSET=0, TOPS never used), all UNPACKs use absolute VU addresses with CL=WL (contiguous)**.

## 3. The VU1 microprogram

### 3.1 Size/shape (from `vu1_summary.txt`)

1523 instructions; 113 branch targets; 45 IBGTZ + 33 IBLEZ + 19 IBEQ + 13 IBNE + 5 IBLTZ + 26 B; 15 DIV, 5 WAITQ,
8 CLIP (+8 FCGET, 2 FMAND), 7 XGKICK, 10 LOI constants (255.0, 200.0, 128.0, 65536.0, 2.0, -1.0, 1/128), 1 ERLENG + 1 MFP,
no SQRT/RSQRT/E-unit transcendental, no JR/JALR/BAL (so no computed jumps, no subroutines), no M/D/T bits.
E-bit (end) sites: `0x01e0, 0x0e60, 0x1008, 0x1570, 0x2a30, 0x2a40, 0x2a50, 0x2c38, 0x2f88`.
XGKICK sites: `0x1060 0x13c8 0x1420 0x2578 0x26b0 0x2bf8 0x2f48`.

### 3.2 Entry points and the MSCAL/MSCNT "E-ladder" **[confirmed + inferred]**

* Entry table in the renderer object: `[+0x14] = 0x0000`, `[+0x18] = 0x26e0`; `MSCAL` operand = `entry >> 3`
  (instruction index). `0x1eb3c8` (`MSCALF`) picks `table[renderer->mode]`; `0x1edf90`, `0x1ee840`, `0x1ef930`
  hard-code entry `[+0x18] = 0x26e0`. No other MSCAL/MSCALF/MSCNT address constants exist in .text.
* After an E-bit instruction (plus its delay slot) the program stops; the next `MSCNT` resumes at the next
  instruction. The code is laid out as a chain of such stops, so the EE just emits a *fixed number* of `MSCNT`s
  per packet, and different exit paths fall into the ladder at different rungs (e.g. `0x2a30`,`0x2a40`,`0x2a50` are
  three consecutive E-bit stops, used so that culled/clipped/trivially-accepted objects consume the same number of
  MSCNTs). **The interpreter must implement MSCAL, MSCNT (resume PC), MSCALF, E-bit stop semantics and VIF
  stalling until VU1 stops.** Typical packet seen on the EE (`0x1ee840`, `0x1ef930`, `0x1edf90`):

```
DMA tag CNT QWC=5 | vif0 = FLUSH(0x11000000)  vif1 = UNPACK V4-32 (0x6c04_0017: 4 qw -> VU addr 23)
4 qwords : 4x4 object (model) matrix (3x4 transposed + w=1.0)   ->  VU data [23..26]
qword    : MSCAL (0x14000000 | 0x26e0>>3) , MSCNT (0x17000000)
```
* **Program P0 (entry 0x0000)** - indexed vertex/primitive batch pipeline. `0x0000-0x01e0`: loads
  `vf01..vf04 = [0..3]` (already concatenated model-view-projection), `vf05..07 = [4..6]` (fog/clamp/viewport
  scale+offset), optionally computes a fade value for the object; E at `0x1e0`. Then every `MSCNT` resumes at
  `0x1f0`, which reads the batch header `[9]` and flag word `[7].x`, and dispatches:
  * `0x1f0-0xe60` **vertex pass** (E at 0xe60, loops back to 0x1f0 through the `B` at 0xe70): over `[9].y` vertices at
    VU address `[9].x`:
    per-vertex optional steps selected by bits of `[7].x`: morph/alpha fade from depth (0x278-0x3a0, bit 0x80),
    2x3 texture-coordinate transform (0x468-0x520, bit 0x200 - scrolling/rotating UVs), a "grid/warp" generator
    (0x520-0x640, bits 0x1000/0x2000, uses LOI 65536.0 - **[inferred]**, probably the "Screen Warp" effect),
    point-light accumulation with ERLENG distance attenuation (0x648-0x880, bits 0xC000), 3 directional lights + ambient
    (0xaa8-0xc48, bit 0x10, clamp to 200.0 via `MINIi`, output via `FTOI0`), then the transform+perspective divide,
    fog factor (`MINIz/MAXy/MSUBAw`), `FTOI4` to 12.4 fixed point, or - when clipping is required (bit 0x1) - the
    `CLIP`/`FCGET` outcode path (0xd80-0xe58) which stores the 6-bit clip flags in `.w` of the result array.
  * `0x0e80-0x1570` **primitive pass** (E at 0x1008 and 0x1570): reads index lists (4 packed indices per qword, header
    `[9].x/.y/.z/.w`), looks at the per-vertex clip outcodes (`LQ/ILW 515(vi).w`), trivially rejects
    (all verts outside the same plane), assembles 4-qword vertices (`ST, RGBAQ, FOG, XYZ`) into the GIF output
    area and `XGKICK`s it (0x1060, 0x13c8/0x1420 variants).
  * `0x15f8-0x26b8` **clipper**: Sutherland-Hodgman against five planes, one block per CLIP-flag bit tested in the order
    0x10 (+z), 0x01 (+x), 0x02 (-x), 0x04 (+y), 0x08 (-y) (blocks at 0x1740, 0x1a18, 0x1cf8, 0x1fe0, 0x22c0; each ~0x2e0 bytes:
    `CLIP` + `DIV` for the intersection parameter, ping-pong polygon buffers at VU addr 773 and 802, polygon re-emitted as a
    TRIFAN via the second GIF tag, `XGKICK` at 0x2578/0x26b0). The initial "needs clipping" mask is 31 (0x1f).
* **Program P1 (entry 0x26e0)** - *object-level setup + direct strip drawing*. `0x26e0-0x2790` builds
  `MVP = VP[0..3] * model[23..26]` (vf01..vf04). Flag bit 0x800: projects the object centre `[22]` and computes a
  fade/alpha factor into `[8].w`; if it is <= 0 the object is skipped (jumps to the E-ladder). Flag bit 0x400: frustum
  tests the 8 bounding-box corners stored at `[27..34]` (viewport scale `[35]`) with `CLIP`, ANDs/ORs the outcodes
  (all-outside => cull, all-inside => no clipping needed). Then (MSCNT stages) `0x2a60-0x2c38` draws
  pre-built strips (flag bit 8): positions from VU addr 54.. (count table at 294.. - e.g. `ILW 240(vi09)`),
  ST from `478(vi09)`, constant colour `[8]`, output double-buffered between VU addr 774 and 899, `XGKICK` at 0x2bf8;
  `0x2c48-0x2f88` is the same with per-vertex lighting from `[13..20]`, `XGKICK` at 0x2f48.

The three `fetch -> compute -> kick` shapes are all that the EE ever asks of VU1, so **a faithful interpreter
is also the *simplest* implementation**; re-implementing it in C++/HLSL by hand would mean reproducing the clipper
and the packet layout exactly for no gain.

### 3.3 VU1 data memory map (inferred from absolute `vi00` accesses and UNPACK addresses)

| addr (qw) | content |
|---|---|
| 0-3 | P0: object MVP matrix rows (pre-multiplied); P1: view-projection rows (`UNPACK 6c04_0000` in `0x1e8c78`) |
| 4-6 | `[4]` fog/clip limits (y,z used by MAXy/MINIz), `[5]` screen offset (+z/ADC bias), `[6]` screen scale (`0x1e93b8`: `6c03_0004`) |
| 7 | `.x` = feature-flag word (`vi01`): 0x1 clip needed, 0x8 direct strips, 0x10 dir lights, 0x80 depth-alpha, 0x100 lights B, 0x200 UV xform, 0x400 bbox cull, 0x800 fade/cull by distance, 0x1000/0x2000 grid, 0xC000 point lights |
| 8 | fixed vertex colour / ambient (UNPACK `6e01_4008` = V4-8 unsigned, ITOF0'd in VU); `.w` = per-object fade alpha |
| 9 | batch header (V3-32 `6801_0009`): `.x` vertex base, `.y` count, `.z` index qwords, `.w` aux counter |
| 11, 12 | GIF tag templates (UNPACK `6c02_000b` from `0x1eb3c8`): [11] = TRISTRIP, [12] = TRIFAN; both `PRE=1`, `NREG=4`, `REGS=0x5a12` (nibbles from LSB = ST, RGBAQ, FOG, XYZ2); NLOOP patched by `ISWR.x` before each XGKICK **[confirmed from 0x1eb7d4-0x1eb8c0]** |
| 13-20 | lights (point-light pos/colour, 3 directional lights as ITOF'd 4x4), `[21]`,`[22]` fade distance params (`0x1e9bb0` `6c02_0015`) |
| 23-26 | model matrix (4 rows) uploaded per object/instance |
| 27-35 | bounding-box corners [27..34] and viewport scale [35] (`0x1eea90`: `6c09_001b`) |
| 43-47 | scratch/aux: `[43]` = 3 packed ints, `[44],[45]` extra UV/consts, `[47]` null vertex scratch |
| 54.. | P1 direct strips: positions read with `LQI` from vi09 (starts at 55), strip lengths via `ILW.x 240(vi09)`, ST via `LQ 478(vi09)` |
| 65 | scratch ints (stage hand-off; `ISW/ILW .x/.y/.z 65(vi00)`) and, indexed by a vertex slot, the transformed-position array `65(vi)` |
| vertex slots | P0 inputs at `[9].x` (set A), `+225` (set B), `+450` (set C); processed arrays at `65(vi)` (position), `290(vi)` (colour/UV), `515(vi)` (`.w` = 6-bit clip outcode) - the 225-entry stride gives at most ~225 vertices per batch **[inferred]** |
| 773-980 | GIF output buffers (773/774 A, 802 clip ping-pong, 899 B, 980 fan output) |

**Model light block.** The light set builder `0x1c4148` (PAL profile key) keeps
the sun and the nearest point lights while the set holds fewer than the caller's limit (models 4, terrain 16); the
model upload `0x1e9fa0` writes ambient into `[8]` and exactly four slots into `[13..20]` (directions x 1/254 as a 4 x 4
matrix, colours as integers c x 255 packed in 8 bits as c / 2, so 2.0 is the brightest). A set of a model must never
hold more than four slots. `[video] model_lights` (4 .. 16, default 4 = original, `drakan_model_lights.cpp`, rules in
`runtime/world/include/world/ModelLights.h`) keeps the engine's set and folds the lights the limit cut off into those
four slots. In Catacombs 1C the cut lights are almost all real point lights (slot type 1) of large room pieces;
characters keep all their lights. The same implementation passed the Catacombs replay on both Windows disc
profiles. [Paired model-lighting runs](../journal/2026-12-11/usa-vertex-lighting.md#extra-point-lights-on-models)

### 3.4 What the microcode asks of the GS

Output is always a packed-mode GIF packet: `[tag]` + N x `{ST(s*q,t*q,q), RGBAQ(r,g,b,a,q), FOG(.w=F<<4), XYZ2 (12.4 fixed, .w = ADC)}`,
`PRIM = TRISTRIP(4)` for normal output and `TRIFAN(5)` for clipped polygons; PRIM attribute bits (TME, FGE, ABE,
IIP, AA1, CTXT...) come from a shadow copy of the GS `PRIM`/context state (`ld $v1, -0x6ff0(...)` in `0x1eb7e8`).
So the GS needs *textured, Gouraud-shaded, perspective-corrected, fogged triangle strips/fans with alpha*.

### 3.5 Interpretability verdict

* branch-heavy but entirely static control flow (no indirect jumps), all data-dependent behaviour is integer
  compare/branch, FMAC math with ITOF/FTOI, 15 `DIV`s with `Q`, one `P` (ERLENG) read;
* flag usage: the CLIP flag (`CLIP` -> `FCGET` -> mask, 8 sites) and, at two sites (0x0e10, 0x29c0), `FMAND` with mask 0x10 = the
  **MAC sign flag of the W result** after `SUBz.w` (w-z < 0, i.e. beyond the +z plane). Status flags (`FS*`) and the
  overflow/underflow/zero MAC bits are never consumed, so only the CLIP flag and the MAC sign bits need to be exact;
* FP semantics: PS2 VU float (no denorms/NaN/Inf, round-toward-zero-ish truncation, clamped overflow) matters mostly for
  determinism of the clipper; use a PCSX2-style `vuFloat` helper (or just IEEE with flush-to-zero) and verify by
  trace comparison with PCSX2 on a few frames;
* instruction timing: not required (in-order sequential semantics give the same result because FMAC/Q/P consumers either
  are separated by the programmer's NOPs/`WAITQ` or are ordered so program order == hardware order), *except*:

### 3.6 One branch-hazard site to emulate

`vu1_branch_hazards.txt` lists 57 write->branch-read pairs; 56 have one instruction of separation (fine). **One site
has the writer immediately before the branch**: `0x1108: IADDIU vi12,vi12,1` / `0x1110: IBEQ vi12,vi15,L_1188`. On real
VU1 (and in PCSX2 via `VIBackupCycles`) the branch sees the **old** `vi12`. Implement PCSX2's integer-backup rule in the
interpreter (or special-case this site).

## 4. EE-side graphics architecture

```
game code (C++ objects, vtables)                         -> 0x158148/0x161a78 (model/landscape draw), 0x1ab530/0x1c7410 (3D object draw),
  |                                                           HUD/2D in 0x1c1a34.., many vtable (jalr) call sites
  v
VU renderer (global obj 0x4e9ac0; ctor 0x1e88f8)         -> builds VIF packets in 3 uncached DMA buffers (0x50000/0x20000/0x50000 bytes)
  UNPACK/MSCAL/MSCNT/DIRECT/FLUSH/MSKPATH3 + A+D          chain tags: CNT(1) / NEXT(2) / END(7); tag upper half carries VIF codes (TTE)
  v
Display driver (global obj 0x4e8ef0, "Surreal PS2 Display", ctor 0x1d8930; buffer mgr 0x1d93c8/0x1dacb8)
  v
sceDma-like layer 0x1f1420 / 0x1f1750 / 0x1f17e0 / 0x1f1870 (send/sync)  -> DMA ch1 (VIF1, CHCR=0x145) and ch2 (GIF, CHCR=0x105)
  v
VIF1: UNPACK -> VU1 data mem, MPG -> micro mem, MSCAL/MSCNT -> run VU1, DIRECT -> PATH2 GIF packets
  v
VU1 microprogram -> XGKICK -> PATH1 -> GIF -> GS   (plus PATH2 DIRECT and PATH3 image uploads, with MSKPATH3 arbitration)
```

### 4.1 Key EE functions

| addr | role | conf. |
|---|---|---|
| `0x1d8930` | display ctor/init: `sceGsResetPath`(0x4afa18), `sceGsResetGraph(0, interlace=1, PAL(3), FIELD)` (0x4afb48 -> `SetGsCrt` syscall 0x02 via wrapper 0x4bbd60, `GsPutIMR(0xff00)`), allocates the packet buffer object, programs FRAME_1/ZBUF_1/XYOFFSET_1/SCISSOR_1/PRMODECONT/CLAMP_1,2/TEXA/COLCLAMP; draws a clear sprite twice | conf. |
| `0x1d8df8` | initial GS register shadow values (PMODE, SMODE2, DISPFB1/2, DISPLAY1/2 at display+0x130..0x168) | conf. |
| `0x1dfff8` | **per-frame display flip**: writes `PMODE 0x12000000`, `SMODE2 0x12000020`, `DISPFB1 0x70`, `DISPLAY1 0x80`, `DISPFB2 0x90`, `DISPLAY2 0xa0`, and queues FRAME_1/FRAME_2 (0x4c/0x4d) | conf. |
| `0x1e0180`, `0x1d93c8`, `0x1d97a8` | append an A+D register write (`reg`, 64-bit value) to the pending list / the DMA chain; `0x1d9de8` = `DrawPrim(prim, verts, n)` (e.g. prim 6 = SPRITE x2 for 2D) | conf./inf. |
| `0x1e0220 0x1e0268 0x1e04f4 0x1e0518 0x1e0290 0x1e03e8 0x1e0390 0x1e0478 0x1e01a0 0x1d9b88` | GS state setters: FOGCOL, FOG, DTHE, DIMX, TEST_x alpha-test, TEST_x ztest, FBA, ZBUF zmask, CLAMP, ALPHA_x | conf. |
| `0x1dacb8` | flush/kick: ends the current DMA chain and sends it (DMA ch1 via 0x1f1420) | inf. |
| `0x1dbfa8` | GS/DMA reset-sync: GS CSR 0x12001000 / BUSDIR 0x12001040 handling, waits on both channels | inf. |
| `0x1da260 0x1da7f0 0x1db730 0x1dc738 0x1dcb20 0x1dd2d0` | scratchpad-staged image transfers / EE-side primitive builders (8 vertex-format variants; `0x1da260` is called from the IPU/movie code at 0x177654) | inf. |
| `0x1dfcb8` | scratchpad (0x70000000) double-buffer swap helper used by all of the above | inf. |
| `0x1f1420` | `sceDmaSend`-like for chained transfers: D_STAT/D_PCR update, `QWC=0`, `TADR=tag`, `CHCR = 0x105 (ch2 GIF) / 0x145 (other, VIF1: TTE)`; accepts SPR addresses (`(a & 0x70000000)==0x70000000` kept, other addresses masked `& 0xcfffffff` to strip the 0x2.../0x3... cache aliases) | conf. |
| `0x1f1750`, `0x1f17e0` | ditto with explicit TADR flag / normal-mode send (CHCR=0x100) | conf. |
| `0x1f1870`, `0x1f1930`, `0x1d78f0` | DMA sync/wait (`"libdma: sync timeout"`) | conf. |
| `0x1e88f8` | **VU renderer init** (see section 2) | conf. |
| `0x1e8c78` | begin-scene: `UNPACK 6c04_0000` VP matrix, `MSKPATH3` (0x06000000/0x06008000) | conf. |
| `0x1e93b8 0x1e97a0` | upload viewport/fog consts to VU addr 4 (`6c03_0004`) | conf. |
| `0x1e9bb0`, `0x1e9fa0`, `0x1ea918` | upload fade params (21), lights (13..20, `6c08_000d`), ambient `[8]` and misc | conf. |
| `0x1eada8`, `0x1ec160`, `0x1ec8f0`, `0x1ecd48`, `0x1ecea0`, `0x1ed0b8`, `0x1ed350`, `0x1ef1c8` | per-batch emitters (vertex arrays via V3-32/V4-8/V4-16/S-* UNPACKs, `[9]` header, `MSCNT`) | inf. |
| `0x1edf90`, `0x1ee840`, `0x1ef9c8` | upload model matrix(es) and `MSCAL 0x26e0` (`1edf90`: one object; `1ee840`: array of 0x30-byte instance matrices, one packet each; `1ef9c8`: single matrix packet builder) | conf. |
| `0x1ef930` | loops over an object's parts calling `0x1ec160` (when a2!=0) and `0x1ec8f0` | conf. |
| `0x1eb3c8` | end-of-batch: GIF tag templates to VU addr 11/12, `MSCALF`, then flushes `DIRECT` A+D state | conf. |
| `0x1ebd60`, `0x1ed8f0`, `0x1ed508` | `DIRECT`/`DIRECTHL` GS state, `FLUSH`/`FLUSHA`, scene end + `MSKPATH3` | conf. |
| `0x1eea90` | bounding-box + viewport upload (`6c09_001b` -> VU 27..35) | conf. |
| `0x158148`, `0x161a78` | big model/landscape render routines (use DIRECT/DIRECTHL, VU renderer and the core path) | inf. |
| `0x1485c8` / `0x1489f0` | "render object with lights" sequence: `1e8c78, 1eba38, 1ef8b0, 1dacb8, 1eea90, 1e93b8, 1e9fa0, 1e9bb0, 1edf90, 1ed8f0, 1eb3c8, 1ed508` - good template for what B would have to hook | conf. |
| `0x4bb718..0x4bb8d0`, `0x1767a0`, `0x177654`, `0x177828` | libipu / movie playback (IPU regs 0x10002000.., D3/D4 channels 0x1000b000/0x1000b400); string "Initializing IPU library..." at 0x51b598 | conf. |
| `0x4bbd44 + 0x10*n` | syscall wrappers (`li v1,n; syscall`); `n=2` SetGsCrt, `0x70/0x71` GsGet/PutIMR | conf. |

Config/debug strings give names to the layers: "Disable VU Renderer", "Disable Core Renderer", "Sync DMA", "Render
Method: Direct DMA,Object Surface", "Display Rendering VU Time/Core Time/VB Time", "Texture Cache Size", "Model Cache
Size", "Splat Cache" (0x51d8a0-0x51e170, 0x5441b8). So the game itself distinguishes the **VU renderer** (VU1 microprogram
path) and the **core renderer** (EE-side transform, direct GIF prims through VU0 macro-mode, used for HUD/particles/etc).

### 4.2 Hardware/MMIO touched by the EE code (what the runtime must model)

| range | use |
|---|---|
| DMA ch1 VIF1 `0x10009000` (CHCR/MADR 10/QWC 20/TADR 30), ch2 GIF `0x1000a000`, ch3/4 IPU `0x1000b000/0x1000b400`, ch5 SIF0 `0x1000c000`; D_CTRL `0x1000e000`, D_STAT `e010`, D_PCR `e020`, D_SQWC `e030`, D_RBSR `e040`, D_RBOR `e050`, D_STADR `e060`; D_ENABLER/W `0x1000f520/f590` | channel descriptors are table-driven (`0x4e9b70..0x4e9bd8`; fields +4 QWC*, +8 TADR*, +0xc MADR*, +0x10 CHCR*, +0x14 chan#) |
| VIF1_STAT `0x10003c00`, FBRST `3c10`, ERR `3c20`, VIF1_FIFO `0x10005000`; GIF_CTRL `0x10003000`, GIF_MODE `3010`, GIF_STAT `3020` | init/sync only |
| GS priv: PMODE `0x12000000`, SMODE2 `0x20`, DISPFB1 `0x70`, DISPLAY1 `0x80`, DISPFB2 `0x90`, DISPLAY2 `0xa0`, BGCOLOR `0xe0`, CSR `0x12001000`, IMR `0x12001010`, BUSDIR `0x12001040` | display, screenshot (GS->EE via BUSDIR; `"ScreenShot%02d.tga"`) |
| IPU `0x10002000..0x10002030` + D3/D4 | FMV |
| scratchpad `0x70000000` (16 KB) | heavily used as double buffer for packet construction and as DMA chain source |
| VU0 macro mode (COP2) | only 69 instrs in 6 functions (0x1165b0, 0x116990, 0x197e40, 0x1d9de8, 0x1dd2d0, 0x1e05a8): `ADD/SUB/MUL(x,z,q)/MADD*/MULA*/MADDA*/MAX/MINI/ITOF/FTOI/DIV/WAITQ`, `lqc2/sqc2` x52. **No VCALLMS - VU0 micro-programs are not used.** |
| timers `0x10000000..` (profiling), INTC `0x1000f000` (DI/EI helpers), SBUS `0x1000f130/f180` | not graphics |

DMA/memory facts the runtime needs: packet buffers are accessed through the **uncached alias** (`| 0x20000000`); the DMA
engine must mask to 512 MB physical (or 32 MB), accept SPR addresses (`0x70000000` and `0x80000000` flag), and
honour TTE (`CHCR bit6`) so that the 2nd 64 bits of each chain tag are interpreted as two VIF codes.

### 4.3 VIF codes seen as immediates (`gfx_vifscan.py`, EE functions 0x1e8c78-0x1ef930)

`UNPACK` formats used: V4-32 (0x6c) for matrices/lights/consts, V3-32 (0x68), V4-8 (0x6e, incl. USN for
colours), V4-16/S-* in the vertex-array emitters; `STMASK 0x20000000`+mask word, `STROW 0x30000000` (row fill for masked
unpack), `STCOL 0x31...` (in non-render lib code), `MSKPATH3 0x06000000/06008000`, `FLUSH 0x11000000`, `FLUSHA 0x13000000`
(0x1ebec8), `MSCAL 0x14000000` (3 sites), `MSCALF 0x15000000` (1), `MSCNT 0x17000000` (8), `DIRECT 0x50000000` /
`DIRECTHL 0x51000000` (158148, 161a78, 1eb3c8, 1ebd60, 1ed8f0), `MPG` only in the one-time `.vutext` chain.
No double-buffer (TOPS/flag-bit) unpacks, no `ITOP`-relative addressing.

## 5. Display set-up

* `sceGsResetGraph(0, 1, 3, 0)` -> `SetGsCrt(interlace=1, mode=PAL(3), FIELD)` - the SCES (PAL) game runs 50 Hz interlaced
  field mode. Exact FRAME/DISPFB/DISPLAY geometry is computed bit-by-bit in `0x1d8df8` from fields in the display object
  and is **[unknown]** statically (needs one runtime capture of `PMODE/SMODE2/DISPFB*/DISPLAY*`/`FRAME_1`/`ZBUF_1`).
  Config keys `ScreenXOffset/ScreenYOffset` exist.
* `PMODE` uses both read circuits (code writes DISPFB1/2 and DISPLAY1/2): circuit blending is used for the "Screen Warp
  Effect" / "Warp Framebuffer, Warp Texture" feature and presumably fades - the PC presenter must support
  two-circuit alpha blending of two framebuffers, or the warp must be emulated at a higher level.

## 6. GS features the game uses

Confirmed from code (A+D register traffic through `0x1d93c8` and DIRECT packets):

* two rendering contexts (`FRAME_1/2`, `TEST_1/2`, `ZBUF_1/2`, `CLAMP_1/2` set in pairs; context index in display+0x8c);
* **alpha test** (`TEST.ATE/ATST/AREF/AFAIL/DATE/DATM`), **depth test** toggled between `GEQUAL` and `ALWAYS`, **z-write mask**;
* **alpha blending** (`ALPHA_x` via `0x1d9b88`), `FBA`, `COLCLAMP`, `DTHE`/`DIMX` (dithering matrix), `TEXA`, `PRMODECONT`, scissor, XYOFFSET;
* **fog**: per-vertex FOG (`FGE` in PRIM), `FOGCOL`; fog distances configured in the game's "Min/Max Fog Depth", "Fog Color at Zenith/Horizon/Bottom";
* textured primitives: `TEX0/TEX1/TEXFLUSH/CLAMP`, bilinear/trilinear modes (strings `Bilinear`, `Trilinear`,
  "Only upload used mips", "Landscape Texture Resolution" -> mipmaps via `MIPTBP`, `TEX1.MXL/L/K`);
* PRIM types: SPRITE (2D, `DrawPrim(6,..)`), TRISTRIP and TRIFAN (VU output); points/lines not seen;
* PATH2 `DIRECT` for state, PATH3 for image/texture transfers (with `MSKPATH3` around VU1 batches);
* GS->EE readback (BUSDIR) for screenshots; framebuffer used as a texture ("Warp Framebuffer", "Screen Brightness Texture",
  "Heatmap Texture (8bit)", "Procedural Texture with Hues" suggest **8-bit indexed (PSMT8) + CLUT** and render-to-texture).

**[unknown] statically:** the exact texture pixel formats (PSMCT32/24/16, PSMT8, PSMT4 and which use CLUT), because texture
`TEX0/BITBLTBUF` words come from texture-cache data and prebuilt GIF packets rather than literals. The 8-bit palette
strings strongly hint at PSMT8/PSMT4 + CSM1 CLUTs. A one-shot GS-packet logger (see 8) will settle this in minutes.

## 7. Strategy: (A) low-level GS/VU1 emulation vs (B) high-level replacement

### Option A - VU1 interpreter/recompiler + GIF parser + GS renderer (mini-PCSX2)

Pros
* **The game talks to the hardware only through a handful of well-defined paths** (VIF1 chains, GIF chains, GS priv regs, SPR,
  IPU). Everything above is ordinary recompiled EE code that needs no changes.
* The microprogram is small, static and branch-simple: interpretation is ~60 opcodes, <1000 lines; or run `vu1_micromem.bin`
  through a static VU->C++ recompiler (no indirect jumps) for speed.
* Bit-exact feature coverage for free: clipper, fog, lighting, UV warp grid, depth-alpha, instancing - **nothing to reverse
  engineer or re-write**, and all game-side quirks (state in the PRIM shadow, MSKPATH3 ordering) just work.
* Handles the unknowns (texture formats, framebuffer-as-texture, warp, screenshots, FMV blit through GS) without having to
  discover them first.

Cons
* Needs a decent GS implementation: local memory (4 MB, PSMCT32/24/16/16S, PSMT8/4/8H/4HL/4HH swizzling, CLUT0/1 CSM1/CSM2,
  TRXDIR transfers incl. local->local and host->local), two contexts, alpha/test/fog/dither/scissor, sprite + strip + fan.
* A hardware-accelerated GS back end that must be correct with aliased local memory (framebuffer reused as texture) is the
  hard part (that is most of PCSX2's complexity).
* CPU cost of the VU1 interpreter (modest for this game) and of a software rasterizer (640x448, two circuits: fine on a modern
  PC, but no upscaling).

### Option B - high-level replacement (hook the render functions, draw meshes with D3D11/Vulkan)

Pros: native resolution/widescreen, texture replacement, trivially fast, no GS memory emulation.

Cons (specific to this game, from the analysis above)
* The render API is **not a mesh API**: data reaches VU1 as UNPACKed *batches* of packed vertex/index arrays, flag words and
  GIF tag templates assembled across ~15 emitter functions (1ebd60..1ef1c8) with state carried in A+D streams and a
  PRIM shadow; you would have to re-implement the vertex/index decoding, vertex-cache semantics, lighting, UV-warp grid, fade/cull
  and clipping rules - i.e. re-write the microprogram plus its EE packer in C++.
* A second, independent renderer exists (the "core" path: EE-side VU0-macro transforms writing GIF prims, ~8 variants of
  vertex formats in 0x1da260-0x1dd2d0 plus all 2D/HUD, particles, landscape tiles in 158148/161a78/1626a8) which must also be
  hooked, plus screen warp / framebuffer feedback / palette tricks / `DISPFB` tricks.
* Texture management is GS-memory based (`Texture Cache`, mip upload, CLUT upload, "Force Texture uploads"): you must hook the
  upload and reconstruct textures from EE memory + TEX0 state anyway.
* Much larger reverse-engineering effort and many game-specific bugs; no automatic correctness oracle.

### Recommendation

**Do A, in two stages:**
1. **A0 (bring-up):** MMIO shim -> VIF1/GIF packet processors -> VU1 interpreter (implement MSCAL/MSCNT/MSCALF, E-bit, XGKICK
   *synchronously* copying the packet out of VU memory at kick time, integer-backup branch rule from 3.6) -> GIF parser -> GS
   **software rasterizer on full emulated GS local memory**, presented through a D3D11/Vulkan texture + two-circuit PMODE blend.
   Correct first; get the intro/menus/game running; log every GS packet.
2. **A1 (speed/quality):** keep VU1 + GIF front end; replace the rasterizer by a hardware renderer that batches the (fairly
   regular) TRISTRIP/TRIFAN/SPRITE output with a GS-memory-backed texture cache (key = TBP0/TBW/PSM/CLUT, CPU/GPU "dirty" tracking
   as in PCSX2), resolution scale, and render-target aliasing only for the few feedback effects. Optionally add a thin
   option-B layer later (hook `0x1485c8`-style entry points) for widescreen/camera tweaks.

Interim pragmatic tip for A0: because the microprogram only emits `{ST,RGBAQ,FOG,XYZ2}` vertices with `PRIM` from the shadow, the
GIF parser can feed a *vertex-level* hardware renderer very early (before a full GS memory model exists) as long as all
textures are first uploaded to emulated local memory by the PATH3/IMAGE transfers.

## 8. Next steps / things to verify at runtime

1. GS packet/GIF logger in the runtime: dump every `TEX0/TEX1/CLAMP/ALPHA/TEST/FRAME/ZBUF/FOGCOL/MIPTBP` write and every
   `BITBLTBUF.DPSM` to settle texture formats, CLUT usage and display geometry (section 5/6 unknowns).
2. Log the VIF1 chain: confirm that every `MSCAL` uses 0x0000 or 0x26e0 and count `MSCNT`s per packet to validate the E-ladder
   assumption in 3.2.
3. Compare the VU1 interpreter against PCSX2's on identical packets (golden XGKICK dumps).
4. Confirm the channel-descriptor layout around 0x4e9b70-0x4e9bd8 by dumping it after `sceDmaReset` (4af9b0 area).
5. Identify the FMV path (IPU `sceIpu*` in 0x1767a0-0x177828, PSS demux) - needs an MPEG-2 software decoder on PC.
6. The SPR/DMA aliasing rules (0x70000000 vs 0x80000000, 0x2.../0x3... uncached aliases) must be in the memory model before
   any DMA is run.

## 9. Renderer backends today

The plan of section 7 was carried out: the VU1 / GIF front end drives `runtime/gs` (`gsr_core`), which renders through
one of two hardware backends chosen at start-up from `[video] renderer` in `drakan.ini` (env `PS2X_GS`):

| `renderer` | Backend | Graphics API | Platforms |
| --- | --- | --- | --- |
| `webgpu` (default) | `WgpuBackend` (`wgpu_*.cpp`) on `gsr::rhi` and wgpu-native | Vulkan first; Direct3D 12 on Windows or OpenGL on Linux when no Vulkan adapter is usable | Windows, Linux, browser (the browser's own WebGPU) |
| `vulkan` | the same backend, with the adapter search held to Vulkan (`gsr::Config::gpuApi`) | Vulkan; falls back to the `webgpu` behaviour with a `[gsr-webgpu] Vulkan is not available (...)` line | Windows, Linux |
| `d3d11` | `D3D11Backend` (`d3d11_*.cpp`) | Direct3D 11 (D3D12 interop for DXR and neural rendering) | Windows |
| `sw` | the software GS (reference) | none | all |

`d3d12` and `opengl` name the other two wgpu-native APIs for diagnosis (ini / env only, not in PC Settings).
`gsr/renderer_choice.h` maps the names; `[gpu] device: <adapter> via <API>, ..., driver <text>` in the log is what the
adapter itself reported. There is no hand-written Vulkan backend: Vulkan is reached through wgpu-native.

On a PC with two graphics units both backends ask for the fast one. Direct3D 11 takes the first hardware adapter in
Windows' high performance order (`d3d11_adapter.h`), not DXGI's adapter 0, which on many laptops is the unit inside the
processor. A choice made for the game in Windows (Settings > Display > Graphics) comes first in that order. The log lists
the cards when there is more than one
([issue59-hybrid-laptop-gpu.md](../journal/2026-12-26/issue59-hybrid-laptop-gpu.md)).

**PC Settings > Display > Picture** has Brightness and Contrast sliders (`[video] brightness` and `contrast` in
`drakan.ini`). Both default to `1.0` and accept `0.5` to `1.5`. A change applies at once
(`gsr::Renderer::setPictureTone`, a live setting queued for the next frame). Before this they were ini-only and needed a
restart, so players with a dark screen saw caves as black with no way to lift them from the game. D3D11 and WebGPU
apply the adjustments to the game picture during the final window blit, before the host interface is drawn.
Brightness multiplies the RGB values. Contrast is an S-curve that keeps black at black and white at white: each half
of the range is raised to the power `contrast` towards mid-gray (`0.5 * (2x)^c` below 0.5, `1 - 0.5 * (2 - 2x)^c`
above), so 1.5 deepens shadows without sending a dark cave to pure black and 0.5 flattens the picture without lifting
black to gray (the earlier straight line about mid-gray did both; journal 2026-12-16/real-play-breath-brightness.md).

**PC Settings > Display > Ambient occlusion** offers Off, SSAO, and HBAO on D3D11 and WebGPU. Both modes use the scene
depth to shade close surfaces before the HUD draws. A plane fit in reciprocal depth gives the surface slope.
On a continuous surface the fit spans four render pixels. At an edge it uses the side whose depth extrapolates
to the centre pixel. A pixel where neither side fits on an axis (thin geometry, overlapping layers) gets no
occlusion: a slope of zero there made every nearer sample an occluder and drew dark lines along triangle edges.
Occlusion samples are measured above that plane in world units. The sampling
radius scales with the render target and the taps cluster nearer each pixel to pick up small contact shadows.
The screen radius is capped (72 GS pixels times the internal scale) and the world radius at most 900 units (about
Rynn's height), so a sample's weight falls off, squared, over the world radius the kernel actually covers at that
pixel, not over the 900-unit cap. Without that, a figure several hundred units in front of a far wall darkened the
wall in the shape of its silhouette (issue #46, `docs/journal/2026-12-10/issue46-hbao-halo.md`) and her legs printed
streaks on the ground around her (issue #55). An angle bias of 0.2 ignores samples less than about 12 degrees above
the plane, so the shallow creases between large terrain and water triangles are not outlined (issue #54,
`docs/journal/2026-12-18/issue54-55-ao-streaks.md`). With distance the reach shrinks to a few pixels on screen and the
shading of a steeper fold turns into a thin line along the polygon edge, so occlusion fades out between half and a
fifth of the capped screen radius, about 5,700 to 14,300 units away (issue #55,
`docs/journal/2026-12-18/issue54-55-foam-and-folds.md`). SSAO averages nearby depth samples.
HBAO follows the highest
occluding horizon in each sampled direction. Both draw in two passes. The first writes the raw occlusion to its own
target, with the 8 directions turned and the distances shifted by a 4 x 4 pixel pattern. The second averages exactly one
pattern over the pixels of the same surface and darkens the world with the result. With one fixed set of sample offsets
for every pixel, each silhouette edge was stamped onto the surface behind it once per sample, as stripes hanging in the
air beside figures and shelves (issues #46 and #55, `docs/journal/2026-12-23/issue8-46-sky-ramp-ao-stripes.md`). The
setting takes effect live and stores `[video] ambient_occlusion =
off | ssao | hbao` in `drakan.ini`. Ray-traced shadows already include ambient occlusion. Enabling both effects can
darken the same contacts twice. [HBAO reference](https://developer.download.nvidia.com/presentations/2008/SIGGRAPH/HBAO_SIG08b.pdf)

**One copy of the GS emulation.** What the GS decides exists once and is compiled into both backends
(`gs_backend_shared.h` describes the arrangement):

| Shared unit | Holds | A backend provides |
| --- | --- | --- |
| `gs_texture_cache.inl` | the texture cache: keys, decode, CLUT, mip chains, HD replacement and upscale jobs, the worker pool, palette-animated textures | `GpuTexture`, `createSampledTexture`, `copyAliasedBlocks` |
| `gs_draw.inl` | `Impl::draw`: classification of a draw, widescreen and HUD mapping, blend / depth / alpha-test decisions (`gs_pipeline_state.h`), constants, scissor, passes | `clearTarget`, `beginVertices`, `bindDraw`, `setPass`, `drawVertices`, `endDraw` |
| `gs_targets.inl` | target lookup and aliasing, which target a texture samples, dirty rows and stamps, readback skips, row refresh, target copies, uploads into targets, partial uploads, target storage, inventory canvas clears, depth buffers, the item grid capture | `beginReadback`, `copyTargetTop`, `patchTargetBlock`, hooks `replaceTargetTexture`, `clearCanvasMargins`, `replicateTargetRect`, `writeTargetRect`, `createDepthTexture`, grid copies |
| `gs_backend_api.inl` | the `BackendApi` forwarding, the scene-camera phase machine (world / GUI / subtitle / water / grid markers), object motion scopes, level changes, ray-tracing status lines | hooks `markGpuPass`, `worldPhaseOpened`, `motionWorldOpened`, `levelHistoryReset`, `sceneModelsNoted`, `acquireRayPass`, `rayPassOf` |
| `gs_present.inl` | the display image (circuits, PMODE, save preview, held menu over the loading screen), the latch, the window viewport and letterbox, the overlay's context, window screenshots, HUD clusters, `endFrame` (cache sweep, eviction, ageing) | `ensureDisp`, hooks `drawDisplay`, `acquireWindowImage`, `drawWindowImage`, `readWindowImage`, `presentWindowImage` and the upscaler's parts |
| `gs_images.inl` | captures, HD movie frames, wide menu backdrops | `readTarget`, hooks `readImage`, `createMovieTexture`, `writeMovieImage`, `drawMovieImage`, `createBackdropTexture`, `drawBackdrop` |

The hooks (namespace `gsr::backend_hook`) are free functions over the backend's `Impl`, defined in the backend file
before it includes the unit; they become members of the `Impl` when its state is shared (each unit's header comment
lists its own).

A backend file (`d3d11_textures.cpp`, `wgpu_draw.cpp`, ...) defines those functions, sets `GSR_IMPL` to its `Impl`
and includes the unit. A feature only one backend has is a flag in its `BackendCaps kCaps`, asked with
`if constexpr (kCaps.x)`: terrain and material detail, motion vectors, the temporal upscaler's reduced world,
readback prefetch, textures created off the render thread and `GSR_RB_VERIFY` are Direct3D 11 only today. Smaller
rules with their own unit tests stay in neutral headers (`gs_solid_mirror.h`, `rt_sync_rows.h`, `rt_local_copy.h`,
`rt_upload_runs.h`, `rt_texture_source.h`). The rule for new work: GS logic goes into a shared unit or header, a
backend file only holds API calls, and a missing capability is a flag, never a second copy of the logic. Still
written twice: the `Impl` state and the class declarations (`*_backend_impl.h`) and live settings / scale changes
(`*_device.cpp`); the other identical lines left are API boilerplate and hook signatures
([renderer-shared-code-2.md](../journal/2026-11-13/renderer-shared-code-2.md) lists them). The readback skips
(block and exact-bit, clean-block retention) are memory-exact: GS
memory and the targets hold the same with and without them; with automatic texture upscaling the picture can differ
by a few values in 255, because a texture in memory that a still-dirty target occupies is not upscaled. Proofs and
measurements: [renderer-shared-code.md](../journal/2026-11-12/renderer-shared-code.md).

A lost graphics device ends the session in order on both renderers (`gsr::Renderer::deviceLost`,
`gsr/renderer_session.h`): the renderer stops forwarding work, the host records the loss in `renderer_session.txt`,
shows one notice in plain words (what happened, the graphics card in use, that the game closes, that progress since the last save is lost, what
to try; `gsr::session::lossNotice`) and closes with exit code 0. Which Direct3D 11 results mean a removed device
(`DXGI_ERROR_DEVICE_REMOVED`, `_HUNG`, `_RESET`, `DXGI_ERROR_DRIVER_INTERNAL_ERROR`, and any other failure while
`GetDeviceRemovedReason` reports one) and the words for each are in `device_loss.h`; the Direct3D 11 call sites go
through `d3d11_device_loss.cpp` (`deviceOk`, `map`), which sets `BackendApi::lostNow`, so `gsr::Backend` stops at the
next forwarded call rather than at the next frame boundary. After a WebGPU loss the next start uses Direct3D 11 once;
after a Direct3D 11 loss nothing changes at the next start (there is no safer renderer), and a second loss in a row
says so in the notice. Direct3D 11 does not name the draw that hung, so the log then lists the last three frames' work
in order (`[gsr-trail]`, `work_trail.h`): pass, shader, target size, draws and vertices, with the card, its driver
version and the picture settings. The device is not recreated in the running game. Forced-loss test hook:
`GSR_TEST_DEVICE_LOSS` / `GSR_TEST_DEVICE_LOSS_SITE` ([env-flags.md](env-flags.md)). Proofs, the call-site list and
what recreating the device would take: [d3d11-device-removed.md](../journal/2026-11-13/d3d11-device-removed.md).
DLSS, DLSS ray
reconstruction and hardware ray queries need a raw D3D or Vulkan device, which `webgpu.h` does not expose, so they stay
on `d3d11`; the feature matrix and measurements are in
[vulkan-backend.md](../journal/2026-11-12/vulkan-backend.md).

## 10. Model detail: LOD and draw distance factors

The engine's model budgets are numbers compared in four guest functions, and the port scales them without touching
code or data (`ps2xRuntime/src/lib/drakan_model_detail.cpp`, rules in `runtime/world/include/world/ModelDetail.h`,
PAL addresses only):

| Guest function | Compares | Port setting |
| --- | --- | --- |
| `0x102c90` LOD selector of skinned models (a0 controller, a1 model, f12 squared camera distance; table at model `+0xbc`, 16 bytes per LOD, squared distances; hysteresis 2^20) | f12 with the table | `[video] lod_distance` divides f12 by factor squared; a LOD that uses materials LOD 0 does not use is never reached above 1 |
| `0x18b760` near / far model of static objects (model `+0xb4`, `+0xb8`) | f12 with one squared distance | same factor |
| `0x18ba28` draw-distance test (a0 object): hidden when the camera is beyond `min(object +0xf8, level view distance * 2048) + radius`; flag 0x200 (fade) beyond 0.75 of it | object `+0xf8` | `[video] draw_distance` multiplies `+0xf8` for the call. With `draw_distance_taper` (default 1), the result is `max(own, min(own x factor, 70000))`. Pickups use at least 4× and bypass the taper. |
| `0x189b38` render method (passes `+0xf8` to the VU1 distance fade) | object `+0xf8` | same factor, for the call |
| both of the above, sprite animations (engine class `0x10001`, mode `0x10000000` = size-based `radius x 70.71`) | object `+0xf8` | at least 70,000 units (or the level view distance `+0x388` x 2048 when nearer) at any factor, rule `effectDrawDistance`; env `DRAKAN_EFFECT_DRAW_DISTANCE=0` turns it off. A breath trail puff's own distance is 13,000 to 45,000 units, so most of a 40,000 units/s projectile's trail was hidden ([breath smoke trail](../journal/2026-11-29/breath-smoke-trail.md)) |

**View distance and distance fog** (`[video] view_distance`, 1 to 3, default 1, PAL; `drakan_view_distance.cpp`,
rules `runtime/world/include/world/ViewDistance.h`). The "level view distance" above is one world field, written with
the distance fog by the world's fog setter `0x142f70` (a0 = world `0x4de5e0`, f12 = far in cells, f13 = fog range in
cells; called with 16 / 6 at world creation and at level load with the level's own numbers: 75 / 48.75 in Surdana and
the converted Order of the Flame levels, 45 / 31.95 in Ravenshold). It writes `+0x388` far (cells), `+0x38c` (far x 2048)^2 and the fog record `+0x394..+0x3b0`
(F, S^2, F^2, 1 / (F^2 - S^2), F, R, 1 / R, S with F = far x 2048, R = range x 2048, S = F - R: the fog starts at 53760
units and is full at 153600). Readers:

| Reader | Uses | Option |
| --- | --- | --- |
| `0x153828` terrain view (once per frame): grid radius in cells, the fog record pointer for the frame (`0x147450`) | `+0x388` | scaled |
| `0x1535b8` view frustum corners at max(`+0x388`, `+0x390`) cells | `+0x388` | scaled |
| `0x18ba28` object draw cap `min(+0xf8, far x 2048)` | `+0x388` | scaled |
| VU1 fog constants of every draw (`0x1e97a0` from `0x189b38`, `0x1581bc` chunk draw, `0x1626a8`, `0x133498`, `0x1289ac`, `0x1ab7b4`), `0x1afaa8`, `0x1b0a34` | fog record | scaled |
| particles `0x193d08` (half far), `0x1941a0`, `0x195878` (0.9 far) | `+0x388` | scaled |
| `0x15cba0` per-layer object activity: objects within `min(+0xf8, far x 2048) + radius` of the camera get their `+0x50` method called | `+0x388` | original (the call runs with the unscaled value) |
| sound `0x1b1ee0`, `0x1b7f30` (PlaySound) | `+0x38c` | original (written back after every setter call) |

The underwater fog (`0x142fe0`, `+0x390` 47.75 cells, record `+0x3b8`) is not touched. The grid radius is bounded by a
static table of 64-byte rows at `0x556e90` (2 x radius + 1 rows) with about 470 rows of room before the next variable,
hence the cap of 3. What it shows and costs: [view distance](../journal/2026-11-14/ootf-view-distance.md). The default stays 1
(costs below).

**Far scenery** (`[video] far_scenery`, default 1, live, needs `heap_extend`; same file, rules `widenedList`). The terrain
draw `0x152330` draws the layers of the view layer's `visible` list (view layer `0x4dad58 +0x8c`, layer `+0x70` u16
list, `+0x78` count), and the lists were made for the original distance (Ravenshold: listed layers reach 72 cells for a
45 cell view distance). So a larger view distance showed where the list ends: the sea as a flat plane with a straight
edge, and in the converted Islands sea holes over islands the list does not name. With a factor above 1 the draw walks
the closure of the lists from the view layer over layers whose box lies within the scaled view distance + 2 cells,
original entries first. The list lives in one block from the game's heap (malloc under the heap semaphore `*(0x515260)`,
polled) and is swapped into the view layer for the draw's layer loop only; the cell lookup `0x14b6b8` (actor and view
refiling) is given the original count for its call. Cost: Drakan 2 within noise to +1.7 ms at 2 (Ravenshold,
Surdana); converted Islands 7 ms at 1, 28 at 1.5, 37 at 2 (the far floor layers: no terrain detail level, full PC
grid); at 2 the 8 MB pack texture cache overflowed, so `game_texture_cache_kb = auto` gives packs 16 MB while far
scenery widens the draw. Pictures and numbers:
[view horizon](../journal/2026-11-14/ootf-view-horizon.md).

**Far land** (part of far scenery, `DRAKAN_FAR_LAND=0` turns it off alone; rules `world/FarLand.h`). The converted
Order of the Flame levels keep the PC `visible` lists, made for the PC fog (12 / 30 cells): no list names a floor or
ceiling more than about 35 cells away, and nearer layers only when the PC thought them visible from the ground, while
the converted level keeps the PS2 view distance (fog from 26 to 75 cells). So hills and river banks were missing and
the sky showed through, cut along layer edges. At `view_distance` 1 in a converted level
(`drakan_texture_budget::convertedLevel`) the same swap gives the draw the view layer's own list plus the unlisted
floors and ceilings visible across the current fog range plus the engine's two-cell margin. The search starts at the
camera cell (2,048 units across), using the corners and centre at the top of a 1,024-unit height bin for line of sight.
The renderer caches these lists per terrain layout, fog range, view layer and camera cell. Rift Crystal uses its
authored lists at every view distance because the terrain search cannot see the model walls between chambers.
Gameplay and collision use the authored lists. `DRAKAN_FAR_LAND_REACH` can cap the search for performance comparisons.
With far scenery enabled, `game_texture_cache_kb = auto` gives converted levels 16 MB.
Disc levels keep the native 5.4 MB only at the original distances: with any of `view_distance`, the model draw or
LOD distance or the ground texture distance above 1, `auto` raises them too (16 MB with `heap_extend`, else 8 MB).
At the native size Stratos at view distance x3 missed over 13,000 texture loads in a few minutes, which drew sky
panels garbled or as bare fog and let islands vanish (issue 53).
[distance view](../journal/2026-11-16/ootf-distance-view.md).

Object `+0xf8` comes from the model's 0x0200 float (`shading & 0x20000`), from `radius * 70.71` (`0x17f8d8`) or from a
setter (`0x17d2c8`); the mode is in object `+4` bits 0x30000000 and 0x5f0ac723 means no limit. Only skinned models
have LOD tables (57 on the PAL disc). Both renderers draw what VU1 emits, so the settings need no backend code.
Numbers, pictures and what is not established: [gfx-models](../journal/2026-11-12/gfx-models.md).

The pickup multiplier applies to weapons, usable items and power-ups (object types 10, 11 and 12) on the PAL-backed
port, including Order of the Flame. Both hooks restore the stored distance after the guest call, so pickup reach
and the engine's object activity tests use the stored value.

**Draw distance taper** (`[video] draw_distance_taper`, default 1, live; rule `taperedDrawDistance`). On the Drakan 2
disc the factor's cost at 1.5 was mostly large props whose own distance is already 75,000 units or more (castle details,
rocks, buildings, deep in the fog), while what pops in (grass, flowers, small props, villagers) sits at 4,000 to 37,000.
With the taper the factor extends an object at most to 70,000 and leaves objects at or beyond 70,000 alone. Surdana
meadow at 1.5: added vertices 5,896 -> 1,928, VU1 work added by the factor -65 %, frame time -13.5 %; at 2 the villagers
and grass remain (VU1 -18 % of the added work). Order of the Flame start: no change (only small objects are added).
Numbers and pictures: [issue 6 draw distance taper](../journal/2026-11-15/issue6-draw-distance-taper.md).

## Material detail: per-pixel relief on the GS path (2026-11-12)

What a GS draw carries: screen-space vertices (x, y, z, fog), one vertex colour (the game's lighting, baked or summed
by VU1), ST and Q, one texture, the blend / test state. No normal, tangent, world position or light. The engine's
world camera (`SceneGuideCamera`) is published separately, and with DLSS or a ray effect on the lighting snapshot
(`SceneLighting`: the sun vector, colour and ambient of the terrain layer under the eye, read from the layer record at
`+0x124`, `+0x130`, `+0x13c`, plus its point lights).

That is enough for a per-pixel surface frame without touching the vertex stream (`gs_material.inc`): Q is 1 / w and
linear in screen space, so the view-space position of a pixel is `ray(pixel) / Q`; its screen derivatives give the
face normal, and with the UV derivatives the directions of u and v on the surface. `material_detail` uses the frame to
shade the relief of a texture's material map (`hd-textures.md` 12) from the sun, as a factor on the texel before the
vertex colour and fog. The flat-normal term is left out, so nothing is lit twice: the vertex colour keeps the scene
lighting, the factor only moves light between the slopes inside a texture. The normal is per face (no smoothing across
triangles), which is exact for the detail term because it only uses the tangent directions.

Split: `runtime/gs/src/material_detail.h` holds the table, the draw rule, the constants, the packed texel and a CPU
mirror of the shader (no graphics API; `gsr_test_material_detail`); `d3d11_material.cpp` holds the Direct3D 11 objects
and the per-draw binding. The material pixel shader is a second variant of `PSMain` (`MATERIAL` defined), bound only
for draws that take it: with the setting off the pipeline is the one without the feature. Constant buffer b4, map t3,
sampler s3 (the terrain detail uses b3 / t2 / s2). Near terrain is drawn from the game's run-time splat composites,
which have no pack image and therefore no material map; measurements, pictures and limits:
[gfx-materials](../journal/2026-11-12/gfx-materials.md).

## Terrain: ground texture distance, world-space detail and side projection (2026-11-12)

Three player settings for the height-field terrain (ground, hillsides, mountains), all off by default and exact
no-ops when off: `terrain_distance` (guest side, every renderer), `terrain_detail` with `terrain_detail_strength`,
and `terrain_cliffs` (both Direct3D 11 only so far). Facts, pictures, cost and limits:
[gfx-terrain](../journal/2026-11-12/gfx-terrain.md).

**How terrain reaches the renderer.** Every chunk (draw page) of a terrain layer, up to 12 x 12 cells of 2048 units,
is drawn through VU1 as perspective textured triangles, once per texture:

* the base pass: the group's far colour map (the level's `..TS.TXD` texture, 256 px, 4 texels per cell), always, at
  full weight;
* one "splat" pass per ground texture of the chunk, with the blend weight in the vertex alpha. A material's "Base
  Tiling Size" says how many cells one tile covers (grass and dirt 1, snow 2, the outdoor rock 4, so the 128 px rock
  has 32 texels per cell), and textures with an alpha channel (the rock) are drawn a second time with texture alpha
  on (the material's noise pass).

Guest `0x158148` (layer, page) decides the passes: a splat is drawn while the squared distance from the camera to the
chunk's box, times the square of one view float `s` (`*(0x5565c8) + 0x3c`, 1.0 in play), is under the square of the
material's "Splat Fade Distance" (30 cells for most ground, 45 or 50 for rock), and the vertex program fades its
weight linearly with view depth: `alpha = weight * (1 - depth / (fade / s))`. A ground texture has therefore lost a
third of its weight 20000 units away and the 4 texel colour map shows through: that, the top-down mapping on steep
faces, and the low texel density of the rock are why mid-range mountains are soft. Nothing is composited at run time
(the "Splat Cache" is a byte budget for the draw pages).

All of these passes share one GS state: `ALPHA` 0x44, alpha test "greater than 0", depth test GEQUAL with depth
writes, `MODULATE`, both axes repeating. `terrain::classify` (`runtime/gs/src/terrain_detail.h`) tests exactly that;
`GSR_TERRAIN_AUDIT=1` checks it against the geometry (terrain vertices lie on the 2048 unit grid). The engine's
projected character shadow is a pass of its own over the terrain (the character's render target as texture, clamped,
depth writes masked, alpha test GREATER 2, vertex alpha 21 to 35 of 128) and never takes the terrain flags. Vertex
colours carry the baked lighting, the fog value comes per vertex, and nothing in the stream says "terrain" or carries
a normal or a world position.

The Order of the Flame converter keeps the original rock tile on a steep cell when either visible triangle exceeds
the cutoff. If the chunk also uses the native replacement rock, that pass draws under the original tile so its
coarser texture cannot cover the restored detail. [Wartok Canyons comparison](../journal/2026-11-19/wartok-rendering.md)

On Direct3D 11, Order of the Flame also uses world-space relief on distant cliff faces. The shader shades the existing
paint before fog, including the far colour map, so the texture on steep snowy mountains keeps visible surface detail.
The relief fades in with slope and distance and uses the same world-space samples on each terrain pass. It uses the
normal texture distance and does not require a rebuilt level pack.

In Order of the Flame, snowy mountain ranges in Wartok Canyons, Grimstone Mines, Grotto and the air versions of Arena
of Death and Grotto of Death use local snow lines. Snow collects lower on ledges and builds into continuous cover at
the highest elevations. Steep faces at the snow line show patches over the rock. The added ranges use the palette of
Drakan 2's Blue Snow and receive each map's terrain lighting and fog. Range boundaries and snow lines account for
nearby cave floors. The range above Wartok's first rope bridge uses its existing palette.

**Ground texture distance** (`terrain_distance`, 1 to 4, PAL): `drakan_terrain_distance.cpp` wraps `0x158148` and
divides `s` by the factor for the length of the call, which moves both the cut-off and the fade of every material out
by that factor (rules and numbers: `runtime/world/include/world/TerrainDistance.h`). No level data, material or code
changes. It costs terrain passes: about twice as many splat passes and vertices at factor 2 at the Surdana start.

**Extended game heap** (`[general] heap_extend`, `extended_heap_mb`; `drakan_extended_heap.cpp`): both disc profiles use the shared allocator hooks. The game has one
heap (newlib's dlmalloc: malloc `0x4ac628`, realloc `0x4acef0`, free `0x4acc40`) that grows by sbrk (`0x4bc7b8`) up to
`EndOfHeap` (0x1f00000, under the main stack and the runtime's RPC pool): about 25 MB. The engine builds a draw block
per terrain layer in view (`FUN_00154060` .. `FUN_00157a08`: chunk records, group arrays and draw pages of 0x400 bytes
or more that the VIF1 DMA reads) from that heap and evicts only layers not drawn this frame, so the blocks of one
frame's visible layers must fit at once. Disc levels list at most 524 chunks in one visible list; converted Order of
the Flame levels up to 5,656, which ran the heap out (malloc 0, then `[memset] bad size ... ra=0x157d7c` and a jump to
0 or a hang). The host reserves guest RAM up to `PS2_RAM_SIZE` = 256 MB (`ps2_memory.h`: the largest power of two below
the I/O registers at 0x10000000, which is what the recompiled code's address decode `(a & 0x1FFFFFFF) < PS2_RAM_SIZE`
allows) while the game keeps the retail 32 MB layout (`PS2_RETAIL_RAM_SIZE`: stack, heap end, `GetMemorySize`, RAM
dumps). Only the retail 32 MB is committed at start (`runtime/ps2_guest_ram.h`: Windows reserve / commit, a stray access
to an uncommitted page commits it; POSIX lazy mapping; WebAssembly keeps 64 MB in one allocation). With `heap_extend`
the runtime answers the guest's sbrk: as before below the retail end, and a request past it continues the heap at
0x2000000 up to 0x2000000 + `extended_heap_mb` (default and most 224). dlmalloc takes the jump as a foreign sbrk, fences
its old top chunk and frees its rest, then serves every malloc, realloc, memalign and free of the game from both ranges
with its own bookkeeping; its trim (sbrk with a negative size) gives host pages back. The start-up heap probe
(`0x4ac1f0`, three 32 MB mallocs it expects to fail) keeps the retail answer. Rules: `world/ExtendedHeap.h`
(`world_extended_heap_test`). Host-side readers of game objects bound pointers by `PS2_RAM_SIZE` (round 6 audit), the
harness by `live_drive.RAM_SIZE`.

**Terrain draw-page cache.** For a converted level with the extended heap, the native eviction pass raises its budget to
16 MiB or one quarter of the configured extra heap, whichever is smaller. Higher level budgets are preserved.
The extra room keeps recently visible terrain available through a turn. The guest still builds and evicts draw pages.

**Terrain draw page pool** (`[general] terrain_page_pool`, used only with `heap_extend = 0`): allocations whose return
address lies in the terrain builder take a block of a best-fit pool over the extended range instead (malloc, realloc
and free wrapped; frees and reallocs of pool addresses go back to it, everything else runs the original allocator, a
full pool falls back to the game heap). The pool commits host pages in 2 MB steps as it grows and gives whole steps
back when its top runs free. The pool relocates terrain allocations and uses the level's native cache budget.

**World position per pixel.** The vertex Q is 1 / clip w at full float precision and is linear in screen space, so a
pixel's camera-relative world position follows from its pixel position, Q and the engine camera the host publishes
(`SceneGuideCamera`): `rel = (1 / Q) * (d0 + px * dx + py * dy) + base` (`terrain::Unproject`, built through view
space; going through the inverse of the whole world-to-clip matrix loses three digits). Render scale and the temporal
upscaler's jitter are folded into the constants, so the position is the same under DLSS.

**Terrain detail.** The layer colour is multiplied, before fog, by a factor from three octaves of one procedural
tiling noise volume (64^3, two 8 bit channels, generated at start-up, about 600 KiB with mips; no art asset) sampled at
the world position: periods 224, 1408 and 9728 units, each in its own rotated frame, amplitudes 0.12, 0.025 and 0.04
of the colour. The second channel is the noise one step towards a fixed light in the volume's frame, so the
difference of the channels is a relief term (0.30, mostly on the fine octave) at no extra fetch: three fetches per
pixel and layer pass in all. The two finer octaves and the relief fade to 30 % between 3000 and 17000 units from the
camera; the slow octave breaks up the visible tile repeat and keeps its strength. The medium octave is kept weak on
purpose: detail with features of the size of a character's shadow and a swing like the shadow's (16 %) hides the
shadow (`mediumScaleSwing`, tested). A volume needs no projection and no normal, so the detail cannot stretch on a
cliff or show a seam at a triangle, cell, chunk or layer border, and every splat pass of a pixel gets the same
factor, so the blend of the layers is the original blend times that factor. The mean of both channels is mid grey at
every mip level: far terrain converges to the picture without detail. Pixels with vertex alpha 0 (no weight, dropped
by the alpha test) skip the work.

**Cliff textures.** On steep faces the splat textures are sampled from the side (world height against x or z, at the
density of the mapping from above) instead of from above, where one texel covers `1 / normal.y` texels of slope.
The weight comes from the normal of the height field itself, not of the drawn triangle (triangles are 4 m wide and a
per-triangle weight shows every edge): `terrain::buildNormalGrid` turns the resident height field the ray effects
already capture into a grid of vertex normals (up to four stacked layers per grid vertex), uploaded as a float
texture array once per level, and the shader interpolates it at the pixel. The side projection starts at a slope of
50 degrees and is complete at 66 degrees. Textures with a tile period of 2048 * 2^n units up to 8 cells take part.
The blend weights stay where they are, but the pattern inside a tile, including the rock's alpha noise that lets the
layer below show through, lands elsewhere on the face than in the stretched original, so patches of grass and rock
look rearranged there. The far colour map stays mapped from above.

**Shader and bindings.** `gs_terrain.inc` is included into `kHlslMain`; the terrain code runs behind two pixel flag
bits (`PF_TERRAIN`, `PF_TERRAIN_SIDE`) that `D3D11Backend::Impl::prepareTerrain` (`d3d11_terrain.cpp`) sets per draw.
Constant buffer b3, noise volume t2, normal grid t4, sampler s2. The texture is sampled in one loop over up to three
projections; a draw without the side flag runs one iteration with weight 1.

## Item overlays: depth clear under an item's parts (2026-11-28)

The native 3D item overlay `3aff40` (Quick Inventory bar `3b1288`, its pickup display, the item list `2c1210`) draws
an item over the finished world after a depth-only clear (`1342e0` -> `146df8`, ZTST ALWAYS, FBMSK all, Z 0) of the
projected box of the item handle only (handle `+0xb8`, projected by `1336a8`). The item's part objects (instance
`+0x108`, drawn by `3b0868`) are outside that box, so nearer level geometry hid them (GitHub issue 22: the club's head
behind a tree trunk); the original code has the same gap. `drakan_item_overlay.cpp` widens the rectangle of that one
call (return address `3b0784` on PAL and `3b05a4` on USA) by the parts' projected boxes. The GS packet stays the game's own.
`DRAKAN_ITEM_OVERLAY_DEPTH=0` turns it off. Details: [issue-22-quick-slot-depth.md](../journal/2026-11-28/issue-22-quick-slot-depth.md).
