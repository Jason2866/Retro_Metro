# JIT spike: generated RISC-V code in internal RAM (ESP-IDF)

A feasibility test for a GBA dynarec (see GBA_PERFORMANCE.md). It writes RISC-V
instructions into a buffer in the ESP32-P4's internal RAM at run time, runs
them, and measures what that costs. It is a standalone application and does not
touch the console firmware.

**Result: feasible.** All checks passed in three runs on an ESP32-P4 Function EV
Board (chip rev v0.1, 360 MHz, 2026-12-16). Chip rev v3 and later is untested.

| measurement | result |
|---|---|
| patched code, no sync | 20000 of 20000 stale |
| patched code, `fence.i` only | 20000 of 20000 stale |
| patched code, cache sync only | 0 of 20000 stale |
| patched code, cache sync + `fence.i` | 0 of 20000 stale |
| written on core 0, run on core 1, with or without `fence.i` there | 0 of 20000 stale |
| publish 64 / 1024 / 16384 bytes | 2482 / 2576 / about 4220 cycles |
| of which `fence.i` | 525 cycles |
| call + return | 11 cycles |
| 8-instruction loop, generated vs. compiled C | 8.04 vs. 8.04 cycles per pass |

Generated code runs at full speed. Publishing costs about 7 us for
one cache line and only 12 us for 16 KiB, so a dynarec should publish blocks in batches, not one
by one.

## Run it

    cd SelfTest/jit_spike
    pio run -e esp32_p4_ev -t upload -t monitor

This replaces the console firmware on the board; flash that again afterwards
from the repository root. The report starts about 1.5 s after reset and prints
once, so press reset if the monitor attached too late.

## What makes it possible

- **Executable memory.** With `CONFIG_ESP_SYSTEM_MEMPROT=n`, which the console
  firmware already sets, internal RAM (L2MEM) is mapped RWX and its heap has
  `MALLOC_CAP_EXEC`. With it on, allocation fails; the build stops with an error.
  Ask for `MALLOC_CAP_EXEC | MALLOC_CAP_INTERNAL` only: the heap refuses EXEC
  combined with `MALLOC_CAP_DMA` or `MALLOC_CAP_8BIT`.
- **Publishing code.** The P4 has separate L1 instruction and data caches in
  front of internal RAM. New code sits in the data cache, so `jit_publish()`
  does three things:
  1. write the data cache back to L2MEM,
  2. invalidate the range in both cores' instruction caches,
  3. run `fence.i`, which drops what this hart has already fetched.

  `esp_cache_msync(C2M | INVALIDATE)` covers 1 and 2. It also invalidates the
  data cache, so the buffer must own whole 64-byte lines.
- **Calls into C.** Flash is out of `jal` range from L2MEM, so calls go through
  `lui` + `addi` + `jalr`.

## Reading the report

`PASS`/`FAIL` lines decide the verdict on the last line. `info` lines are
measurements. If the board resets partway, generated code trapped: the last
`--` heading names the test.

| section | question it answers |
|---|---|
| generated code runs | Do a leaf function, a call into C and a loop work? |
| patching code in place | Which sync steps are needed? Only "cache sync + fence.i" must be 0 stale; the others show what happens without a step. |
| code cache | Does filling, flushing and refilling 16 KiB work? |
| core 0 to core 1 | Can one core generate code for the other? |
| GBA mixer loop | How much faster is code by hand than the JIT's? |
| cost | Cycles to write and publish a block, and generated vs. compiled loop speed |

0 stale results for a shorter sync would not prove that step unnecessary. It
only means this test did not catch it.

## The GBA mixer loop

A block profiler, which is gone since games only run translated, found
one ARM loop at the top in Spyro: Season of Ice: the sample loop of the MP2K
sound mixer. `arm_mixer_native.S` in the firmware's mGBA core is that loop
translated by hand, one guest instruction after the other, with exact guest
cycle counts and an event check on every backward branch. The block cache runs
it wherever IWRAM holds exactly that loop. `mixer_bench.cpp` compares it with
the same loop as the firmware's own core, linked in through `gba_core`, runs it
otherwise. That was the interpreter when the numbers below were measured. Now it is
the JIT's translation, so the test prints smaller factors.

Host cycles per mixed sample, at pitch 1.00, sample in ROM:

| guest cycles between events | caches | interpreter | native | factor |
|---|---|---|---|---|
| none | warm | 1546 | 67 | 23.1 |
| none | cold | 1764 | 89 | 19.7 |
| 500 | warm | 1560 | 94 | 16.6 |
| 500 | cold | 1776 | 117 | 15.2 |
| 100 | warm | 1619 | 210 | 7.7 |
| 100 | cold | 1856 | 231 | 8.0 |

Run again on 2026-12-23 (chip rev v1.0) with the mixer that ends at exactly the
same instruction as the interpreter: all checks passed. Without events the factor is
24.2 (warm). With events it is lower than above: 6.0 at 500 cycles and 1.6 at 100.
That run was still against the interpreter. In the console firmware most of these runs
start from the JIT's code.

Registers, flags, guest cycles and mixed samples were identical in all 60 cases:
three pitches, a sample that ends, samples across a 64 KiB border, in a ROM
mirror, past the end of the ROM, in EWRAM and in IWRAM. With a fault put into an
earlier version of the translation on purpose, every case failed, so the
comparison does notice.

Limits: the event handler is a stub, and sample data does not come through the
SD page cache. Other loops will gain less: this one is arithmetic with few
memory accesses.

## What it does not answer

- How fast translated code would be in general: one loop is not a game, and
  Thumb code in ROM was not tried.
- Whether enough internal RAM is left in the console firmware.
  GBA_PERFORMANCE.md has the figures. The one this test prints is for a
  nearly empty application.
