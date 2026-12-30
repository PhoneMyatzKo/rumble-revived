# State

What is true now and what comes next. Details are in the findings named.

## Done

- **Milestone 1, the survey (2026-12-23).** Disc read and the executable checked
  (`tools/extract_disc.py`, finding 001); layout and compiler (Metrowerks CodeWarrior 2.4.1.01,
  stripped; finding 001); every function split and mapped, 2,308 functions, 1,640 of them the
  game's (finding 002); EA's sound driver, a mailbox over SIF commands with 33 byte-coded opcodes
  (finding 003).
- **Names and sections (2026-12-24).** 154 functions named with evidence (finding 004).
- **Recompiler (2026-12-24).** All 2,308 functions translate to C and compile with no errors;
  the recompiled crt0 boots to libkernl's SIF setup and waits for the IOP (findings 005, 006).
  One command: `python tools/build_probe.py --run`.

- **SIF/IOP HLE, first pass (2026-12-24; finding 007 still to write).** Native SIF RPC and
  commands (`runtime/hle_sif.c`), a silent AUDIO.IRX mailbox (`hle_audio.c`), padman
  (`hle_pad.c`, adapted from Downhill Revived), an empty memory card (`hle_mc.c`) and the cdvd
  servers reading the user's .bin/.iso from `RR_DISC` (`hle_cdvd.c`, adapted from Downhill
  Revived; this libcdvd's sceCdlFILE is 32 bytes). The probe fakes a VBLANK clock, GS CSR,
  instant DMA, DMAC/INTC handlers, semaphores (they return the id) and alarms. The game boots
  through its first screen (a pad press leaves it), sends sound batches, runs VU0 programs and
  reads its first file from the disc (`\DATA\OPENING\MC_STATE.LSC`).
  Probe tools: `RR_AUTOPAD=1`, `RR_PEEK=addr,...`, `build_probe.py --trace` with
  `RR_TRACE_FIELD=N|new`. Known: `D_001F21E4` is the game phase (1 loading, 4 race, 13 results).

- **EE kernel, first pass (2026-12-29; in progress, finding 007).** `runtime/kernel.c`, adapted
  from Downhill Revived's `port/hle/kernel.c`: guest threads are Windows fibers with a priority
  scheduler, real semaphores, sleep/wakeup, alarms, INTC/DMAC handlers, on a virtual clock (time
  jumps to the next VBLANK or alarm when the game only waits). RPC end functions run as
  interrupts. Needed because libcdvd's callback thread clears the read-busy flag (sceCdSync
  waited forever without it). The game now goes on past its first read to `\DATA\FEND\FE2.TRK`
  and the EA logo movie `\DATA\OPENING\EAGAMES.FLM`.
  An interrupt that readies a thread of higher priority switches to it on its way out (the CD
  callback thread, priority 0, over the main thread, priority 1, spinning on the read).
  Probe: `RR_FIELDS=N` (default 3600), `RR_KLOG=1` (thread switches), a watchdog that stops a
  run with no field for 15 s and prints the registers (`RR_WATCH_DUMP=1`: the object at $s4).

- **Movies skipped (2026-12-29).** The game plays its .FLM movies with Sony's libmpeg on the
  IPU; `hle_movie.c` answers `sceMpegIsEnd` with 1, so each movie ends at once. With that the
  boot goes EA logo, `SPLASH1.LSC`, `INTRO.FLM`, then the front end `\DATA\FEND\FE.LSC`
  (about 1,250 fields). Real playback later: EA's MPG2 chunks through libmpeg2, as Downhill
  Revived's `port/hle/movie.c` (finding 055).

- **VU micro mode and the VIFs (2026-12-30; finding 008).** VU memory, a VU micro interpreter
  (`runtime/vu.c`), VIF0/VIF1 DMA and VIF codes (`runtime/vif.c`), `vcallms` runs VU0. The
  front-end freeze is gone; the game loads `GLBLDATA.PS2` and a track (`LOCSE\SE1.TRK`) and is
  **racing** (phase 4) from about field 1,500; 9,000 fields run with no hang. Open: a VIF1
  stream desync in one ref tag (finding 008, Surprises); VU1 is loaded but not run.

## Current blocker

- None in the game logic so far. Next is the picture: VU1 and the GS (below).

## Blocked

- **Compiler check.** The CodeWarrior builds need a FLEXlm licence (finding 004); not worked
  around. The plan does not depend on it.

## Next

1. **SIF and IOP HLE.** Answer the EE as the IOP would: SIF system commands (change SADDR, init
   RPC, set sreg), RPC bind and call, then the modules the game loads from `cdrom0:\MODULES\`:
   LOADFILE, libcdvd's RPCs reading the disc image, padman, mcserv, AUDIO.IRX's mailbox
   (finding 003). Model: Downhill Revived's `port/hle/`.
2. **VU1 and a GS packet sink**: run VU1 on VIF1's MSCAL, collect XGKICK / DIRECT / GIF
   packets, dump a first frame. Write finding 007 (HLE, kernel, movies skipped).
3. **GS output.** VIF/GIF packets to a renderer; first a frame dump, then Downhill Revived's
   GS renderer.
4. **Core build.** The recompiled C in a wasm32 module and wasm2c, as Downhill Revived does,
   needs clang (not installed; only GCC is).
5. **Sound** (finding 003) and **movies** (`.FLM`, MPEG-2 into libmpeg2).
6. **More SDK names**, by signature against Sony's libraries of the same versions.
