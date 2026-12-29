# 004: First names, the small data section, the compiler check

Status: current (the compiler check is blocked, see below)
Date: 2026-12-24

## Names

`tools/gen_symbols.py` writes `config/symbol_addrs.txt` (splat reads it; re-run splat after):

- **137 syscall stubs**, found by their exact shape (`addiu $v1, $zero, N; syscall; jr $ra;
  nop`, 16 bytes) in 0x108F80-0x109800 and named from the number by ps2sdk's `kernel.h`.
  Negative numbers are the interrupt-context `i` variants. Libkernl has two stubs each for 0x10
  and 0x12; the second is `AddIntcHandler2` / `AddDmacHandler2`. Numbers without a well-known
  name stay `syscall_NN` (`syscall_iNN` for negative ones).
- **17 SDK functions** from `config/names.txt`, each with its evidence: a string that names the
  function, or a message the library prints only from that function: sceGsExecStoreImage;
  libcdvd's sceCdSearchFile, sceCdReadChain, sceCdRead, sceCdInit, sceCdDiskReady,
  sceCdReadClock, sceCdStRead, sceCdStPause, sceCdStResume, sceCdStStat; scePadPortOpen;
  sceMcInit; acosf, asinf, fmodf, logf.

Left unnamed on purpose: functions whose strings fit more than one library function (libpad's
version check, libcdvd's `N cmd wait`, `status called`, `PowerOffCB`), `vfprintf`'s exact
variant, and the MPEG decoder's internals. A signature match against Sony's libraries of the
same versions (libgraph 2.1.0.0, libkernl 2.1.3.0 ...) would name the rest of the SDK region.

## The small data section

The lowest `$gp`-relative access is `$gp - 0x7FF0` = 0x1E9700, the usual `_gp = .sdata + 0x7FF0`:
`.sdata` starts at 0x1E9700 (file offset 0xE9800), now its own splat subsegment. 474 distinct
`$gp`-relative addresses lie in 0x1E9700-0x1EEF30 and 607 in the bss area, up to 0x1F5B90.

There is no clean `.sbss`/`.bss` line: the code also reaches addresses inside the `$gp` window
absolutely (`lui`/`addiu`, from 0x1EFA4E on), so the bss stays one subsegment.

## The compiler check: blocked on the licence

`tools/fetch_compilers.py` downloads `mwcps2-2.4-001213` ("Version 2.4 (Engineering Build 0017)",
runtime built Dec 13 2000) and `mwcps2-2.3.3-000906` from decomp.me's collection. Both run on
Windows 11, but compiling stops at the FLEXlm licence check:

    License check failed: Cannot find license file
    Feature: Win32_Plugins_MIPS_PS2 ... FLEXlm error: -1,359

The project does not work around licence checks. Ways to run the check legitimately:

- decomp.me, which hosts these compilers: paste one small function's asm and a C guess per
  scratch (the person doing it decides to send that asm to decomp.me);
- a licence file from a CodeWarrior for PS2 licence someone holds, named by `LM_LICENSE_FILE`.

Until then the plan does not depend on it: recompilation first (finding 005).
