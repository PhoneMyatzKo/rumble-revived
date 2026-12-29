# 002: The function map

Status: current
Date: 2026-12-23

`python -m splat split config/splat.yaml` writes one `.s` per function to
`asm/nonmatchings/text/`; `tools/function_map.py` reads them and the ELF and writes
`build/function_map.csv`: address, name, size, `$ra` save style, the syscall a stub wraps, calls
in and out, and up to four strings each function references (`lui`/`addiu` pairs).

## Counts

2,308 functions, 883,616 bytes of code. `$ra` saved with `sq` 1,065 (CodeWarrior), `sd` 321
(Sony's ee-gcc), not saved (leaf) 922.

| Region | Functions | Bytes | Built by |
|---|---|---|---|
| 0x100000-0x1201F0 | 668 | 131,472 | Sony SDK and C library, ee-gcc (`sd $ra` runs from 0x1000C0 to 0x1201A8) |
| 0x1201F0-0x1D7BB4 | 1,640 | 752,144 | the game, CodeWarrior (`sq $ra` from 0x1201F0 to 0x1D7B50) |

The game region is what a port has to carry; the SDK region is what HLE replaces.

## The SDK region, by its strings and syscalls

| Around | Library | Evidence |
|---|---|---|
| 0x100248-0x101270 | libgraph / GS sync | `sceGsDefDispEnv`, `sceGsExecStoreImage`, `<D1_CHCR=` dump |
| 0x101F40-0x1088F0 | Sony's MPEG-2 decoder for the IPU (plays the `.FLM` movies) | `invalid motion_type`, `slice_start_code`, `CSC handler error`, `[MPEG ERROR]` |
| 0x108F80-0x109800 | libkernl syscall stubs | 141 stubs, named by syscall number (`addiu $v1, N; syscall`) in the CSV |
| 0x10A160-0x10A748 | libkernl internals, TTY | `## internel error in libkernl.a!`, `TTY: ...` |
| 0x10E410-0x10E8A0 | libpad | `libpad: Module version mismatch`, `rom0:UDNL` |
| 0x10FA18-0x1124D0 | libcdvd (including streaming `sceCdSt*`) | `Libcdvd bind err ...`, `sceCdStRead call ...` |
| 0x112630 | libmc | `libmc: too old release of mcserv.irx` |
| 0x116130-0x11B4C8 | C library: math and printf | `acosf`, `asinf`, `fmodf`, `logf`, `bug in vfprintf: bad base` |

Syscall numbers follow ps2sdk's `kernel.h`; numbers without a well-known name are left as
`syscall_NN`. Names are not yet in `config/symbol_addrs.txt`; adding them is the next step.

## The game region, first landmarks

| Function | What its strings say |
|---|---|
| `func_00121490`, `func_00168090` | load `FE2.TRK` (the front end) |
| `func_001221A0`, `func_001223A0` | build `\NAME;1` disc paths |
| `func_00125F30` | loads `GLBLDATA.PS2` |
| `func_00183750`, `func_0019B7D0` | movies: `EAGAMES.FLM`, `INTRO.FLM`, `CREDITS.FLM` |
| `func_00189570`, `func_00189610` | location files: `\DATA\%sLOC%s\`, `%s%s%s%ld.LSC` |
| `func_0018C050`-`func_0018CEC0` | memory card saves: `BASLUS-20174RUMRAC`, `icon.sys` |
| `func_001A7770`, `func_001A78D0` | IOP module loading: `cdrom0:\MODULES\IOPRP213.IMG`, `SIO2MAN.IRX` ... |
| `func_001AB4A0` | loads `AUDIO.IRX` |
| `func_001A7930`, `func_001A79B0` | SIF command handler registration and "set IOP sreg" (finding 003) |
| `func_001B6100` | the EE side of the audio mailbox handshake (finding 003) |

Only 39 game functions reference a string: names will come mostly from call shapes and data.
