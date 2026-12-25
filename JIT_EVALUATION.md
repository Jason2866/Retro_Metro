# Is a JIT worth it for the other emulator cores?

The GBA core translates guest code to RISC-V
([GBA_PERFORMANCE.md](GBA_PERFORMANCE.md)). This page looks at whether the other
cores should get the same.

**Recommendation: no.** Of the cores measured, only the Genesis / Mega Drive (md)
and the Super Nintendo (snes) clearly fall short of 60 shown frames per second,
and there drawing is what takes the time, not the guest CPU. Do this instead, in
this order:

1. Build the snes and md cores with `-mno-save-restore` (done). Measured gain when
   every frame is drawn: 3–5 % on snes, 2–6 % on md.
2. Draw md on the other CPU core (done). Measured gain when every frame is drawn:
   6–8 ms, see [Drawing md on core 0](#drawing-md-on-core-0).
3. Make the SNES sprite sort (`S9xSetupOBJ`) cheaper (done), and move its lists out
   of the slow LP SRAM (done). Measured gain when every frame is drawn: 0.5–12 ms, see
   [The SNES sprite sort](#the-snes-sprite-sort).
4. Draw snes on the other CPU core (prototype works). Measured gain: 3–6 ms per drawn
   frame, see [Drawing snes on core 0](#drawing-snes-on-core-0).

Steps 1 to 3 are in the firmware. Step 4 has not been tried. The results below
are from before step 1, unless they say otherwise.

## How it was measured

Firmware v0.3.0 (0262257), ESP32-P4 Function EV Board, chip rev v1.0, 360 MHz,
PSRAM at 200 MHz, 256 KB L2 cache, 2026-12-24.

- **Frame times.** Each game ran on the game task (core 1, priority 5) without
  the game loop: 1500 frames with scripted random buttons to get into the game,
  then 600 measured frames. For snes, md and arcade a random half of those frames
  was drawn and the other half skipped (`skip_video`), so both times come from
  the same scene. Times include producing the sound, but not presenting the
  picture.
- **Shares.** A sampling profiler (every 97 µs) over the next 300 frames, all
  drawn. Samples were assigned to CPU, graphics or sound by source file.
- **Real game loop.** Four games each of snes and md, 10 seconds each, with
  presenting and catch-up as in normal play.

Limits:

- Few games per system, and some were in menus or on nearly still screens
  (Axelay, Gunstar Heroes, Thunder Force II). Heavier scenes surely exist.
- The card had no PC Engine, Master System or Game Gear games, so those cores
  were not measured.
- The benchmark code was temporary and is not in the repository.

## Results

A frame lasts 16.5 to 17.4 ms, depending on the system.

| core (games) | ms/frame, drawn | ms/frame, skipped | main CPU | graphics | sound and sound CPU |
| --- | --- | --- | --- | --- | --- |
| snes (7) | 16.1–37.2 | 5.3–8.8 | 9–19 % | 43–67 % | 4–15 % |
| md (5) | 13.1–21.4 | 7.7–11.1 | 15–22 % | 38–49 % | 27–36 %, of it Z80 9–16 % |
| arcade (6) | 6.4–15.9 | 5.7–15.0 | 20–31 % | 22–38 % | 1–11 % |
| a2600 (4) | 7.2–10.2 | no skipping | 27–38 % | 43–53 % | under 1 % |
| nes (3) | 6.3–6.9 | no skipping | 26–28 % | 63–65 % | 3–8 % |
| gb (3) | 3.2–5.0 | no skipping | 21–43 % | 40–60 % | 5–7 % |
| pce | not measured | | | | |
| sms, Game Gear | not measured | | | | |

The shares don't add up to 100 %: `memcpy`, the compiler's register save/restore
helpers, bus code and samples that couldn't be assigned are left out. For arcade,
"main CPU" is all emulated CPUs together.

For pce there are only old figures from the former DEVNOTES (11.6 and 16.2 ms per
frame, with two older toolchains). They don't compare with the ones here.

### In the real game loop

| game | emulated frames/s | shown frames/s |
| --- | --- | --- |
| Super Mario World (snes) | 60.1 | 41.2 |
| Super Mario Kart (snes) | 59.9 | 30.2 |
| Street Fighter II (snes) | 60.0 | 48.6 |
| Kirby Super Star (snes, SA-1) | 57.4 | 33.7 |
| Sonic & Knuckles + Sonic (md) | 59.8 | 21.3 |
| Space Invaders '91 (md) | 60.0 | 52.9 |
| Micro Machines 2 (md) | 59.9 | 25.9 |
| Thunder Force II (md) | 59.9 | 23.7 |

So these games run at the right speed, except for small drops in Kirby, but show
only part of their frames. That is what is left to improve.

nes, gb and a2600 have time to spare. Donkey Kong (15.9 of 16.5 ms) and
BurgerTime (15.7 of 17.4 ms) are close to the limit. The arcade games were not
run in the real game loop.

## What a JIT would gain

Assuming the main CPU's emulation gets 2.5 times as fast. That factor is a guess,
not a measurement.

| game | now, drawn | main CPU | with a JIT |
| --- | --- | --- | --- |
| Super Mario Kart (snes) | 37.2 ms | 13 % | about 34 ms |
| Street Fighter II (snes) | 26.3 ms | 14 % | about 24 ms |
| Micro Machines 2 (md) | 21.4 ms | 22 % | about 18.6 ms |
| Sonic & Knuckles + Sonic (md) | 18.7 ms | 18 % | about 16.7 ms |

None of these gets clearly below the frame time, before presenting is even
counted. Even an infinitely fast 65816 would leave Super Mario Kart above 32 ms.

## Options by benefit and effort

Only the first three rows are measured. The other gains are upper limits taken from the
profile, for the game core's time per drawn frame.

| # | option | gain | effort | do it? |
| --- | --- | --- | --- | --- |
| 1 | `-mno-save-restore` for snes and md | **measured**, see below | a few lines of CMake | **done** |
| 2 | md: draw on core 0 | **measured**: 4–6 ms, see below | medium | **done** |
| 3 | snes: cheaper sprite sort (`S9xSetupOBJ`) | **measured**: 0.5–12 ms, see below | low | **done** |
| 4 | snes: draw on core 0 | **measured**: 3–6 ms, see below; up to 7 frames per second more [without the wait](#showing-the-picture-one-frame-later) | high | **works**, switchable |
| 5 | arcade: don't draw skipped frames | up to about a third of a skipped frame | low to medium | if needed |
| 6 | md: YM2612 on core 0 | up to about 3 ms | medium | look at it later |
| 7 | JIT for the 68000 | about 2–3 ms | very high | no; measure again after 1, 2 and 6 |
| 8 | JIT for the 65816 | about 1.5–3 ms | very high | no |
| 9 | JIT for the Z80, 6502, SM83 or HuC6280 | not needed where measured | high | no |

Notes:

- **4:** the time doesn't disappear, it moves to core 0. The renderer needs its own
  copy of video memory and registers, or a queue of changes, as md has. Core 0 has the
  time for it, see [Room for snes drawing on core 0](#room-for-snes-drawing-on-core-0).
- **3:** the sort goes through all 128 sprites, and games that change sprites
  during the picture trigger it several times per drawn frame.
- **5:** skipped arcade frames take only about 1 ms less than drawn ones, because
  the machines render their lines anyway.
- **6:** the emulated CPUs read the chip's timers and status, so those have to
  stay exact on their side.

### `-mno-save-restore`, measured

The firmware is built with `-msave-restore`, which saves space but calls a helper
at the start and end of many functions. The GBA, snes and md cores turn it off in
[RetroMetro/CMakeLists.txt](RetroMetro/CMakeLists.txt). For snes and md that takes
4.5 KB more flash and no internal RAM. Same games and same buttons, ms per frame:

| game | drawn: before → after | skipped: before → after |
| --- | --- | --- |
| Super Mario World (snes) | 19.42 → 18.57 | 5.34 → 4.51 |
| Super Mario Kart (snes) | 37.16 → 35.92 | 8.84 → 7.70 |
| Street Fighter II (snes) | 26.29 → 25.31 | 6.60 → 5.81 |
| Kirby Super Star (snes, SA-1) | 16.08 → 15.21 | 5.84 → 5.05 |
| Sonic & Knuckles + Sonic (md) | 18.70 → 18.13 | 9.90 → 9.40 |
| Space Invaders '91 (md) | 18.19 → 17.69 | 9.78 → 9.37 |
| Micro Machines 2 (md) | 21.43 → 20.85 | 11.05 → 10.57 |
| Thunder Force II (md) | 16.71 → 15.70 | 9.28 → 8.29 |

After the same 2400 frames the last picture (reduced to 64 x 48) was the same with
and without the flag in all eight games. Micro Machines 2 needs care when comparing, see
[Found along the way](#found-along-the-way).

In the real game loop six of the eight games showed more frames per second, by 0.2 to 5.5.
Street Fighter II (48.6 → 38.3) and Kirby (33.7 → 30.8) showed fewer. That was one
run of 10 seconds each, in which the buttons follow the clock and not the frames,
so the scenes differ. It neither proves nor rules out a gain there.

The helpers also take 4–8 % of the samples in gb, 4–6 % in a2600 and 3–7 % in
arcade. The flag was not tried there. nes and gb have their CPU loop in internal
RAM, where less than 1 KB is left (see
[Constraints](GBA_PERFORMANCE.md#constraints)), so larger code may not fit.

## Drawing md on core 0

[rm_md_render.c](src/machines/md/rm_md_render.c) queues what changed in the video
memory and registers before each line, and a task on core 0 draws from its own
copies. Both cores then convert the lines to RGB565, so the picture is shown without
an extra frame of delay.

Time on core 1 per frame, without the game loop, every frame drawn:

| game | before | drawing on core 0 | and converting on both cores |
| --- | --- | --- | --- |
| Sonic & Knuckles | 18.3 ms | 13.6 ms | 12.4 ms |
| Space Invaders '91 | 17.9 ms | 13.6 ms | 12.0 ms |
| Thunder Force II | 15.9 ms | 11.1 ms | 9.5 ms |
| Micro Machines 2 | 17.2 ms | 11.0 ms | 9.3 ms |

Skipped frames take about 0.1 ms longer. All four games end in
the same picture.

Frames shown per second in the real game loop, one run of 10 seconds each, core 1
still converting alone:

| game | before | after |
| --- | --- | --- |
| Sonic & Knuckles | 26.2 | 59.9 |
| Space Invaders '91 | 52.8 | 52.9 |
| Thunder Force II | 27.1 | 42.5 |
| Micro Machines 2 | 27.1 | 41.9 |

- **What still limits it: heavier scenes, not presenting.** In the game loop a drawn
  frame takes 14.7–15.7 ms on core 1 in the last three games. The first table
  measures easier scenes. With the same scenes and buttons, Micro Machines 2
  executes the same number of instructions with and without the game loop
  (3.2 million per drawn frame, frames 600–1499), and takes 15.8 ms with it and
  15.2 ms without. Switching presenting and sound off in the running game saved less
  than 0.2 ms.
- **Presenting itself is cheap for core 1.** It costs 0.7–1.4 ms per frame in a fixed
  scene, most of it for copying the frame to the staging buffer. Scaling with the PPA
  adds up to 0.4 ms, and the cache syncs of the frame buffer cost nothing measurable.
- **The budget in the game loop** (Micro Machines 2, before the next two changes, 16.7 ms available): 15.7 ms for
  the drawn frame, about 1.3 ms for everything else in the step (sound, copying the
  frame, input), and 0.9 ms for the one-tick sleep after every step. That is 18 ms, so
  the loop falls behind and skips drawing some frames. Calculated from these
  figures, 42 frames per second can be shown, as measured. About 1.3 ms per frame are missing for 60.
- **No sleep when the loop is late** (done, for all cores). `game_task` slept one tick
  after every step, which also gave the launcher task on the same core its turn to read
  the buttons. When the next frame is already due, it now waits only until the buttons
  have been read, 0.15 ms on average instead of 0.9 ms. Frames shown per second, both
  ways alternating every 2 seconds in one run, 10 seconds each:

  | game | sleep | no sleep when late |
  | --- | --- | --- |
  | Sonic & Knuckles (md) | 50.1 | 56.6 |
  | Space Invaders '91 (md) | 54.2 | 57.8 |
  | Thunder Force II (md) | 43.2 | 47.5 |
  | Micro Machines 2 (md) | 42.8 | 45.3 |
  | Street Fighter II - The World Warrior (snes) | 48.3 | 50.9 |
  | Super Mario World (snes) | 44.7 | 43.4 |

  The scenes in the two columns are not the same, so differences of a frame or two
  mean little.
- **Priority.** The drawing task runs below the presenter. Above it, Sonic showed
  37 frames per second instead of 50 (one run each).
- **Converting to RGB565 on both cores** (done). The loop on core 1 took 2.5 ms per
  frame, about 0.9 ms of it for writing 140 KB to PSRAM. Each core now takes the next
  line that nobody has. Core 0 starts right after the last line, during the vertical
  blank, and is often done before core 1 reaches the end of its frame. The loop itself
  converts 8 pixels at a time with two tables for the left and the right pixel of a
  pair. If the palette changes after the last line, the picture is converted again.
  All three ways alternating every 2 seconds in one run, 8 seconds each:

  | game | time on core 1: before | new loop, core 1 only | both cores | shown: before | new loop, core 1 only | both cores |
  | --- | --- | --- | --- | --- | --- | --- |
  | Sonic & Knuckles | 2.52 ms | 2.14 ms | 0.78 ms | 55.0 | 59.5 | 57.6 |
  | Space Invaders '91 | 2.45 ms | 2.06 ms | 0.02 ms | 57.5 | 59.8 | 59.9 |
  | Thunder Force II | 2.50 ms | 2.09 ms | 0.20 ms | 47.5 | 48.5 | 50.8 |
  | Micro Machines 2 | 2.51 ms | 2.08 ms | 0.02 ms | 45.0 | 46.1 | 49.2 |

  The time includes waiting for core 0. The scenes differ between the columns, so a
  frame or two mean little here too. The presenter skipped practically no frames.
- **Converting on core 0 alone was tried** before that. Core 0 then had too little
  time left: Sonic showed 43 frames per second instead of 50.
- **Memory:** about 200 KB of PSRAM and 8 KB of internal RAM.

## The SNES sprite sort

`S9xSetupOBJ` ([snes_gfx.c](src/machines/snes/core/snes_gfx.c)) lists the sprites on
each line. Two things made it slow:

- **Its lists were in LP SRAM.** `port_alloc_sram` in
  [rm_snes.c](src/machines/snes/rm_snes.c) asked for internal RAM, and by then only the
  chip's 32 KB of LP SRAM had 23 KB in one piece. It counts as internal, but is
  uncached and much slower than PSRAM behind its cache. The same block holds the
  scroll positions of each line, which drawing reads. It now asks for
  `MALLOC_CAP_DMA` too, as the GBA core does, and the block goes to PSRAM.
- **It did more than needed.** It now returns at once if no position, size, vertical
  flip or first sprite changed. In Super Mario Kart that is every second call. The
  lines a sprite covers are worked out before the loop over them.

Time per drawn frame, without the game loop:

| game | before | new sort | and not in LP SRAM | the sort alone |
| --- | --- | --- | --- | --- |
| Super Mario Kart | 36.4 ms | 30.1 ms | 24.1 ms | 10.6 → 0.4 ms |
| Street Fighter II | 25.6 ms | 24.3 ms | 19.3 ms | 4.5 → 0.3 ms |
| Super Mario World | 18.6 ms | 18.5 ms | 16.9 ms | 0.6 → 0.1 ms |
| Kirby Super Star (SA-1) | 15.4 ms | 15.6 ms | 14.9 ms | not called |

Skipped frames take the same time, in Kirby 0.7 ms less. The last picture is the same
in all four games.

Frames shown per second in the real game loop, before and with both changes
alternating every 2 seconds in one run, 9 seconds counted for each:

| game | before | after |
| --- | --- | --- |
| Super Mario Kart | 36.0 | 42.8 |
| Street Fighter II | 50.0 | 54.8 |
| Super Mario World | 44.3 | 44.2 |
| Kirby Super Star (SA-1) | 38.4 | 40.9 |

The scenes in the two columns are not the same, so differences of a frame or two mean
little.

On a computer the new sort gave the same lists as the old one for 400,000 random sprite
tables, and twelve games had the same picture and sound over 3000 frames.

Two other places asked for internal RAM the same way. Neither gets LP SRAM today:

- **nes frame buffers** (`nes_core.c`): 64 KB each, more than the 32 KB of LP SRAM.
  They don't fit in the rest of the internal RAM either (largest free block 44 KB), so
  they are in PSRAM.
- **Decompressor tables** for zipped games (`rm_rom_loader.cpp`): 11 KB, in fast
  internal RAM in both zipped games checked. The loader now leaves out LP SRAM too, in
  case less RAM is free one day. Loading takes the same time.

## Room for snes drawing on core 0

Measured in the real game loop. A task on core 0 below the presenter, at the priority
md's drawing has, got 91–92 % of the time. It was never held up for more than 1.3 ms.
Presenting a frame takes about 7 ms, but most of that is waiting for the PPA.

As a test, that task drew the real frames while core 1 waited:

| game | rest of the frame on core 1 | drawing on core 0 | 95 % of the frames within |
| --- | --- | --- | --- |
| Super Mario Kart | 6.0 ms | 10.6 ms | 13.5 ms |
| Street Fighter II | 4.6 ms | 9.0 ms | 9.5 ms |
| Super Mario World | 4.8 ms | 11.8 ms | 12.5 ms |
| Kirby Super Star (SA-1) | 6.8 ms | 9.3 ms | 14.0 ms |

- In the two games whose scenes were alike, drawing takes as long on core 0 as on
  core 1 (Street Fighter II 9.0 and 8.8 ms, Super Mario World 11.8 and 11.7 ms).
- Side by side, both parts fit into 16.7 ms, so 60 frames per second are possible.
- **The risk is memory.** With a task on core 0 copying PSRAM without a break,
  emulation and drawing on core 1 took about twice as long. Drawing loads the memory
  far less than that, but how much it slows the other core was not measured. The
  heaviest scenes have 2.7 ms to spare, and copying the video memory comes on top.

## Drawing snes on core 0

A prototype, built like md's. Core 1 queues blocks of lines with what changed since
the last block: registers, sprites, colours, 256-byte pages of VRAM and scroll values.
It does so whenever a game changes something during the picture, and every 32 lines. A
task on core 0 draws from its own copies ([snes_draw.c](src/machines/snes/core/snes_draw.c)).
Core 1 waits for the picture at the end of its frame, so there's no added delay.

Fixed scenes, ms per drawn frame on core 1:

| game | before | drawing on core 0 | of that, waiting |
| --- | --- | --- | --- |
| Super Mario Kart | 24.1 | 18.4 | 4.9 |
| Street Fighter II | 19.3 | 15.3 | 5.4 |
| Super Mario World | 16.9 | 14.2 | 6.6 |
| Kirby Super Star (SA-1) | 14.9 | 11.2 | 2.9 |

Real game loop, shown frames per second. The first two columns alternated every 2 s
in one run, 10 s each:

| game | new code, core 1 draws | core 0 draws | old code, an earlier run |
| --- | --- | --- | --- |
| Super Mario Kart | 38.0 | 44.8 | 42.8 |
| Street Fighter II | 55.2 | 60.4 | 54.8 |
| Super Mario World | 47.5 | 51.0 | 44.2 |
| Kirby Super Star (SA-1) | 38.3 | 44.1 | 40.9 |

- The first column includes the queue, which the old code didn't have, so it can make
  the gain look larger. The last column is the old code, but in other scenes. The gain
  lies between about 2 and 7 frames per second.
- **What limits it then is the wait:** 4–8 ms per drawn frame in the game loop. Core 0
  gets its first lines only once core 1 has emulated them, and drawing takes longer
  than the emulation. See the next section.
- **Same output:** on the Mac, 397 ROMs ran 1500 frames each with the old and the new
  code. In 391 every picture and all sound are the same, among them games in 512-wide,
  239-line and interlaced modes. In five, one black picture has the size of the one
  before. Derby Jockey 2 can't be compared: the old code's own runs differ.
- **An old fault fixed:** with frames skipped, Axelay got the wrong sprite flags (see
  `$213E` in [VENDORED.md](src/machines/snes/core/VENDORED.md)).
- Save states load to the same pictures as before. AddressSanitizer and ThreadSanitizer
  find nothing. On the board, the four games end in the same picture.
- **Cost:** about 340 KB of PSRAM.
- **Save states on the board** work in both modes (Super Mario World, Super Mario Kart,
  Pilotwings). After loading, only the first picture drawn can differ, as before.
  DSP-1 games such as the last two couldn't be saved at all before; the state now holds
  that chip. Saving takes 0.2–0.3 s instead of about 5 s, because the file is written
  in larger pieces; the first save after a start took
  another 4 s, because rewriting the Wi-Fi file at every join sent FatFs back
  to the start of the FAT to look for free space. That file is now only written
  when it changes. The card itself still pauses now and then for up to 0.6 s
  per write, which can stretch a single save to a few seconds.

### Showing the picture one frame later

The in-game menu of snes games has a switch, "Faster, 1 frame delay" (`game.snes_late`,
on by default). Core 1 then doesn't wait for its own picture but for the one before,
which is nearly always done. Button to picture takes one frame (17 ms) more. It needs
no second picture buffer: core 0 copies a finished picture only when core 1 has handed
on the last one.

Real game loop, shown frames per second. Both modes alternated every 2 s in one run,
10 s each:

| game | waiting | one frame later | core 1 waits per drawn frame |
| --- | --- | --- | --- |
| Super Mario Kart | 46.7 | 53.4 | 6.7 → 1.2 ms |
| Street Fighter II | 60.1 | 59.9 | 6.4 → 0.0 ms |
| Super Mario World | 52.3 | 55.8 | 7.9 → 6.8 ms |
| Kirby Super Star (SA-1) | 50.2 | 57.9 | 6.2 → 0.5 ms |

- The scenes differ between runs: in others the gain was 5–6 (Super Mario Kart), 4
  (Super Mario World) and 1–3 (Kirby).
- Super Mario World still waits: there drawing alone takes too long for core 0.
- **The drawing task has to rest.** Where drawing takes longer than a frame, core 0
  always has more to draw in this mode. Its idle task then never ran, and the task
  watchdog restarted the board after 10 s (found in Secret of Mana). The task now sleeps
  2 ms once a second. On the board, with drawing slowed by 25 ms a picture, the old code
  restarts in the same way and the new one ran the 20 s of the test.
- The pictures are exactly those of the waiting mode, one drawn frame later, in the same
  comparison of 397 ROMs (but for Derby Jockey 2).

## How well each core would suit a JIT

From reading the code.

| core | timing | banking and self-modifying code | flags |
| --- | --- | --- | --- |
| md | good: the 68000 runs a scanline at a time | no ROM banking in this core; code in RAM is possible | X, N, Z, V, C: manageable |
| snes | poor: the sound CPU and events are checked after every instruction, and cycles depend on the memory region | banked, and code in RAM is possible | register width changes at run time (M and X), and decimal mode |
| nes | fair: several short slices per scanline | many mappers | simple |
| gb | fair: timer, LCD and sound advance closely with the CPU | ROM banking; code in RAM is common | half-carry needed for `DAA` |
| sms | fair: a scanline at a time, but the counters are read in mid-slice | banked; code in RAM is possible | many (Z80) |
| pce | good: a scanline at a time | banked through the MMRs | simple, plus the T flag |
| a2600 | poor: every bus access moves the clock | bank switches triggered by accesses | simple |
| arcade | differs per game, often several CPUs | mostly fixed ROM | differs per CPU |

## What could be reused from the GBA JIT

- **As it is:** the RISC-V encoder with 16-bit instructions and the cache
  handling, about 300 of the 2650 lines of code in
  [arm_jit.c](src/machines/gba/core/src/arm/arm_jit.c), and the simulator
  [rvsim.c](SelfTest/gba_jit_sim/rvsim.c).
- **As a model:** the block table in PSRAM, linking blocks, page generations for
  code in RAM, going on in the middle of a block after an event, and the random
  tests against the interpreter.
- **New for every CPU:** decoding, code generation, memory access and cycle
  counting. That is most of the work.

## Licenses

As recorded in [REUSE.toml](REUSE.toml) and each core's `VENDORED.md`. This is not
legal advice.

| core | license |
| --- | --- |
| md | GPL-3.0-or-later; Musashi 68000 and Fayzullin Z80: **non-commercial only**; YM2612: GPL-2.0-or-later |
| snes | Snes9x license, **non-commercial only**; MSU-1 files: GPL-3.0-or-later |
| nes, gb, pce, a2600 | GPL-2.0-only |
| sms | GPL-2.0-or-later, with an MIT Z80 |
| arcade | CPU cores MIT, the MCS-48 BSD-3-Clause |
| gba (source of the JIT) | MPL-2.0 |

Moving JIT code from the MPL-2.0 GBA core into one of these needs a license check
first, above all for the GPL-2.0-only and the non-commercial ones.

## When to look at this again

- After options 1, 2 and 6, if the 68000 has become the largest part of md's frame
  time.
- If pce or sms games turn out to be too slow. Measure those first.

## Found along the way

Two faults in the md core, both independent of the compiler flag. Both are fixed now;
the timings in the tables above are from before the fix.

- **Reads past the end of the ROM returned whatever was in memory there.** The core
  read any address below 0x800000 straight from the ROM buffer, which is only as
  large as the ROM. *Micro Machines 2* (J-Cart) ran differently depending on which
  games ran before it. Its cartridge has controller ports in that address range, which
  is probably what it reads. These addresses now read 0xFF, and the game ends in the
  same picture whether it runs first or after another game.
- ***Zou! Zou! Zou! Rescue Daisakusen (Japan)* crashed the board** with a load access
  fault when `m68k_run()` fetched an instruction. The game keeps data in the top byte
  of its code addresses (for example PC 0x1000149E). The 68000 has 24 address bits and
  ignores that byte; the core didn't. It does now, and the game runs.

The checks cost 0.2 to 0.3 ms per frame (about 2 %), measured with the same games and
the same build flags:

| game | every frame drawn | not drawn |
| --- | --- | --- |
| Sonic & Knuckles | 18.13 → 18.36 ms | 9.40 → 9.59 ms |
| Space Invaders '91 | 17.69 → 17.99 ms | 9.37 → 9.60 ms |
| Thunder Force II | 15.70 → 15.95 ms | 8.29 → 8.48 ms |

All three end in the same picture as before the fix.
