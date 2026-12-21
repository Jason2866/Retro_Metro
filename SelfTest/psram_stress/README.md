# PSRAM stress test (ESP-IDF)

Checks whether the PSRAM is reliable at the 200 MHz the IDF runs it at (the
console firmware runs it at 160 MHz on chips below rev v1.0, see below). It is a standalone application and does not touch the console firmware.

**Result: it depends on the chip.** Chip rev v0.1 fails at 200 MHz, chip rev
v1.0 has shown no error so far (see [Chip rev v1.0](#chip-rev-v10)). At 250 MHz
v1.0 passed this test but failed in the console firmware (see
[250 MHz](#250-mhz-on-chip-rev-v10)): a clean run here does not prove a clock
safe.

## Chip rev v0.1

On an ESP32-P4 Function EV Board (chip rev v0.1, 2026-12-16, 35 to 40 C) random
cache lines were read wrong under load.

- One byte lane of the line, byte 3 and less often byte 2 of every word, holds
  the byte of the *next* word. This was checked word by word for two lines, 40
  of 40 words.
- Most of these lines read correctly when fetched again, so the memory was right
  and the read slipped.
- Three minutes of load test at the driver's settings gave 4 bad lines.

**160 MHz had none.** Hysteresis on the strobe (DQS) inputs makes the fault much
more frequent, which points at the strobe and tells good settings from lucky
ones. Bad lines in 40 s each:

| setting | misread | stored wrong |
| --- | --- | --- |
| 200 MHz, hysteresis | 42 | 31 |
| 200 MHz, hysteresis, DQS phase 2 step 11 | 46 | 60 |
| 160 MHz, hysteresis | 0 | 0 |
| 160 MHz | 0 | 0 |

The margin grows as well: from 9 good steps next to the chosen one at 200 MHz to
12 at 160 MHz, in the worse direction. Sequential throughput drops by 16 %. The console
firmware therefore runs the PSRAM at 160 MHz on chips below rev v1.0
(`src/boards/rm_psram_clock.h`).
80 MHz was not measured, and longer runs at 160 MHz are still to be done.

A rerun on 2026-12-20 (40 to 41 C) gave the same picture with more errors:
in 80 s, 200 MHz with hysteresis had 208 misread and 483 stored wrong lines,
the driver's settings 2 misread, and both 160 MHz settings none.

At 200 MHz without hysteresis, switching off splicing, longer CS times, other
strobe phases and a strobe pull-down gave 0 to 3 misread lines per 40 s, too few
to call any of them a remedy. A stronger drive on the P4's PSRAM pins (2 and 3
instead of the reset value 0, all 20 pins) made no difference either. On reads
the PSRAM chip drives the lines, and the driver already sets it to its
strongest output (25 Ohm).

The read timing the driver picks is not the cause: it was the same in 30 of 30
resets and sits 9 or more steps from the nearest setting that fails.

## Chip rev v1.0

A second board (chip rev v1.0, 2026-12-20, 29 to 35 C) had **no error in any
setting**, 200 MHz with hysteresis included. After 9 rounds, 360 s and about
22.7 GB per setting:

| setting | misread | stored wrong |
| --- | --- | --- |
| 200 MHz, hysteresis | 0 | 0 |
| 200 MHz, hysteresis, DQS phase 2 step 11 | 0 | 0 |
| 200 MHz, as the driver sets it | 0 | 0 |
| 160 MHz, hysteresis | 0 | 0 |
| 160 MHz | 0 | 0 |

At the v0.1 rate with hysteresis, about 900 bad lines would have been expected
in that time. The margin is wider too: 11 good steps next to the chosen one
(phase 0 step 13) at 200 MHz, 13 at 160 MHz, in the worse direction.

The console firmware therefore keeps the 200 MHz from chip rev v1.0 on
(`RM_PSRAM_FULL_SPEED_REV` in `src/boards/rm_psram_clock.h`). 200 MHz moves
about 19 % more data than 160 MHz (22678 against 19006 MB in the same time).
Not tested: more than one v1.0 board, and 40 C, which this chip only reached
with a finger on it.

## 250 MHz on chip rev v1.0

The IDF offers 250 MHz only from chip rev v3 on. A patched IDF
([tasmota/esp-idf v6.1.1.20261221-psram250](https://github.com/tasmota/esp-idf/releases/tag/v6.1.1.20261221-psram250))
drops that limit; the driver then runs the MPLL at 500 MHz with the 250 MHz
latencies (read 18 cycles). Not validated by Espressif on these chips.

The same v1.0 board (2026-12-21, 32 to 44 C) had **no error in any setting**
after 13 rounds, 520 s and about 37 GB per 250 MHz setting:

| setting | MB in 520 s | misread | stored wrong |
| --- | --- | --- | --- |
| 250 MHz, hysteresis | 37419 | 0 | 0 |
| 250 MHz, as the driver sets it | 37420 | 0 | 0 |
| 250 MHz, no read splice | 36266 | 0 | 0 |
| 250 MHz, phase 2 step 11 | 37416 | 0 | 0 |
| 250 MHz, hysteresis, phase 2 step 11 | 37422 | 0 | 0 |
| 200 MHz with the 250 MHz latencies | 31246 | 0 | 0 |
| 200 MHz with the 250 MHz latencies, hysteresis | 31240 | 0 | 0 |

250 MHz moves about 14 % more data than 200 MHz with its own latencies (72.0
against 63.0 MB/s) and 36 % more than 160 MHz. The margin is smaller: under load
7 good steps next to the chosen one (phase 0 step 14) in the worse direction,
against 11 at 200 MHz. Not tested: more than one board, above 44 C.

**The console firmware failed at 250 MHz on the same board.** Within about 30
minutes of a GBA game (Spyro – Season of Ice) it crashed twice and the game hung
once; at 200 MHz the same game ran without a fault. One crash was a misread of
the GBA block cache in PSRAM with the v0.1 signature: byte 1 of each word held
byte 1 of the next word.

| word | stored | read |
| --- | --- | --- |
| handler (`_ThumbInstructionLDRB1`) | 0x4ff0**ef**28 | 0x4ff0**79**28 |
| opcode | 0x0000**79**f9 | 0x0000**f3**f9 |
| next handler (`_ThumbInstructionMOV1`) | 0x4ff0**f3**00 | — |

In the console the display DMA, SD card, USB and Wi-Fi use the PSRAM next to
the emulator; this test does not load it that way. The console firmware
therefore stays at 200 MHz.

## Run it

    cd SelfTest/psram_stress
    pio run -e p200 -t upload -t monitor

`-e p80` builds the same test for 80 MHz, `-e p250` for 250 MHz with the
patched IDF and the Tasmota platform (its IDF 6.1 needs GCC 15.3). This replaces the console firmware on
the board. The log goes to UART0 (GPIO 37/38) at 115200 baud.

The build is for chip revs below v3 (`CONFIG_ESP32P4_SELECTS_REV_LESS_V3`). On a
chip of another revision the image prints nothing at all; `esptool chip-id`
shows the revision. After changing that setting, delete `.pio/build/p200` and
`sdkconfig.p200`, or the link fails.

## Reading the report

1. **margin**: one row per strobe phase and byte of the word, one column per
   delay step. `.` is good, `x` has errors, `O` is the setting in use.
2. **round**: a table after every round of about five minutes, added up since
   the start. `misread` lines were good when fetched again, `stored` ones were
   not.

The load is both cores writing back and fetching lines in random order, plus DMA
copies. Display, USB, Wi-Fi and SD are not running.
