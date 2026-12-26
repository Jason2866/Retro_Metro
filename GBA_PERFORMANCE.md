# GBA (mGBA) performance on ESP32-P4

What was changed on branch `profiler_gba` to speed up the Game Boy Advance
emulator, what each change did, where the time goes now, and what is left to
optimize.

Hardware: ESP32-P4 Function EV Board, chip rev v0.1, 360 MHz, PSRAM at
160 MHz, ESP-IDF 6.1. Test game: *Spyro: Season of Ice*, real BIOS.

## How it is measured

**Benchmark** (`pio run -e esp32_p4_ev_bench`): when a game is started, it
loads that game's save slot 2, runs 600 frames four times and prints time per
frame and checksums.

The checksums below belong to one particular save state:
`/sdcard/retro_metro/saves/gba/<rom name>.state2`, made in *Spyro* with the
original BIOS. It is not in the repository. A slot-2 state from another scene
or game gives other checksums. To start a new reference:

1. Save in slot 2 at a demanding scene.
2. Run the unchanged firmware's benchmark once.
3. Use its values as the reference for later changes.

- Round 1 draws every third frame, as the game does in slow scenes.
- Round 2 draws every frame, as at full speed.
- Rounds 0 and 3 are warm-up and sampling-profiler runs.

A GBA frame lasts 16.74 ms (59.73 Hz). Below that, the scene runs at full
speed.

**Checksums** catch any change in emulation results:

| checksum | covers | current value |
| --- | --- | --- |
| machine | hash of a save state after 600 frames | `216ef684` |
| picture | hash of the last frame | `c05595ec` |
| sound | hash of all audio output | `7a7fa798` |
| after 2 resets | picture after two resets (renderer down and up) | `1a87dfb9` |

A speed change must leave all four unchanged. They belong to the save state of
2026-12-26, a much lighter scene: round 1 takes 3.66 ms per frame there, round 2
6.40 ms (chip rev v1.0, PSRAM at 200 MHz).

The state used before was overwritten and is lost. **All other times and checksums of
*Spyro* on this page are from that one** and can't be compared with new runs. Its last
values were `c17121a0` (machine), `2c629e6a` (picture) and `fbe8baec` (sound), those of
the pure interpreter, measured when the firmware could still be built with it.
Before that they were `41982fc0` (machine) and `5282713e` (sound), and in older
versions the sound had other values; see [Known deviations](#known-deviations).

The bench build has a sampling profiler (`BH` lines in round 3) that
maps host PCs to firmware symbols.

## Results

| step (commit) | every 3rd frame drawn | every frame drawn |
| --- | --- | --- |
| before this work | 20.66 ms (benchmark of that time) | — |
| block cache in PSRAM, batched DMA, native mixer, no save-restore calls (ea332f7) | 16.35 ms | — |
| drawing on the other core (b5abcf2) | 16.4 → 13.5 ms | 19.8 → 15.0 ms |
| noise channel with tables (1d09a10) | 13.48 → 13.35 ms | — |
| hot code in upper internal RAM, lighter branch path (98414a0) | 13.24 → 12.98 ms | 14.75 → 14.42 ms |
| native BIOS division (d6e1cca) | 12.98 → 12.79 ms | 14.42 → 14.24 ms |
| PR review fixes (3de2576) | 12.82 ms | 14.30 ms |
| block cache: per-page invalidation, two-way sets (a679f77) | 12.67 ms | 14.10 ms |
| no core data in LP SRAM (55dbb81), chip v1.0 | 12.44 → **11.74 ms** | 13.64 → **12.90 ms** |

| JIT, native mixer exact, chip v1.0 | 11.74 → **10.07 ms** | 12.90 → **11.71 ms** |
| JIT: branches between ROM pages without C, chip v1.0 | 10.07 → **9.84 ms** | 11.71 → **11.60 ms** |
| JIT: larger block table, mixer called from translated code, chip v1.0 | 9.84 → **9.78 ms** | 11.60 → **11.64 ms** |
| JIT: going on in the middle of a block after an event, exact events, chip v1.0 | 9.78 → **9.68 ms** | 11.64 → **11.50 ms** |
| JIT: blocks stay when a state is loaded, chip v1.0 | 9.68 → **9.61 ms** | 11.50 → **11.45 ms** |
| ROM pages read ahead, chip v1.0 | 9.61 → **9.49 ms** | 11.45 → **11.41 ms** |
| JIT: smaller code, chip v1.0 | 9.49 → **9.05 ms** | 11.41 → **11.13 ms** |
| IWRAM and the core's data always in L2MEM, chip v1.0 | 9.10 → **9.07 ms** | 11.30 → **11.01 ms** |
| JIT only: every block translated at once, no interpreter, chip v1.0 | 9.17 → **8.48 ms** | 11.08 → **10.68 ms** |

The last ten rows come from another board (chip rev v1.0, PSRAM at 200 MHz), so
don't compare them with the rows above, which are from the v0.1 board.

*Super Mario Ball*, a slow game with the stereo mixer (chip v1.0, scripted play
from power-on to the first table, then 600 frames):

| build | every 3rd frame drawn | worst frame | every frame drawn |
| --- | --- | --- | --- |
| block cache only | 22.05 ms | 32.1 ms | 23.59 ms |
| JIT and stereo mixer | **12.71 ms** | 29.9 ms | **14.41 ms** |
| branches between ROM pages without C | **11.63 ms** | 29.1 ms | **14.03 ms** |
| block table with four ways, cheaper emptying of the internal RAM | **11.54 ms** | 30.3 ms | **14.05 ms** |
| native mixer called from translated code | **11.37 ms** | 29.8 ms | **13.96 ms** |
| going on in the middle of a block after an event, exact events | **10.89 ms** | 28.9 ms | **13.70 ms** |
| blocks stay when a state is loaded | **10.62 ms** | 15.2 ms | not measured |
| smaller code | **9.94 ms** | 14.8 ms | **13.51 ms** |
| IWRAM and the core's data always in L2MEM (before: 9.89 and 13.53 ms) | **9.67 ms** | 12.9 ms | **13.14 ms** |

Up to the last three rows the worst frames come right after the state is loaded, see
[Loading a state](#loading-a-state). While the game runs, the worst one went from
21–23 ms to 15–18 ms (every 3rd frame drawn).

Machine, picture and sound are the same in all. The average is now below
16.74 ms. In Spyro the worst frame had become longer with the JIT, from 14.3 to
23.6 ms. It is 12.7 ms now, except after the first load.

The benchmark scene now runs faster than real time in both modes. That
holds for this scene only. In the game, the main core also presents frames
(about 6.3 ms per shown frame) and runs Wi-Fi and input. Heavier scenes can
still drop below 60 emulated frames per second.

Reference points from the firmware at a679f77 (v0.1 board):

| build | every 3rd frame drawn |
| --- | --- |
| pure interpreter, no block cache | 19.71 ms |
| block cache, no native mixer | 17.41 ms |
| block cache with native mixer (default) | 12.67 ms |

## Changes and their effects

### Block cache

This is what it was before the JIT. Games always run translated now, so the
handler/argument pairs, the fused pairs and the block profiler are gone; see
[JIT and internal RAM](#jit-and-internal-ram).

A direct-threaded basic-block cache
([arm_blockcache.c](src/machines/gba/core/src/arm/arm_blockcache.c)). A
block is decoded once into handler/argument pairs and replayed from then
on, skipping fetch, decode and the per-instruction pipeline bookkeeping of
the interpreter. Hot Thumb pairs are fused into single handlers (compare +
branch, shift pairs that sign- or zero-extend). Events are checked after
every handler, so after every instruction except inside a fused pair: an
event due between the two instructions runs after both (see
[Known deviations](#known-deviations)).

- **Table and pool in PSRAM** (ea332f7). 32768 instruction slots and
  8192 sets; this frees about 22 KB of internal RAM. The working set stays
  in the L1/L2 caches; a miss costs much less than decoding again.
- **Per-page WRAM invalidation** (a679f77). Code in EWRAM/IWRAM can be
  rewritten, so every 64-byte page holding cached code is marked.
  - Before: a store to any marked page dropped every WRAM block, about
    once per frame in Spyro, and about 53 blocks were rebuilt each time,
    always identical.
  - Now: each page has a 16-bit generation. A store bumps the generations
    of that page and the two before it, since a block covers at most three
    pages (the native mixer loop is 88 bytes). Only the blocks over that
    page are dropped. When a generation wraps, the whole cache is flushed.
- **Two blocks per set** (a679f77). The new block goes first and the old
  one moves second. Conflict rebuilds dropped from 94k to 3.8k per 30 s,
  and pool flushes (which rebuild everything) from 31 to 0.
- **Builder out of line, in upper RAM** (a679f77). Builds are rare now,
  and IRAM is full (see [Constraints](#constraints)).
- **Code writes end the running block** (3de2576). A store to a page with
  cached code sets `nextEvent = cycles`.
  - A block stops after that instruction, and dispatch checks the page
    generation before the next one.
  - The native mixer stops at its next event check, two guest instructions
    later (`subs r8` and the loop branch), before it runs the loop body
    again.
  - The event check that follows only rebases the cycle counter.
- **No branch bookkeeping outside branches** (a679f77). `setActiveRegion()`
  also resets the ROM prefetch-buffer state and drives idle-loop
  detection. The block builder and the prefetch sync at block exit called
  it every time, which the interpreter never does at those points. Guest
  timing therefore depended on when blocks were built or left: DMA3 timing
  differed by 2 cycles between builds with different cache layouts, and so
  did the sound. Now it is only called when the region really changes.
  One-way and two-way tables give identical results, and the sound
  checksum moved to `b71d32ec`.

Effect, Spyro over 30 s:

| | before a679f77 | after |
| --- | --- | --- |
| block builds | 257k (3.95 % of block executions) | 16k (0.25 %) |
| time spent building | 3.6 % | 0.3 % |
| rebuilds after WRAM invalidation | 88k | 2k |
| conflict rebuilds | 94k | 3.8k |
| pool flushes | 31 | 0 |

### Native code for hot guest loops

- **MP2K sound mixer**
  ([arm_mixer_native.S](src/machines/gba/core/src/arm/arm_mixer_native.S),
  ea332f7). The sample loop most GBA games copy to IWRAM, translated to
  RISC-V by hand:
  - guest registers in host registers;
  - cycles counted exactly;
  - fast paths for IWRAM/ROM accesses;
  - on each backward branch it leaves if an event could fall due within the
    next round. The rest up to the event runs as an ordinary block, so events
    come at the exact instruction.

  It runs wherever IWRAM holds exactly that loop. It brings by far the
  largest single gain, 17.41 → 12.67 ms. Since 3de2576 it saves the cycle
  count before calls into the core and reloads the next event time after
  them.
- **MP2K sound mixer, stereo**
  ([arm_mixer_stereo.S](src/machines/gba/core/src/arm/arm_mixer_stereo.S)).
  The same for the two loops of the driver's stereo build: with resampling, and
  for samples played at their own rate. The two mixing buffers may be any
  distance apart. Super Mario Ball, without the JIT: 22.6 → 16.8 ms (measured
  before the exact event check).
- **BIOS division** (`SWI 6`,
  [arm_bios.c](src/machines/gba/core/src/arm/arm_bios.c), d6e1cca). The two
  loops of the original BIOS's Div routine run natively, instruction by
  instruction with exact cycles and event checks, and only if the BIOS
  holds exactly those loops. Gain: 1.5 %.
- **Original vs. built-in BIOS** (d6e1cca). *Game settings → Original GBA
  BIOS* appears when a BIOS file is on the card. Off means mGBA's built-in
  HLE BIOS, which runs SWIs as C code and is faster. A save state made with
  one BIOS often does not load with the other; the console says so and
  which way to switch.

### Video

- **Drawing on the other core** (b5abcf2,
  [thread-renderer.c](src/machines/gba/core/src/gba/renderers/thread-renderer.c)).
  - The emulator queues register, palette and OAM writes, scanlines and
    the changed 256-byte VRAM chunks into a ring.
  - A task on core 0 replays them into the unchanged software renderer.
  - At most one frame is in flight, with three output buffers.
  - It saved 4.8 ms per frame when every frame is drawn. Core 0 now draws
    in 4.3 ms (every 3rd frame) or 8.6 ms (every frame), and the emulator
    waits 0.00 ms for it.
  - If the buffers or the task cannot be created, the emulator keeps the
    plain software renderer (3de2576).
  - The task runs below the one that puts pictures on the screen (priority 3
    instead of 5). Above it, a finished picture waited for the drawing of the
    next one, in heavy scenes for seconds. Shown frames per second in the game
    loop, both priorities alternating every 2 s, 10 s each:

    | game | above (5) | below (3) |
    |---|---|---|
    | Mario Kart - Super Circuit | 27.2 | 53.7 |
    | Spyro - Season of Ice | 53.8 | 60.0 |
    | Pokemon Emerald | 48.7 | 51.5 |

  - The task sleeps 2 ms once a second. Where drawing can't keep up, core 0's
    idle task otherwise doesn't get to run, and after 10 s the task watchdog
    restarts the board. Mario Kart came to 2.3 s in a minute of play. A restart
    was only seen with drawing slowed by 25 ms a frame; that test now runs on.
- **Presentation-aligned frame skipping** (earlier work). Only frames that
  will be shown are rasterized (`GBACoreSkipFrameDraw`).

### Audio

- **Noise channel with tables** (1d09a10). The LFSR steps up to eight at a
  time through a 512-byte table. `GBAudioRun` went from 4.4 % to 3.8 %.
- **Upstream noise bug fixed** (eb895a4). The 5-step batch counted six
  bits and kept the first step's output instead of the last. Reported
  upstream as mgba-emu/mgba#3946.
- **Static noise tables**, no copying to the stack for every sample
  (ea332f7).
- **Resampler** ([gba_resample.h](src/machines/gba/gba_resample.h)). Each
  output sample is the average of the input over its span. Since 3de2576
  a change of input rate keeps the partial sample instead of dropping it,
  with a test in `extras/tools/gba_resample_test`.

### DMA

- **Fast path and batching** (earlier work, ea332f7). When only one channel
  is active, it is rescheduled directly instead of rescanning all four.
  Transfers between plain memory run in batches while no other event is
  due.
- **Region crossings** (3de2576). After the first unit crosses a memory
  region, the rest runs unit by unit, so the completion delay uses the last
  unit's regions, as before batching.

### Code placement and compiler

- **`-mno-save-restore`** for the GBA core (ea332f7). Register save/restore
  helper calls took about a tenth of the emulator's time.
- **Hot code in upper internal RAM** (98414a0). `MGBA_HOT_HIGH` puts
  functions into a `.dram1.*` section, which ESP-IDF places in the internal
  RAM above the bootloader region, before data and heap. It covers sound,
  timing, DMA and I/O registers, and 13 ARM handlers. The share of samples
  in flash went from 23 % to 5 %. It costs about 9 KB of internal heap.
- **Lighter branch path** (98414a0). `GBASetActiveRegion` runs on every
  branch. The common case (same region, no idle-loop work) no longer sets up
  a stack frame; region switches and idle-loop detection are out of line.
- **No core data in LP SRAM** (55dbb81). `MALLOC_CAP_INTERNAL` falls back to
  the 32 KB LP SRAM when L2MEM is full, and the CPU reaches that much slower
  than cached PSRAM. The core's allocations now ask for `MALLOC_CAP_DMA` as
  well, which LP SRAM doesn't have, and go to PSRAM if L2MEM can't hold them.
  - Gain: 5.6 % (every 3rd frame drawn) and 5.4 % (every frame drawn), all
    four checksums unchanged. The instruction and cache miss counts stayed
    nearly the same, so the time saved is waiting for memory.
  - About 16 KB of internal RAM became free. Which data had been in LP SRAM
    was not looked up.
  - FreeRTOS allocates the render task's stack (4 KB) itself; it can still
    end up in LP SRAM.
- **PSRAM at 160 MHz instead of 200 MHz** (ea332f7). This is a reliability
  fix, not a speed-up. At 200 MHz random cache lines were read wrong under
  load (`SelfTest/psram_stress`). Sequential throughput is 16 % lower.
  Only chips below rev v1.0 run at 160 MHz now; v1.0 showed no error at
  200 MHz and keeps it (`src/boards/rm_psram_clock.h`). Unless marked
  otherwise, the measurements here are from the v0.1 board at 160 MHz.

### Correctness fixes from the PR #12 review (3de2576)

None of these changed the benchmark checksums. Together they cost about
0.3 % of speed.

- Open-bus loads see the pipeline words the interpreter would have.
- ROM patches (16 and 8 bit: debugger breakpoints, cheats) and Matrix
  cartridge bank switches flush the block cache.
- A store-multiple that runs past the end of a RAM region tells the cache
  about the pages it really wrote, wrap included.
- The HLE BIOS's `RegisterRamReset` tells the renderer what it cleared.
- Block profiler: overflow builds are counted, and only handlers that ran.

## Where the time goes now

This profile is from before the JIT. For the time with it see
[JIT and internal RAM](#jit-and-internal-ram).

Block profiler, Spyro, 30 s window, after a679f77. The profiler build is
slower than the bench build; the shares are what matter.

| | share |
| --- | --- |
| executing blocks | 70.1 % |
| ├ ROM, Thumb | 62.8 % of block time |
| ├ IWRAM, ARM (mixer, interrupt handler, a fill loop) | 16.4 % |
| ├ BIOS, ARM | 12.1 % |
| ├ BIOS, Thumb | 6.2 % |
| └ IWRAM, Thumb | 2.5 % |
| timing events | 29.6 % |
| ├ audio sample (274 per frame, ~2000 host cycles each) | 10.2 % |
| ├ DMA (430 per frame, ~1040 cycles each) | 8.4 % |
| ├ video (456 per frame) | 2.3 % |
| ├ timer 0 (224 per frame) | 1.9 % |
| └ frame sequencer, IRQ | 0.4 % |
| building blocks | 0.3 % |

Other measured facts:

- About 220 host cycles per executed handler, and 43 host cycles per guest
  cycle.
- **Instruction cache**: 3.0 M host instructions per frame with 0.34 M L1
  code misses (about 11 %). The handlers, the core and the hot sections are
  spread over IRAM, upper RAM and flash, beyond the 16 KB L1 I-cache.
- **Data cache**: 0.33 M L1 data misses per frame, 0.15 M of them also
  missing L2. The block table (192 KB) and pool (256 KB) are in PSRAM, and
  so are EWRAM and the ROM.
- **BIOS**: the interrupt entry and exit (0x140–0x184) take about 6 % of
  block time. `CpuSet` (SWI 0x0B, about 32 calls per frame) with its
  dispatcher takes about 4 %, and Div (native) about 2 %.
- The hottest single block is an IWRAM ARM loop at `0x03005710` (4.1 %),
  a conditional store sequence the game runs about 120 times per frame.

## Remaining optimization opportunities

The gains below are estimates from the profile before the JIT, not
measurements. What to do about the JIT itself is in
[What to do next](#what-to-do-next). Numbers 4 and 10 were block chaining and the
JIT, which are done.

| # | opportunity | expected gain | effort | risk / notes |
| --- | --- | --- | --- | --- |
| 1 | **Cheaper audio sample event**: generate PSG samples in batches instead of 274 single events per frame, or speed up `GBAudioSamplePSG` | 3–5 % | medium | a cheaper event body was tried: no gain, see [Tried without gain](#tried-without-gain-sample-event-and-fifo-dma). Fewer events (batching) is still open |
| 2 | **Merge sound-FIFO DMA into the audio path**: FIFO refills run as DMA events (most of the 430 per frame); serving them without a timing event each | 2–4 % | medium | batching units 2–4 of a refill (2 events instead of 5) was tried: no gain, see [Tried without gain](#tried-without-gain-sample-event-and-fifo-dma) |
| 3 | **Code layout for the I-cache**: place the hottest handlers, the run loop and the event code next to each other, ordered by profile (linker ordering or one hot section) | 2–5 % | low–medium | L1 code miss rate is 11 %; the IRAM limit restricts what can move |
| 5 | **Native BIOS interrupt path**: IRQ entry/exit (0x140–0x184) natively, like Div | 2–4 % (original BIOS only) | medium | only for the original BIOS; the HLE BIOS already avoids it |
| 6 | **Native `CpuSet` copy**: a native fill was tried and gave nothing; copies were not tried | 0–2 % | low | the dispatcher around it costs as much as the copy |
| 7 | **More Thumb fusions**: frequent pairs in the hot ROM blocks (load + add, compare + branch variants) | 1–3 % | low per pattern | every fused handler must reproduce flags and cycles exactly |
| 8 | **Smaller block headers** (12 → 8 bytes) or a smaller table | 0.5–1.5 % | low | fewer data-cache misses on dispatch |
| 9 | **Native translation of game-specific hot loops** (e.g. the IWRAM loop at `0x03005710`) | up to 4 % in Spyro | medium | helps one game only; the mixer is worth it because most games share it |

Already tried, no gain: native `CpuSet` fill loop, waking the render task
every 8 lines instead of per frame, `-Os` for the core (slower), a cheaper
sample event body and batched FIFO refills (below).

### Tried without gain: sample event and FIFO DMA

Both changes below kept all four checksums but brought no speed, so they
were discarded. Baseline: the build without them, measured right before on
the same board and save state.

| | baseline | with the changes |
| --- | --- | --- |
| every 3rd frame drawn | 12.52 ms | 12.51 ms |
| every frame drawn | 13.90 ms | 13.97 ms |
| host instructions per frame (every 3rd frame drawn) | 3.015 M | 2.986 M (−1 %) |
| L1 code misses per frame (every 3rd frame drawn) | 321.5 k | 361.6 k (+12 %) |

They saved about 1 % of the instructions, and the extra instruction-cache
misses cancelled that out. The likely cause is the moved code layout (see
#3), not the changes themselves. The 12.67 ms in [Results](#results) is an
older run; the firmware of that comparison measured 12.52 ms.

- **Cheaper sample event body** (#1). The event still fired every 1024
  cycles.
  - The PSG mix (`GBAudioSamplePSG`) was inlined into the sample loop, and
    the sound settings were read once per event instead of once per sample.
  - The five calls into flash per event were removed:
    `mCoreSyncLockAudio` and `mCoreSyncProduceAudio` were skipped without a
    sync (Retro Metro sets none), and the ring write and fill level were
    done inline.
  - The GBA wave channel (channel 3) moved all steps since its last update
    at once instead of one step at a time over all words. A host test
    matched the old loop for every step count.
- **FIFO refills batched** (#2). The DMA batch path also took 32-bit units
  into a fixed FIFO register. A refill took 2 DMA events instead of 5:
  units 2–4 ran in the event of the first, when no other event was due
  first. The first unit and the end of the round have to stay events: the
  first comes from a timer event, and the end of the round unblocks the CPU
  at its own time.
  - While at it: when a FIFO request (4 units) meets a channel count below
    4, a unit inside the round looks like the first one of a round. A batch
    has to stop before such units.

**Not tried: fewer sample events.** Firing them less often would change
what the emulation sees in three places:

- the FIFO code places samples by the time until the next sample event;
- PSG register writes would land before samples that the current event
  order computes first;
- writes from late events (a DMA running behind its due time) cannot tell
  which sample events should have come before them.

All three can be computed instead of read from the event, but that is a
larger change.

## JIT and internal RAM

[arm_jit.c](src/machines/gba/core/src/arm/arm_jit.c) translates the guest's ARM
and Thumb blocks to RISC-V. Games always run this way: the block cache has every
block translated the first time it runs, the BIOS and the ROM's mirrors included, and
enters it. There is no interpreter in the core any more. The one that the JIT is
checked against is part of the test on the computer
([interpreter.c](SelfTest/gba_jit_sim/interpreter.c)). Without 1 MB of PSRAM for the code a game doesn't start.

What still goes through the C handlers one by one: the last instructions before an
event (`bc_step()`), code at the GPIO port or in video memory (`ARMRun()`), and rare
instructions that translated code calls their handler for. In eight games in the
simulator that is 0.1 to 2.9 % of the emulated time.

**How it works**

- Guest registers, flags and the cycles until the next event stay in host
  registers from block to block.
- Events come at the same instruction as in the interpreter. A run of
  instructions with a fixed cost is paid for at its start. If that reaches the
  next event, `bc_step()` takes over there.
- IWRAM, EWRAM and cartridge accesses go through small stubs, everything else
  through the core's functions.
- Blocks link to each other through slots that are filled in on first use.
- Branches to another 64 KB ROM page or between ROM, IWRAM and EWRAM stay in
  translated code as well (`emitHop()`): a stub does what `GBASetActiveRegion()`
  does. C is left with pages that aren't in memory, idle loops, the BIOS and
  invalid addresses, about 1 branch per frame in Super Mario Ball. The stub
  doesn't fetch the prefetch words: whatever reads them fetches them first.
- The native mixer's loops have a short piece of code of their own that calls it
  (`ARMJitTranslateMixer()`). Is the next event too close for a round, it goes on in
  the ordinary translation of the loop without calling C. In Super Mario Ball 88 %
  of the mixer's runs start there, the others in the run loop, behind events.
- After an event the guest goes on in the middle of the block it came in
  (`ARMJitFindMiddle()`). At the end of the code area in PSRAM are 4 bytes per
  instruction for that: where its code is, and which cycles are still to be paid.
  Before, each of these places became a block of its own. They were 70 % of all blocks
  built, and half as many blocks are translated now (Super Mario Ball: 2400 instead of
  4700 in 600 frames).
- 16-bit instructions are used where there are any. See
  [Smaller code](#smaller-code) for what else keeps blocks short.
- In the BIOS and in the ROM's mirrors, branches that leave the page and all
  instructions that the stubs don't cover are left to their handlers.
- RAM code that is written again but hasn't changed keeps its translation
  (`ARMJitRenew()`). Games copy the same routines to RAM again and again.
- When the code area (2 MB) is full, or wait states or the idle loop change, all
  code is dropped.

**Where the code is**

- Every block starts in PSRAM.
- If 16 KB of L2MEM or more are left after IWRAM and the core's data, they hold the
  stubs (4 KB) and the hot blocks. Blocks count as hot when events keep falling due in
  them. That is a sample of where the guest's time goes and costs nothing extra. On
  this board nothing is left, see [Data in L2MEM](#data-in-l2mem).
- To make room, the ARM and Thumb handler tables (20 KB), `GBALoadMultiple`,
  `GBAStoreMultiple` (12 KB) and the block builder moved from internal RAM to
  flash.

**Checks** (all but the last with
[SelfTest/gba_jit_sim](SelfTest/gba_jit_sim/README.md), on the computer; run it
after every change here)

- 8 games in a simulator, JIT against interpreter: same state, picture and sound.
- Random ARM and Thumb programs, also with branches between ROM pages, IWRAM and
  EWRAM, compared at every event: no difference.
- Mixer loops against the interpreter, alone and called from translated code,
  compared at every event: no difference.
- On the board: the checksums above, in both games.

### What was measured

**Where the code is hardly matters, the size of the L2 cache does.** Measured with
the smaller code (d266c5a). One firmware per cache size went through all placements,
each with 300 frames to warm up. ms per frame, every 3rd frame drawn (600 frames) /
every frame drawn (300 frames):

| code placement | Spyro, L2 256 KB | Spyro, L2 128 KB | Super Mario Ball, L2 256 KB | Super Mario Ball, L2 128 KB |
| --- | --- | --- | --- | --- |
| stubs and hot blocks in L2MEM, all there is | **9.11 / 11.21** (40 KB) | 9.43 / 11.85 (124 KB) | **9.86 / 13.44** (40 KB) | 10.19 / 14.45 (124 KB) |
| the same, measured again at the end | 9.10 / 11.20 | 9.44 / 11.85 | 9.84 / 13.41 | 10.05 / 14.36 |
| the same, 96 KB | — | 9.59 / 11.95 | — | 10.20 / 14.43 |
| the same, 64 KB | — | 9.81 / 12.07 | — | 10.35 / 14.50 |
| the same, 40 KB | — | 9.94 / 12.21 | — | 10.57 / 14.60 |
| all in PSRAM | 9.18 / 11.30 | 10.04 / 12.28 | 9.78 / 13.48 | 10.50 / 14.65 |
| only the stubs in L2MEM | 9.26 / 11.28 | 10.09 / 12.23 | 9.90 / 13.46 | 10.66 / 14.66 |
| only the hot blocks in L2MEM | 9.15 / 11.26 | 9.60 / 12.00 | 9.88 / 13.43 | 10.26 / 14.41 |

- **The L2 cache stays at 256 KB.** With 128 KB both games are 2–4 % slower (every
  frame drawn: 6–7 %), although three times as much hot code is in L2MEM.
- With 256 KB all placements are within 2 %. The 40 KB are free for something else at
  a cost of 1 % at most.
- In the runs with 256 KB, IWRAM was in PSRAM by mistake, in those with 128 KB it was
  not. See [Data in L2MEM](#data-in-l2mem).
- Checksums are the same in all.
- Before the code got smaller, stubs in the 8 KB scratchpad (SPM) took Spyro 12 %
  longer. The reason was not measured, and it wasn't tried again.

The two tables below are from before branches between pages did without C.

**Half of the time is spent outside translated code** (Super Mario Ball,
sampling profiler, stubs in PSRAM):

| | share |
| --- | --- |
| translated code | up to 49 % (all samples outside flash and IRAM) |
| run loop | 7.9 % |
| `_GBASwitchRegion`, `_branchFar`, `GBASetActiveRegion`, `rom_cache_page_for_addr` | 8.0 % |
| `GBAAudioSample`, `_sample` | 4.1 % |
| building blocks | 3.0 % |
| DMA events | 2.1 % |

**Why it leaves translated code**, per frame:

| | count |
| --- | --- |
| branches to another 64 KB page or another memory | 1021, now 1 |
| entries from the run loop | 838, now 568: about one per event |
| blocks interpreted | 532 |
| stops because an event is due | 293 |
| stops although no event is due yet (the check is for a whole run) | 230 |
| blocks built again | 86, now about 0.2 |

**Why blocks were built again**

- The table was too small. Super Mario Ball runs through 10300 different blocks in
  10 seconds, Fire Emblem through 12400 in 20. With 8192 sets of two, 1310 of
  the 10300 had no place.
- Three blocks in one set pushed each other out in every frame. Each time they
  lost their count of runs, so they were never translated.
- A better hash function hardly helps: the best of 11 left 1139 without a place.
  With four ways it is 61.
- The instruction pool was too small as well. Each time it was full, all blocks
  that weren't translated were dropped. It has twice the size now.
- Both together take 512 KB more PSRAM. The average hardly changed (the first 600
  frames after the start: 11.55 to 11.15 ms).

**Why single frames took 21–23 ms**

- Each of them was a frame in which the internal RAM for hot blocks was emptied, every
  5 seconds or so. That searched the whole block table and all links in PSRAM and
  took 7–11 ms.
- Now only the links that lead to internal RAM are noted, and the blocks there know
  their tag: 1.3–1.8 ms.
- Without hot blocks in internal RAM there are no such frames either. Both games took
  about 2 % longer then; with the smaller code it is 1 % at most.

### Loading a state

The first frames after loading a state were long for two reasons.

**Everything was translated again.** Loading a state emptied the block table. Now
only the blocks go whose code in RAM differs in the state
(`ARMBlockCacheReplaceWRAM`). Everything in ROM stays, with its translation. A
reset, another game and cartridges that switch their ROM still empty the table.

If a game has just started, there is nothing to keep. Then many blocks
that run once per frame got to 12 runs in the same frame. They now start counting
at 0 to 7, depending on their address, which spreads the work. Larger spreads
and more runs were no better.

| Super Mario Ball, every 3rd frame drawn | before | now |
| --- | --- | --- |
| longest of the first 40 frames, blocks still there | 32 ms | **12.2 ms** |
| nothing translated yet: frame 0 | 32 ms | 34 ms |
| nothing translated yet: frame 11 | 23.4 ms | **14.1 ms** |

**Reading from the SD card was slow.** The ROM is read in pages of 64 KB when the
game first needs them, through the small buffer of a `FILE`. Now the card's
driver writes straight into PSRAM, for ROM pages and for the state.

| Spyro, first load after the start | before | now |
| --- | --- | --- |
| a ROM page | 49 ms | **7 ms** |
| reading and loading the state | 296 ms | **62 ms** |
| frame 0, which needs 15 pages | 759 ms | **127 ms** |
| a frame during the game that needs one page | 60 ms | **17–18 ms** |

The last row concerns every game, without loading a state too: wherever it gets to
code or data for the first time.

**ROM pages are read ahead.** A task of low priority on the other core
(`gba_ahead`, in [rom_cache.c](src/machines/gba/core/rom_cache.c)) reads the pages
that the game hasn't needed yet, from the last one it did need onwards. The game
starts as fast as before.

- 8 MB (Spyro) are there after 1.3 s. After that the game doesn't wait for the
  card any more: the 17–18 ms frames above are gone.
- A page that the game needs before that is still read at once. If the other task
  is reading just then, it takes longer: 12 instead of 7 ms on average, as the
  game waits for a part of 16 KB at most.
- Only the game's task changes the page table, so nothing changed for translated
  code. The other one fills slots and marks them as ready.
- ROMs larger than the free PSRAM (about 20 MB) get as many pages as fit. Pages
  that weren't used yet are the first to go. Tested on the board with Spyro and
  only 3 MB of cache, not with a 32 MB game.
- Right after the start, a loaded state still needs pages that aren't there: in
  the benchmark, which loads it at once, frame 0 went from 127 to 100 ms.

### Data in L2MEM

**IWRAM was often in PSRAM.** The JIT kept its place in L2MEM free only while it
took its own share. Until IWRAM was allocated, small blocks went there, and whether
the rest was large enough changed from start to start. Now `GBACoreReserveMemory()`
takes the place first and keeps it. So the steps in [Results](#results) from the
JIT on contain up to about 1 % that comes from this and not from the step.

What is best in the other 40 KB, measured in ms per frame, every 3rd frame drawn (600
frames) / every frame drawn (300 frames):

| in L2MEM | Spyro | Super Mario Ball |
| --- | --- | --- |
| hot blocks, IWRAM in PSRAM (before) | 9.10 / 11.30 | 9.89 / 13.53 |
| core, IWRAM in PSRAM | 9.12 / 11.09 | 9.82 / 13.38 |
| IWRAM and hot blocks | 9.07 / 11.25 | 9.78 / 13.40 |
| IWRAM and the code that draws tiled backgrounds (38 KB, else in flash) | 9.10 / 11.19 | 9.73 / 13.34 |
| **IWRAM and core (now)** | **9.07 / 11.01** | **9.67 / 13.14** |

- "Core" is `struct GBACore` (33 KB). It holds the renderer's line buffers, which get
  most of the accesses when a frame is drawn.
- The buffer between the two cores (`ring`, 256 KB in PSRAM) is as fast as one of 32 or
  8 KB, or 4 KB in L2MEM.
- A model of the caches in the simulator, with Spyro's benchmark scene, says why there
  is little to gain: on the core that emulates, data rarely misses the L2 cache. The
  model counts far fewer misses than the chip's counters do, so take it as a hint.

### Smaller code

A block's code in PSRAM has to come through the caches, so its size costs time.

| | before | now |
| --- | --- | --- |
| Spyro, bytes per block | 202 | **133** |
| Super Mario Ball, bytes per block | 164 | **108** |

- **Calls to stubs** take 4 bytes instead of 8: a register points into the middle of
  the stubs (`STUBS`), and those that blocks use are within 2 KB of it.
- **The guest's PC** for a memory access is made from the block's address, which is
  in a register at every entry, or from the last PC. Mostly that is one short
  instruction instead of two long ones.
- **Links, branches to other pages and calls of the interpreter's handlers** are in
  stubs. A block only holds what differs: the target, or the instruction's PC.
- **Stops for an event** take 4 bytes each instead of 12 to 14.
- **Cycles** are counted up to 0 at the next event. That freed a register, and the
  check compares with 0.
- **Registers** that 16-bit instructions reach hold the guest's r0 to r2.
- **The tables** for going on in the middle of a block are at the other end of the
  code area and no longer between the blocks.

### What to do next

In this order. None of the gains have been measured.

1. **The first frames of all.** With nothing translated yet, the first frame after
   loading a state takes about 34 ms, and some of the next ones more than 16.7 ms.
2. **Audio events**: numbers 1 and 2 in the table of
   [opportunities](#remaining-optimization-opportunities) weigh more now that the
   blocks are faster.
3. **Test more games on the board**, over longer play. So far it was two games
    there, 600 frames at a time.

## Known deviations

None are known. Since a block can be entered after an event, both games give the
same machine state, picture and sound on the board as the pure interpreter,
and so do eight games in the simulator:

| | machine | picture | sound |
| --- | --- | --- | --- |
| Spyro, the save state used until 2026-12-25 | `c17121a0` | `2c629e6a` | `fbe8baec` |
| Super Mario Ball, rounds after the first | `9b6b6768` | `6c1c44ae` | `0727632e` |

Older checksums on this page differ for two reasons, both removed:

- **Pairs of Thumb instructions in one handler** (compare + branch, the extension
  shifts). An event between them came one instruction late, and which pairs that
  hit depended on where blocks began. There are no such pairs any more.
- **The last word read from the BIOS.** Games get it when they read the BIOS from
  outside. The block cache didn't keep it when the BIOS returned.

## Constraints

- **IRAM limit.** Code in internal RAM must end below `0x4ff28ed0`. The
  ESP32-P4 rev < 3 bootloader runs code there, and ESP-IDF starts the app
  without emptying the instruction cache (`RetroMetro/iram_limit.ld` checks
  this at link time). Less than 1 KB is left; new hot code goes to upper
  RAM with `MGBA_HOT_HIGH`.
- **Internal heap.** IWRAM (32 KB) must stay in internal RAM. Before a game
  starts, about 87 KB of L2MEM are free, the largest part 44 KB. IWRAM takes one
  part, `struct GBACore` (33 KB) the other. While a game runs, about 6 KB
  stay free (largest block 5 KB). The internal heap's free size also counts LP SRAM, which is too slow
  for hot data: allocate with `MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA`.
- **PSRAM.** Plenty of space (14 MB free), but every access that misses the
  caches costs about 24 host cycles or more.
- **Power.** Without its own power supply the board browns out under load,
  and the gamepad and Wi-Fi drop (see README).
