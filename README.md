# Rumble Revived

Research toward a native PC port of *Rumble Racing* (PlayStation 2, EA Redwood Shores /
EA Sports BIG, 2001), USA release `SLUS_201.74`.

The plan follows [Downhill Revived](https://github.com/skuza-oss/downhill-revived) but starts from
recompilation instead of a matching decompilation (finding 001 says why): recompile the whole
executable to C, run it on HLE of the PS2 system and a GS renderer, and decompile to readable C
only the functions a change needs.

## Status

The survey, the first names and the recompiler are done: the whole game translates to C, compiles, and boots to its first call to the IOP.

| What | Result | Finding |
|---|---|---|
| Executable layout | One load segment; code 0x100000-0x1D7BB4, VU microcode packets 0x1D7C00-0x1DB700, data to 0x1EEF80, bss to 0x24B000; `$gp` 0x1F16F0 | [001](docs/findings/001-executable-layout.md) |
| Compiler | Metrowerks CodeWarrior, "MW MIPS C Compiler (2.4.1.01)"; the Sony SDK inside was built with ee-gcc | [001](docs/findings/001-executable-layout.md) |
| Function map | 2,308 functions: 668 SDK and C library (131 KB), 1,640 game (752 KB); 141 syscall stubs named | [002](docs/findings/002-function-map.md) |
| Names | 154 functions named with evidence; `.sdata` split; the compiler check is blocked on a licence | [004](docs/findings/004-names-and-sections.md) |
| Recompiler gap | 205 instructions; Downhill's recompiler lacks `paddub` moves, 64-bit shifts, a dozen MMI ops | [005](docs/findings/005-recompiler-gap.md) |
| Recompiler | All 2,308 functions to C (190,764 instructions), compiled with no errors; the recompiled startup runs to the SIF setup | [006](docs/findings/006-recompiler.md) |
| Sound | `AUDIO.IRX` (EA "UAudIOP") on libsd, a mailbox over SIF commands (not RPC), 33 byte-coded opcodes, 27 used | [003](docs/findings/003-audio-irx.md) |

Next: [docs/STATE.md](docs/STATE.md).

## Setup

You need your own disc image of the USA release (`.bin`/`.cue` or `.iso`) and Python 3.12.

    python -m venv .venv
    .venv/Scripts/python -m pip install -r requirements.txt      (Linux/macOS: .venv/bin/python)
    .venv/Scripts/python tools/extract_disc.py "path/to/Rumble Racing (USA).bin"
    .venv/Scripts/python tools/gen_symbols.py                   # config/symbol_addrs.txt
    .venv/Scripts/python -m splat split config/splat.yaml
    .venv/Scripts/python tools/function_map.py                  # build/function_map.csv
    .venv/Scripts/python tools/irx_survey.py disc/AUDIO.IRX
    .venv/Scripts/python tools/audio_opcodes.py disc/AUDIO.IRX
    .venv/Scripts/python tools/build_probe.py --run             # recompile, build, boot (needs gcc)

## Legal

A fan project, not made, endorsed or supported by Electronic Arts or anyone who holds rights to
the game. This repository contains no game data: no disc image, executable, IOP modules,
generated assembly or assets. Everything is read from your own disc image into the git-ignored
`disc/`, `asm/` and `build/` folders.

[GPL-3.0-or-later](LICENSE), so that code from Downhill Revived (GPL-3.0-or-later) can be used
here with its notices kept.
