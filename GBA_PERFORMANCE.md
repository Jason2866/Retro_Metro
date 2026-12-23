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
| machine | hash of a save state after 600 frames | `41982fc0` |
| picture | hash of the last frame | `2c629e6a` |
| sound | hash of all audio output | `b71d32ec` |
| after 2 resets | picture after two resets (renderer down and up) | `1a87dfb9` |

A speed change must leave all four unchanged. The sound value changed once
on purpose, in a679f77 (see [Block cache](#block-cache)).

These checksums come from the block-cache build. They are not the same as a
pure interpreter build (`-DMGBA_DISABLE_BLOCKCACHE=1`), which gives machine
`c17121a0` and sound `fbe8baec`; see [Known deviations](#known-deviations).

**Block profiler**: build with
`PLATFORMIO_BUILD_FLAGS=-DMGBA_BLOCK_PROFILE=1 pio run -e esp32_p4_ev_bench`, or
use the `esp32_p4_ev_blockprof` env. Every 30 s it prints:

- the shares of block execution, timing events and block builds;
- why blocks were built;
- per-event costs;
- the hottest blocks with their opcodes.

The bench build also has a sampling profiler (`BH` lines in round 3) that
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

The last row comes from another board (chip rev v1.0, PSRAM at 200 MHz), so
compare only its two values with each other. The rows above are from the v0.1
board.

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
  - an event check on each backward branch.

  It runs wherever IWRAM holds exactly that loop. It brings by far the
  largest single gain, 17.41 → 12.67 ms. Since 3de2576 it saves the cycle
  count before calls into the core and reloads the next event time after
  them.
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

The gains below are estimates from the profile, not measurements.

| # | opportunity | expected gain | effort | risk / notes |
| --- | --- | --- | --- | --- |
| 1 | **Cheaper audio sample event**: generate PSG samples in batches instead of 274 single events per frame, or speed up `GBAudioSamplePSG` | 3–5 % | medium | a cheaper event body was tried: no gain, see [Tried without gain](#tried-without-gain-sample-event-and-fifo-dma). Fewer events (batching) is still open |
| 2 | **Merge sound-FIFO DMA into the audio path**: FIFO refills run as DMA events (most of the 430 per frame); serving them without a timing event each | 2–4 % | medium | batching units 2–4 of a refill (2 events instead of 5) was tried: no gain, see [Tried without gain](#tried-without-gain-sample-event-and-fifo-dma) |
| 3 | **Code layout for the I-cache**: place the hottest handlers, the run loop and the event code next to each other, ordered by profile (linker ordering or one hot section) | 2–5 % | low–medium | L1 code miss rate is 11 %; the IRAM limit restricts what can move |
| 4 | **Block chaining**: a block remembers its successor (or both branch targets), skipping hash and lookup | 2–4 % | medium | needs to be undone when a block is dropped (WRAM generations, flushes) |
| 5 | **Native BIOS interrupt path**: IRQ entry/exit (0x140–0x184) natively, like Div | 2–4 % (original BIOS only) | medium | only for the original BIOS; the HLE BIOS already avoids it |
| 6 | **Native `CpuSet` copy**: a native fill was tried and gave nothing; copies were not tried | 0–2 % | low | the dispatcher around it costs as much as the copy |
| 7 | **More Thumb fusions**: frequent pairs in the hot ROM blocks (load + add, compare + branch variants) | 1–3 % | low per pattern | every fused handler must reproduce flags and cycles exactly |
| 8 | **Smaller block headers** (12 → 8 bytes) or a smaller table | 0.5–1.5 % | low | fewer data-cache misses on dispatch |
| 9 | **Native translation of game-specific hot loops** (e.g. the IWRAM loop at `0x03005710`) | up to 4 % in Spyro | medium | helps one game only; the mixer is worth it because most games share it |
| 10 | **Dynamic recompiler (JIT)**: generate RISC-V code per block | large (2× or more for the block share) | very high | `SelfTest/jit_spike` shows it is feasible: generated code runs at full speed. Publishing code costs about 7 µs for a single cache line and about 12 µs for a whole 16 KiB batch at once, so blocks should be published in batches. It needs space for generated code: see [JIT and internal RAM](#jit-and-internal-ram) |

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

Other games take about 30 ms per frame, so they need 1.8× overall to reach
16.74 ms. This section works out whether a JIT can deliver that within the
memory the firmware has. Figures marked *assumed* are estimates, not
measurements.

**Speed-up the JIT must reach.** Assume the 30 ms games split their time like
Spyro: 70 % blocks (21 ms) and 30 % events (9 ms). The JIT speeds up blocks by
a factor k and leaves events alone.

| goal | needs | k with today's events | k if #1 and #2 save 2 ms of events |
| --- | --- | --- | --- |
| benchmark at 16.74 ms | blocks ≤ 7.7 ms | **2.7×** | 2.2× |
| in game (presenting costs about 2.1 ms per emulated frame) | blocks ≤ 5.6 ms | **3.7×** | 2.8× |

These factors apply to *all* block time, not just a hot subset. Before
building anything, run the block profiler on one or two of the 30 ms games
to check the 70/30 assumption.

**Code size per guest instruction.** The hand-written mixer turns 22 guest ARM
instructions into about 200 RISC-V instructions, slow paths included. That is
about 9 per guest instruction, even with guest registers held in host
registers. A general translator also needs exact cycle counts, flags and calls
into the memory handlers (`lui`+`addi`+`jalr`, since flash is out of `jal`
range). *Assumed:* 8–12 host instructions, so **30–40 bytes per guest
instruction** with compressed instructions.

**How much code needs translating.** In 30 s the pool never filled (0
flushes, see [Block cache](#block-cache)). So everything Spyro built after its
last flush is under 32768 guest instructions, which is ≤ 1.1–1.3 MB of
generated code. How much of that is hot has not been measured. *Assumed:* 4–8
k guest instructions, or **140–320 KB of generated code**, to cover nearly all
block time.

**What internal RAM offers today.**

- While a game runs, only about 8 KB of L2MEM stays free, the largest block
  7 KB (Spyro, 55dbb81). The largest piece before IWRAM is allocated is 38 KB.
- The 31 KB given here earlier counted the slow LP SRAM too, which is no place
  for generated code. The `heap game` log line now shows L2MEM separately.
- 8 KB is room for about 200–270 guest instructions, a few percent of the
  assumed hot set.
- The [IRAM limit](#constraints) does **not** apply to a JIT buffer.
  - It concerns code linked into the bootloader's range, which runs without
    the instruction cache being emptied.
  - Generated code is published with an explicit instruction-cache invalidate
    (`jit_publish()`), so any `MALLOC_CAP_EXEC | MALLOC_CAP_INTERNAL` heap
    block in L2MEM works. These flags can also return LP SRAM, and
    `MALLOC_CAP_EXEC` can't be combined with `MALLOC_CAP_DMA`: check the
    address of the block.

**Verdict with internal RAM only: not enough for 30 ms games.** 8 KB is too
little even for a useful hot tier, that is, translating the hottest blocks and
leaving the rest to the block cache. A hot tier first needs more room (below).
Its gain is *share of block time covered × (1 − 1/k)*. Example: the top 1000
guest instructions cover 50 % (*assumed*) and k = 3. Then the JIT saves
21 × 0.5 × 0.67 ≈ 7 ms, and a 30 ms game goes to about 23 ms. That is clearly
faster, but not full speed.

**Ways to get more room**, cheapest first:

1. **Smaller L2 cache** (`CONFIG_CACHE_L2_CACHE_128KB`).
   - ESP-IDF takes the L2 cache from the top of the 768 KB internal RAM
     (`SRAM_HIGH_SIZE = 0x80000 − L2 size` in `memory.ld.in`). 256 → 128 KB
     gives 128 KB more upper RAM, enough for about 3.5–4 k guest
     instructions.
   - Cost: the L2 caches flash code and all PSRAM data: ROM, EWRAM, and the
     block table and pool (448 KB).
   - A JIT replaces most of the table and pool traffic, which partly makes up
     for the smaller cache.
   - **Testable now** with one benchmark run and no code change. It measures
     what the smaller L2 costs the current build.
2. **Generated code in PSRAM.**
   - For chip rev < 3 with `CONFIG_ESP_SYSTEM_MEMPROT=n`,
     `cpu_region_protect.c` sets no PMP entry over the PSRAM window
     (0x48000000–0x4c000000). PMA entry 13 marks that window RWX. So
     machine-mode code can execute there; flash XIP from PSRAM relies on the
     same path.
   - Space is not a problem then (14 MB free).
   - Cost: every L1 I-cache miss goes to the 256 KB L2, and on an L2 miss to
     PSRAM (≥ 24 host cycles per line). It only pays off if the hot code
     stays in L2.
   - **Not tested.** `jit_spike` only used internal RAM. Next step: run the
     spike's tests with a `MALLOC_CAP_SPIRAM` buffer and check whether
     `esp_cache_msync` also writes the L2 back for code. Then measure the
     8-instruction loop with a warm L2 and with a cold one.
3. **Two tiers.** Keep the hottest blocks in internal RAM (8 KB, or about 136 KB
   with option 1) and the rest in PSRAM. Profile counts from the block cache
   decide which blocks get promoted.

**Missing measurements**, all from the existing block profiler:

- the time split for one or two 30 ms games;
- the cumulative share of block time against guest instructions, sorted by
  heat (for example 500 / 1 k / 2 k / 4 k / 8 k instructions). This curve
  tells how much internal RAM a hot tier needs.

Then each option's gain can be computed from the formula above instead of
assumed.

## Known deviations

- **Fused Thumb pairs.** Compare + branch and the two extension shifts each
  run as one handler. An event that falls due after the first instruction
  of a pair is processed only after the second. Event times stay exact.

- **Native mixer and event order** (PR review point 137). The native mixer
  checks events only on backward branches. An event that falls due inside
  a loop iteration is processed a few instructions later than the
  interpreter would. Event times stay exact, but the order relative to the
  mixer's stores can differ: with and without the native mixer the sound
  checksum differs (`b71d32ec` vs. `5282713e`). Exact behavior would need
  exits at every instruction where an event can fall due, which costs much
  of the mixer's gain.
- **Block cache vs. pure interpreter.** Even without the native mixer the
  final machine state differs from the interpreter's (`41982fc0` vs.
  `c17121a0`). The cause is not found yet. Since a679f77 the result no
  longer depends on the cache organization, which narrows the search to a
  systematic difference in handlers or exits.

## Constraints

- **IRAM limit.** Code in internal RAM must end below `0x4ff28ed0`. The
  ESP32-P4 rev < 3 bootloader runs code there, and ESP-IDF starts the app
  without emptying the instruction cache (`RetroMetro/iram_limit.ld` checks
  this at link time). Less than 1 KB is left; new hot code goes to upper
  RAM with `MGBA_HOT_HIGH`.
- **Internal heap.** IWRAM (32 KB) must stay in internal RAM. When a game
  starts, the largest free internal block before IWRAM is allocated is
  38 KB. While the game runs, about 8 KB of L2MEM stays free (largest block
  7 KB). The internal heap's free size also counts LP SRAM, which is too slow
  for hot data: allocate with `MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA`.
- **PSRAM.** Plenty of space (14 MB free), but every access that misses the
  caches costs about 24 host cycles or more.
- **Power.** Without its own power supply the board browns out under load,
  and the gamepad and Wi-Fi drop (see README).
