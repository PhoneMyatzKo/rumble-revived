# 001: The executable, its layout and compiler

Status: current
Date: 2026-12-23

## The disc

USA release, `SYSTEM.CNF`: `BOOT2 = cdrom0:\SLUS_201.74;1`, `VER = 1.00`, `VMODE = NTSC`. A CD
(MODE2/2352, one track), 71 files, about 520 MB. `SLUS_201.74` SHA-1
`877be26612f103fb7b9a42ec9329753c3f23921b`. IOP modules in `\MODULES\`: `IOPRP213.IMG` (the IOP
replacement image), SIO2MAN, PADMAN, MCMAN, MCSERV, LIBSD, USBD, USBKEYBD, and AUDIO (EA's sound
driver, finding 003). Game data in `\DATA\` (`.TRK` tracks, `.AV`/`.AV2` per location, `.LSC`,
`.FLM` movies) and `\GLBLDATA.PS2`.

## The executable

- ELF, entry 0x100008, **stripped**: `.symtab`/`.strtab` empty, section headers reduced to one
  unnamed 0xEEF80-byte section, no debug sections, about 1,000 strings in all.
- One PT_LOAD: file offset 0x100, vaddr 0x100000, filesz 0xEEF80, memsz 0x14B000. A second
  16-byte PT_LOAD at 0x24B000.
- crt0 at 0x100008 clears 0x1EEF80-0x24B010 (bss), sets `$gp` = **0x1F16F0**, calls SetupThread
  (syscall 0x3C) and SetupHeap (0x3D), then `func_00109620` (FlushCache) and the game's main.

| Range | What | How it was found |
|---|---|---|
| 0x100000-0x1D7BB4 | code | last `jr $ra` at 0x1D7BA0, a `j` stub at 0x1D7BB0 |
| 0x1D7C00-0x1DB700 | VU microcode in DMA/VIF packets | starts with a DMA tag (0x700000B2) and VIF `MPG` (0x4A000000); VU NOP pairs throughout |
| 0x1DBED0-0x1EEF80 | data, rodata, small data (not separated) | splat reports a jump table at 0x1E5BB0, so rodata starts at or before it |
| 0x1EEF80-0x24B000 | bss | crt0's clear loop |

`config/splat.yaml` encodes this.

## The compiler

`.comment` holds `MW MIPS C Compiler (2.4.1.01)` and `PlayStation2`: **Metrowerks CodeWarrior
for PS2**. Not SN ProDG as in Downhill Domination.

- Game functions save registers with `sq` (128-bit), including `$ra`, and copy registers with
  `paddub $d, $s, $zero` (a 128-bit move): most of the 9,500 MMI instructions are these.
- The Sony SDK libraries linked in were built by Sony with ee-gcc and save `$ra` with `sd`
  (finding 002 uses this to split the regions).
- Library versions from their tags: libgraph 2.1.0.0, libipu 2.1.0.0, libkernl, libpad, libcdvd
  and libmc 2.1.3.0.

## Why recompilation first, not a matching decomp

A byte-matching decompilation needs the exact compiler. decomp.me's collection
(github.com/decompme/compilers, `values.yaml`, checked 2026-12-23) has `mwcps2-2.3-991202`,
`mwcps2-2.3.3-000906`, `mwcps2-2.4-001213` and the 3.0 line, but no 2.4.1.x. The 2.4 build
(December 2000) is the nearest and may match some or all of the code; untested. With no
symbols either, the project recompiles the executable to C first (Downhill Revived's
`port/tools/recomp.py` approach, its finding 018) and decompiles where a change needs it.
Trying `mwcps2-2.4-001213` on a few small game functions is an open task.
