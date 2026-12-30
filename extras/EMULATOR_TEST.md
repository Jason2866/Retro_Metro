<!--
SPDX-FileCopyrightText: 2026 Retro_Metro contributors
SPDX-License-Identifier: MIT
-->

# Testing the firmware in the emulator

`extras/tools/emulator_test.py` runs the real `esp32_p4_ev` firmware in Espressif's [esp-emu](https://github.com/espressif/esp-emulator), without a board. It answers: does the firmware boot to the launcher, and do games start? It presses keys, touches the panel and saves screenshots.

This guide is for people and for AI coding agents. [Rules for AI agents](#rules-for-ai-agents) has what agents need in addition.

## Set up once

1. Install esp-emu ([instructions](https://github.com/espressif/esp-emulator#install)). `esp-emu --version` must work; this was tested with 1.7.0.
2. Clone the emulator's repository, outside this one. The script uses its Python tools, which the program doesn't include:

   ```sh
   git clone --depth 1 https://github.com/espressif/esp-emulator ~/esp-emulator
   export ESP_EMULATOR_REPO=~/esp-emulator
   ```

3. Build the firmware once: `pio run -e esp32_p4_ev`. This also installs the chip ROM that the emulator needs. If `pio` isn't in the PATH, it is `~/.platformio/penv/bin/pio`.

On Linux, install `dosfstools` and `mtools` too. The script has only been run on macOS so far.

## Run a test

From the repository's root:

```sh
# the last build: does it boot?
extras/tools/emulator_test.py

# do games start? Each --rom is a run of its own, side by side
extras/tools/emulator_test.py --rom nes=/path/Foo.nes --rom "gba=/path/Bar Baz.gba"

# another firmware, for example a release's
extras/tools/emulator_test.py --firmware /path/firmware.factory.bin --rom nes=/path/Foo.nes
```

`nes` and `gba` are folder names from the [system table](SD_CARD_LAYOUT.md#system-folders). No games are included; ROM files are only read. A set of runs takes about a minute.

| Option | Meaning | Default |
|---|---|---|
| `--firmware FILE` | the merged image, not `firmware.bin` | `.pio/build/esp32_p4_ev/firmware.factory.bin` |
| `--rom SYSTEM=FILE` | start this game; repeatable | none: boot only |
| `--steps "..."` | what to press and when to take pictures | see below |
| `--out FOLDER` | where the results go; must not exist yet | a new temporary folder |
| `--timeout N` | real seconds that a run may take | 90 |
| `--jobs N` | emulators at a time | half the CPU cores, at most 4 |

## Read the result

```
results: /tmp/retro_metro_emu_out_x
ok   1_nes: 60.1 frames/s emulated, 60.1 shown
FAIL 2_arcade: the game didn't start (see the pictures)
```

The exit code is 0 if every run is `ok`, else 1. Each run has a folder in the results:

| File | Content |
|---|---|
| `console.log` | what the firmware printed: look here first |
| `*.png` | the screenshots, 1024x600 |
| `emulator.log`, `board.log` | messages of the emulator and of the simulated parts |
| `sound.wav` | the sound output |

`ok` means that the launcher got ready, all steps were done, no crash message was printed and the game reported its frame rate. **It doesn't mean that the picture is right: look at the screenshots.** One black picture can be a fade between two scenes; compare it with the next.

| `FAIL` message | What to do |
|---|---|
| `crashed: ...` | see [Find a crash](#find-a-crash) |
| `the launcher wasn't ready after N s` | the firmware hangs or doesn't boot: read the end of `console.log`. Check that the image is a complete `firmware.factory.bin` |
| `the game didn't start` | the launcher shows the reason: open `game1.png`. Often it is the ROM, such as an arcade set with other file names |
| `the steps weren't done after N s` | the emulator was too slow: raise `--timeout` or lower `--jobs` |
| `the game reported no frame rate` | the game ran for less than about 10 s: add a later step |
| `esp-emu ended with code N` | read `console.log` and `emulator.log` |

These lines in `console.log` are normal here, since no Wi-Fi module is connected: `sdmmc_init_ocr ... 0x107`, `sdmmc_card_init failed`, `ESP-Hosted link not yet up`, `ESP-Hosted Wi-Fi init failed`.

## Your own steps

`--steps` takes a list of `SECONDS:WHAT`. The seconds are emulated time since the launcher was ready.

| Step | Does |
|---|---|
| `5:key:28` | presses a key for 120 ms |
| `5:key:4f:1500` | holds it for 1500 ms |
| `5:move:40:-10` | moves the USB mouse by 40 to the right and 10 up |
| `5:click:1` | presses its left button for 120 ms (2: the right one) |
| `5:click:1:1500` | holds it for 1500 ms, also while the mouse moves |
| `5:tap:512,300` | touches the panel at x,y |
| `5:shot:NAME` | saves `NAME.png` |

| Key | Code | Button |
|---|---|---|
| Enter | `28` | A |
| Esc | `29` | B |
| Space | `2c` | Start |
| Tab | `2b` | Select |
| Home | `4a` | the in-game menu |
| Up, down, left, right | `52` `51` `50` `4f` | D-pad |
| S, A | `16` `04` | X, Y |
| Q, W | `14` `1a` | L, R |

`--steps` replaces the default steps, so start the game yourself: the first A opens the system, the second starts the game. Leave 3 s between the two and end with a step at 28 s or later, so that the frame rate gets reported. This example starts a game, opens the menu and saves a state:

```sh
extras/tools/emulator_test.py --rom nes=/path/Foo.nes \
  --steps "3:key:28 6:key:28 12:key:4a 13:key:51 14:shot:menu 15:key:28 18:shot:saved 28:shot:end"
```

`console.log` then has `game: Saved to slot 1`. The card image is deleted after the run, and with it everything that was saved.

## Find a crash

There is no core dump. Take the addresses (`MEPC`, `RA`) from `console.log` and decode them with the `firmware.elf` **of the same build**:

```sh
~/.platformio/packages/toolchain-riscv32-esp/bin/riscv32-esp-elf-addr2line -pfiaC \
  -e .pio/build/esp32_p4_ev/firmware.elf 0x4ff01234 0x40012345
```

To see whether your change is the cause, run the same test with the last release's `firmware.factory.bin`.

## What needs the real board

- **Speed.** The emulator doesn't time instructions like the chip. Frame rates and ms per frame are only a sign that the game runs; never compare them or quote them as performance.
- **Sound quality.** esp-emu 1.7.0 plays the 32 kHz output at 48 kHz, so `console.log` reports about a third of the samples as missing. That is not a fault in the firmware.
- **Wi-Fi, Bluetooth, USB gamepads and USB hubs.** The script doesn't connect them.
- **Electrical matters** and chip details such as flash and PSRAM timing.

## Rules for AI agents

1. **When to use it:** after a change to the firmware's code or configuration, once it builds. Run the boot test, and a game on each system that the change touches.
2. **Build first.** The script doesn't build: it tests whatever image is there. Check that `firmware.factory.bin` is newer than your change. An existing `sdkconfig.esp32_p4_ev` keeps its old values when `sdkconfig.defaults` changes.
3. **ROMs:** ask the user where theirs are. Don't download commercial games, and never add ROMs or screenshots of them to the repository.
4. **Run all games in one call**, with several `--rom`, rather than one after the other. Don't raise `--jobs` above the default. Allow the command `--timeout` plus 30 s, times the number of batches (games divided by `--jobs`, rounded up).
5. **Open the screenshots** before you report that a game works. The exit code alone doesn't show a wrong picture.
6. **On `FAIL`**, read `console.log` and the pictures before you change code. Don't make a test pass by removing steps or by raising `--timeout` without a reason.
7. **Report** which image and games were tested, what failed, and that it was the emulator and not the board. List what wasn't tested. Make no claims about speed or sound.
8. **The emulator doesn't replace the board.** If the change concerns anything under [What needs the real board](#what-needs-the-real-board), say so. Flash a connected board only if the user asks for it.
