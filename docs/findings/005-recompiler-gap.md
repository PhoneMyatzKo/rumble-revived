# 005: What Downhill Revived's recompiler lacks for this game

Status: current
Date: 2026-12-24

The census (`asm/nonmatchings/text`, every function, counted into `build/mnemonics.txt`) finds
**205 distinct instructions**. Compared with Downhill Revived's recompiler
(`port/tools/recomp.py`, its finding 018) and the runtime it calls for VU0 and MMI instructions
(`port/runtime/ps2asm.c`, 80 operations, VU0 macro mode with broadcast, dest masks, ACC, Q and I).

## Already covered

All ordinary MIPS integer, load/store (including `lq`/`sq`, `ldl`/`ldr`/`sdl`/`sdr`), branch and
branch-likely, FPU (including `madd.s`, `mula.s`, `adda.s`, `rsqrt.s`), the EE's second pipeline
(`mult1`, `div1`, `mflo1`), `lqc2`/`sqc2`, `vcallms`, and the VU0 macro arithmetic the game uses
(`vadd`, `vsub`, `vmul`, `vmadd`, their ACC, broadcast, Q and I forms, `vopmula`/`vopmsub`,
`vrsqrt`, `vwaitq`, `vmove`, `vmr32`, `vmax`, `vmini`).

## Missing (to add, small and mechanical)

| Instruction | Uses | Note |
|---|---|---|
| `paddub` | 8,546 | Almost all `paddub $d, $s, $zero`: CodeWarrior's 128-bit register move. Emit a copy for that form, the real saturating byte add otherwise. |
| `dsll`, `dsll32`, `dsrl`, `dsrl32`, `dsra`, `dsra32` | 2,223 | 64-bit shifts; Downhill's SN-built code never used them. One C line each. |
| `syscall` | 142 | Only inside the 137 kernel stubs (finding 004): each stub becomes a call into the HLE kernel, as Downhill's port does for its SDK. |
| `psrlh`, `psrah`, `psllh` | 62 | halfword shifts |
| `qfsrv` + `mtsab` | 42 + 32 | the funnel shift pair (likely memcpy/unaligned copies in the runtime) |
| `pextlb`, `pextub` | 54 | byte interleaves |
| `plzcw` | 13 | leading-sign count |
| `por`, `not`, `neg` | 27 | `not`/`neg` are assembler aliases (`nor`, `sub` from `$zero`) the parser must accept |
| `vftoi0` | 1 | VU0 float to int |
| `pref` | 3 | a no-op on the PC |

## Bigger differences than instructions

- **Downhill recompiled about 175 functions, bridged to decompiled C by signature** (taken from
  the C callers' declarations). Here all 2,308 functions start as recompiled code, so calls stay
  register to register (`rc_` to `rc_`) and signatures matter only where HLE takes over (the SDK
  region). This is simpler than Downhill's bridge, but the whole program runs on the emulated
  register file: speed will need the register caching Downhill already does
  (`cache_registers`) and probably more.
- **Indirect calls and jumps**: 154 `jalr` and the `jr` jump tables need a lookup from a guest
  address to a recompiled function, for every function, not only the data-referenced ones.
- **CodeWarrior saves and restores registers with `sq`/`lq`**, so the upper 64 bits of GPRs are
  live across calls: the register file must keep all 128 bits (Downhill's `ps2.gpr` does).
