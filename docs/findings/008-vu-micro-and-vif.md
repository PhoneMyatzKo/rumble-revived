# 008: VU micro mode, the VIFs, and the first race

Status: in progress
Date: 2026-12-30

## Why

In the front end (`\DATA\FEND\FE.LSC`) the game spun forever in a particle emitter
(`func_00172A30`, the loop at `L_00172EEC`: while the distance to the last particle is at least
the spacing, subtract the spacing and spawn one). The distance was 2^64, the square root of
FLT_MAX, because the emitter's matrix was garbage (rows of 0, 9.9e32, FLT_MAX). The game computes
its matrices with VU0 microprograms started by `vcallms` (72 call sites; entries 0x000, 0x100,
0x160, 0x2C0, 0x318, ...), and the runtime only logged `vcallms`. The microcode itself reaches VU0
by a VIF0 chain DMA that the probe "finished" without moving a word, and writes to VU memory
(0x11000000-0x1100FFFF) were dropped.

## What exists

- **VU memory** (`runtime/rr_runtime.c`, `rr_vu_mem`): VU0 micro and data memory (4 KB each,
  mirrored over their 16 KB windows) and VU1's (16 KB each), reached by the EE through
  `rr_ptr_slow` like the scratchpad, so `lq`/`sq`/`lqc2` to VU memory work.
- **VU micro interpreter** (`runtime/vu.c`, written for this project). Every upper (FMAC) and
  lower instruction of the VU instruction set except VU1's XGKICK, XTOP and the EFU. A pair
  reads its registers before either half writes; the upper result is written last. Timing where
  results depend on it: FMAC and load results ready 4 cycles after issue (a reader stalls), MAC,
  status and clip flags seen by flag reads 4 cycles after issue, Q written when the division
  ends (DIV/SQRT 7, RSQRT 13), WAITQ. The E bit ends the program after its delay slot. Float
  arithmetic is `ps2float.h`'s (clamped, no infinities, NaNs or denormals). VU0 runs on the
  EE's COP2 registers (`rr.vf`, `rr.vi`, `rr.q`, `rr.i`, `rr.vacc`); VU1 has its own.
  References: the VU User's Manual, PCSX2's VUops.cpp (GPL-3.0) for what the manual leaves
  open (the R register's generator), Downhill Revived's `port/runtime/vu0_interp.c` (GPL) for
  the timing model. Downhill's file itself was not adapted: it is built around SIMD, wasm,
  NEON, an AOT mode and an IEEE emulation layer we don't need.
- **VIFs and their DMA** (`runtime/vif.c`, written for this project). A transfer to VIF0/VIF1
  runs when CHCR.STR is set: normal mode, or source chain mode through the DMA tags (refe, cnt,
  next, ref, refs, call, ret, end; TTE). VIF codes: NOP, STCYCL, OFFSET, BASE, ITOP, STMOD,
  MSKPATH3, MARK, FLUSH*, MSCAL/MSCALF/MSCNT, STMASK, STROW, STCOL, MPG, DIRECT (skipped),
  UNPACK in every format with the CL/WL cycle, mask, mode, row and column registers and VIF1's
  FLG double buffer. VIF0's MSCAL runs VU0. VIF1 loads VU1's memories but VU1 is not run (no GS
  output yet). The DIRECT and MPG data are not padded to a boundary: a first try that skipped
  words to a quadword boundary was wrong (see Surprises).
- **GS image download** (`boot_probe.c`): while GS BUSDIR (0x12001040) is 1, VIF1_STAT reports
  FDR and a full FIFO, and the VIF1 FIFO (0x10005000) reads zeros, so `sceGsExecStoreImage`
  finishes.

## Results

The boot goes on from the front end: `\GLBLDATA.PS2`, `\DATA\FEND\HELP1.LSC`, then a track,
`\DATA\LOCSE\SE1.TRK` and `SE.AV`. The game phase `D_001F21E4` is 4 (racing) from about field
1,500 on, and a run of 9,000 fields (2.5 minutes of game time) ends at its field limit with no
hang: about 3.25 million VU0 programs (51 million instruction pairs), 37,682 VIF1 transfers.
With `RR_AUTOPAD=1` this is probably the attract-mode demo race or a race the pad presses
started; nothing is drawn yet.

## Surprises

- A VIF1 report of unknown codes looked like a missing alignment pad after DIRECT. It wasn't:
  with the place in the quadword logged per code (`code@place+data words`), DIRECT codes sit
  where their data needs no pad. The unknown words come from a **ref** tag
  (`30000009 006D8370`) reached through a **next** tag with no data; the ref's 9 quadwords hold
  vertex-like data, not VIF codes. Likely the game fills or patches that list while the DMA is
  in flight (or relies on DMA timing), which an at-once transfer doesn't see. Harmless until
  VU1 renders; open.

## Next

- VU1: run it on VIF1's MSCAL, XGKICK to a GS packet sink, then the GS renderer.
- The open VIF1 desync above, once VU1 runs.
- Real VIF timing only if the desync needs it.
