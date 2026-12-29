# 006: The whole-program recompiler and the first boot

Status: current
Date: 2026-12-24

## What exists

- `tools/recomp.py` translates **all 2,308 functions** of SLUS_201.74 to C: 190,764
  instructions, 37 jump tables, no function failed, no instruction left untranslated. Output:
  `build/recomp/part_NNN.c` (120 functions each, 7.2 MB in all), `rr_funcs.h`, and
  `rr_table.c` (guest address to function, sorted, for `rr_call`). About 2 s.
- `runtime/rr.h`: the EE register file `rr` (128-bit GPRs, LO/HI with the second pipeline, SA,
  FPU with ACC, VU0 vf/vi/ACC/Q/I), guest memory (32 MB RAM and its kseg/uncached mirrors, the
  scratchpad at 0x70000000, MMIO through `rr_io_read`/`rr_io_write`), the unaligned loads and
  stores, integer multiply/divide with the EE's divide-by-zero results, the MMI lane ops and the
  VU0 macro ops (broadcast, Q, I, ACC, dest masks, `vopmula`/`vopmsub`, `vclipw`, `vftoi0`).
- `runtime/ps2float.h`: Downhill Revived's EE float rules (clamping, no denormals, the FPU's
  add/sub alignment), copied unchanged (GPL-3.0-or-later).
- `runtime/rr_runtime.c`: the register file, RAM, address dispatch, fatal stop.
- `runtime/boot_probe.c`: runs the game from its entry with a few kernel calls answered and
  logs everything else.
- `tools/build_probe.py [--run]`: all of the above in one command (GCC, about 50 s).

The whole program compiles with GCC 15 (MinGW-w64) at `-O1 -Wall` with no errors; the only
undefined symbols are the runtime's own API.

## Translation rules

- One C function per guest function, `void F_<name>(void)`; registers live in `rr`.
- A branch's condition is computed before its delay slot runs; branch-likely runs the delay
  slot only when taken. A delay slot that is also a branch target is emitted again behind its
  label (`if (0) { L: ...; }`).
- `jal` to a known start is a direct call (and sets `$ra`); `jalr` and calls or jumps to an
  address that starts no function go through `rr_call` (binary search of `rr_table.c`).
- `jr $ra` returns; `jr` on another register switches over the function's labels and the data
  words that point into it; anything else leaves through `rr_call`.
- A function whose last instruction falls through calls the next function.
- `paddub $d, $s, $zero` (CodeWarrior's move) is a plain 128-bit copy.
- EE words rabbitizer leaves raw are decoded by hand: `sqrt.s` (116), `cvt.w.s` (738), and VU0
  `vclipw` (8).

## Known simplifications (to revisit)

- FPU `madd.s`/`msub.s`/`madda.s` round as add(acc, mul(fs, ft)); the EE fuses differently in
  edge cases (Downhill Revived's finding 026 has the details).
- VU0 MAC and status flags are not computed (no game read of vi16/vi17 seen yet); the clip flag
  is.
- `rr_call` dispatches only to function starts. A call into the middle of a function stops the
  run with its address.
- No register caching: every register access goes through `rr`. Speed is unmeasured.

## The first boot (`tools/build_probe.py --run`)

The recompiled crt0 runs: SetupThread (stack 0x01FFFFF0), SetupHeap (0x24B010..), the C
library's EndOfHeap calls, then libkernl's SIF setup: reads DMAC channel registers, SifSetDChain,
AddDmacHandler(5), EnableDmac(5), and `sceSifInitCmd` polls SIF register 4 for the IOP's boot
flags. With SIFINIT | CMDINIT | BOOTEND (0x70000) answered, it sends two system commands by
SifSetDma to the IOP's command buffer:

- `0x80000000` (change SADDR): the EE's receive buffer at 0x1F7440;
- `0x80000002` (init RPC).

It then spins on RAM, waiting for the IOP's answer: **the next milestone is the SIF and IOP
side**: a SIF command and RPC emulation that answers the EE as the IOP modules would (sifcmd,
sifman, then LOADFILE for the modules in `cdrom0:\MODULES\`, libcdvd's RPCs, padman, mcserv and
AUDIO.IRX's mailbox of finding 003). Downhill Revived's `port/hle/` (sif, iop, cdvd, pad, mc)
is the model.
