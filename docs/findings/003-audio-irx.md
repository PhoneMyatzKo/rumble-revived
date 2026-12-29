# 003: AUDIO.IRX, EA's sound driver, and its protocol

Status: in progress (transport and opcode table mapped; parameter layouts open)
Date: 2026-12-23

## What it is

`\MODULES\AUDIO.IRX`, 91,704 bytes, an IOP module (ELF type 0xFF80) with relocations; the only
string of its own is `UAudIOP:Fixup Fix`. Text 0xEF40, data 0x1470, bss 0x6800, entry 0x8CF0,
`$gp` 0x183A0. `tools/irx_survey.py` lists its imports:

- **libsd** (LIBSD.IRX on the disc): sceSdInit, Set/GetParam (26 call sites), Set/GetSwitch,
  Set/GetAddr, SetCoreAttr, ProcBatchEx, VoiceTrans, SetTransCallback, SetIRQCallback,
  SetEffectAttr. It drives the SPU2 itself: a replacement is a mixer like Downhill Revived's
  `port/hle/sound.c` for 989snd (its finding 022), but for EA's driver.
- **sifcmd**: InitCmd, SetCmdBuffer, AddCmdHandler, SendCmd and isceSifSendCmd, GetSreg.
  **No RPC** (no RegisterRpc, BindRpc or CallRpc): unlike 989snd, the game and the driver talk
  through SIF commands and shared memory.
- thbase (one thread), vblank (a VBlank handler), intrman, sysmem, loadcore, sifman, stdio,
  sysclib.

## The transport (IOP 0xE2F0, EE `func_001B6100`: the same code built for both CPUs)

1. The module's start (0x8DAC) initializes, then calls 0xE2F0(0x100000, 0x8F38): register the
   handler at 0x8F38 for SIF command 0 (`sceSifAddCmdHandler(0, ...)`, through 0xE118) and
   allocate a 64-byte-aligned buffer.
2. It publishes the buffer's address to the EE in software register 0x1E and a ready value in
   0x1F, by system command 0x80000001 (set sreg) with a 0x18-byte packet (0xE1C4).
3. It polls register 0x1F until the other side answers, then reads 0x1E for the other side's
   buffer. The EE's `func_001B6100` does the same: `func_001A79B0` (set the IOP's sreg),
   `func_0010B630` (sceSifGetSreg), `func_001A7930` (add a command handler).
4. Messages are 64-byte slots (IOP table at 0x13EB0, `slot = index * 0x40`); byte +0x1C is the
   slot state (2 and 3 seen), +0x1D a kind (5 sets a flag at 0x12810), +0x1E the slot index.
   Both directions send SIF command 0 with a 0x40-byte payload (0xE238).

## The command stream

The worker (around 0x8500) walks a batch of byte-coded commands: `opcode = byte[0]`, valid
1..0x21, through the table at 0xEFE0 (`.rodata`), parameters packed after the opcode (`$s0` =
command + 1, so reads are unaligned). `tools/audio_opcodes.py` lists each handler:

| Opcodes | Handler | Parameter bytes read in the handler |
|---|---|---|
| 01, 02, 04, 05, 09, 0B, 0E, 0F, 10, 11, 18, 19, 1C, 1E, 20 | one call each | none in the handler (the callee reads the stream or takes none) |
| 03 | 0x8598 -> 0x9C7C | +2 (2), +20 (4), +24 (4) |
| 0A | 0x86B8 | +1 (1), +2 (1) |
| 13 | 0x87A0 -> 0x9994 | +1 (1), +2 (2), +4 (4) |
| 14, 15, 16 | 0x87BC / 0x87D4 / 0x87EC | +4 (4), +8 (4) |
| 17 | 0x8814 -> 0x79BC | +4 (4) |
| 1A | 0x85C4 -> 0x9CB0 | +2 (2), +16 (4) |
| 1B, 1F | 0x8848 / 0x875C | +1 (1) |
| 1D | 0x85DC -> 0x88F4 | +4, +8 (2), +12 (2), +16, +20, +24 |
| 21 | 0x8610 | +1 (1), +2 (2), +4 (1) |
| 06, 07, 08, 0C, 0D, 12 | the default (0x8854, the loop's end) | unused |

27 opcodes are live. Their meaning (play, stop, volume, pitch, stream, bank load ...) comes next:
from the libsd calls each callee makes and from the EE functions that write each opcode.

## Open

- The EE side's command writers: find the code that stores each opcode byte into the batch.
- Each opcode's parameter layout and meaning; the sample and bank formats in `.AV`/`.AV2`
  (vgmstream knows several EA formats; check it before reversing).
- Streams: whether music streams from disc through the IOP (libcdvd's `sceCdSt*` on the EE side
  is linked, finding 002).
