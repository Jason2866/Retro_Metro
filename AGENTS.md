<!--
SPDX-FileCopyrightText: 2026 Retro_Metro contributors
SPDX-License-Identifier: MIT
-->

# Retro_Metro: guide for AI coding agents

Retro_Metro is a retro game console for the **Espressif ESP32-P4-Function-EV-Board**: an EmulationStation-style launcher and emulators for 11 console and computer systems and six arcade games, which reads games from a microSD card. It is C and C++ on ESP-IDF with FreeRTOS and LVGL, built with PlatformIO (pioarduino).

This repository is a fork of `adafruit/Adafruit_Retro_Metro`. Work happens on the branch `esp_p4_board`. For users, see [README.md](README.md).

## Rules

- **Commit, push, tag and release only when the user asks for it.**
- **Flash a connected board only when the user asks for it.** After a test or benchmark firmware, flash the normal `esp32_p4_ev` firmware again and check that it starts.
- Never add games, BIOS files, scraped art or screenshots of commercial games to the repository.
- Repository documents, code comments, commits, pull requests and release texts are in English. Answer the user in their own language.
- Say what you tested and where (computer, emulator or board), and what you didn't test.

## Build

```sh
pio run -e esp32_p4_ev              # firmware
pio run -e esp32_p4_ev -t upload    # flash it
pio run -e esp32_p4_ev_bench        # GBA benchmark firmware, see GBA_PERFORMANCE.md
pio run -e esp32_p4_ev_400mhz       # CPU at 400 MHz, outside the specification: never for releases
```

If `pio` isn't in the PATH, it is `~/.platformio/penv/bin/pio`. The result is `.pio/build/esp32_p4_ev/firmware.factory.bin` (everything, for offset 0x0) and `firmware.elf` (for decoding crashes).

Traps:

- **Releases build `default_envs` of `platformio.ini`:** keep it at `esp32_p4_ev`. A default for one computer goes into `platformio_local.ini`, which git ignores. Name the environment with `-e` when it matters.
- **`sdkconfig.defaults` doesn't reach an existing `sdkconfig.esp32_p4_ev`** (git-ignored). Change the value there too, or delete that file so that it is generated again. Check with `grep` before you trust a build.
- **A new source file isn't compiled** until `.pio/build/esp32_p4_ev/CMakeCache.txt` is deleted.
- **After changing the chip revision setting**, delete `.pio/build/<env>` and `sdkconfig.<env>`, or the link fails (`_bss_start_low undefined`).
- The firmware is for P4 chips **before revision 3** (`CONFIG_ESP32P4_SELECTS_REV_LESS_V3`, `REV_MIN_1`). Keep that. An image for revision 3 prints nothing at all on such a chip, which looks like a console problem: run `esptool chip-id` first.
- The link stops on purpose if code in internal RAM reaches the bootloader's (`RetroMetro/iram_limit.ld`). Move code to flash.
- Component versions are pinned in `RetroMetro/idf_component.yml`. Don't raise them in passing.

## Layout

| Path | Content |
|---|---|
| `RetroMetro/main.cpp` | the console: startup, tasks, display, game loop on the board |
| `src/hal/` | contracts that don't depend on the board: display, blit, storage, input, audio, touch, network |
| `src/boards/esp32_p4_ev/` | display, touch, audio, storage and network of the EV board |
| `src/boards/metro_p4/` | the Adafruit Metro ESP32-P4. **USB input and the blitter in here are used by the EV board too** |
| `src/machines/rm_machine.h` | one interface for every system; `rm_machine.cpp` has the table |
| `src/machines/<system>/` | a system's adapter (`rm_*.c/.cpp`); `core/` is the vendored emulator |
| `src/cpu/` | CPU cores for the arcade games |
| `src/game/` | the game loop: pacing, in-game menu, saves; also runs on a computer |
| `src/launcher/` `src/theme/` `src/video/` | the launcher (LVGL), themes, scaling and bezels |
| `src/catalog/` `src/rom/` | the card scan, `gamelist.xml`, the ROM loader |
| `src/input/` | gamepads, keyboard, button mapping, Bluetooth host |
| `src/net/` `src/settings/` | Wi-Fi, web page, scraper; settings |
| `components/lvgl/` | vendored LVGL with local patches: see [LVGL_PATCHES.md](LVGL_PATCHES.md) before you change or update it |
| `extras/bt_controller_esp32/` | firmware of its own for the optional ESP32 Bluetooth radio |
| `extras/tools/` | programs for the computer: tests, preview, converters |
| `SelfTest/` | Arduino sketches, one per part, and the GBA JIT's test |

Many comments cite `DEVNOTES #n`, notes that this fork doesn't have. They are in the repositories that the code came from, with numbers of their own:

- the arcade games, `src/cpu/`, `src/arch/`, `src/hal/arcade_*` and the NES core: [Adafruit_Arcade_Machines](https://github.com/adafruit/Adafruit_Arcade_Machines/blob/main/extras/DEVNOTES.md)
- everything else: [Adafruit_Retro_Metro](https://github.com/adafruit/Adafruit_Retro_Metro/blob/main/extras/DEVNOTES.md)

They describe the original boards, so check what they say before you apply it here.

## How it runs

- **Core 1:** the launcher (`rm_launcher`, priority 1) and the game (`rm_game`, priority 5).
- **Core 0:** presenting frames (`rm_present`), audio (`rm_audio`), USB, touch, card scan, network, Bluetooth UART, and drawing for the Genesis (`md_render`).
- `rm_net` can keep core 0 busy. The task watchdog restarts the board when core 0 has no idle time for 10 s.
- **The screen** is drawn at 1280x720 and scaled by the PPA to the panel's 1024x600. Pixels are RGB565.
- **Sound** is 32 kHz mono from the cores through a ring buffer to the ES8311.
- **Memory:** internal RAM is scarce (roughly 115 KB free in the launcher, 50 KB in a GBA game); PSRAM has 32 MB. Put large buffers and the stacks of slow tasks in PSRAM. The game task's stack stays in internal RAM for speed. Buffers that go to drivers such as I2C must be in internal RAM.
- **GBA** games run only through a translator to RISC-V (JIT) in the firmware. On a computer, an interpreter takes its place.
- **Files:** the card is `/sdcard`. Saves, settings and caches are in `/sdcard/retro_metro`; see [extras/SD_CARD_LAYOUT.md](extras/SD_CARD_LAYOUT.md).

## Code

- Formatting is `.clang-format` (tabs, 120 columns). The PlatformIO build has it set to write, for `RetroMetro`, `src` and `components`: look at `git diff` after a build.
- Every file needs its license: an SPDX header, or an entry in `REUSE.toml`. The vendored cores have licenses of their own, some of them non-commercial. Check a license before you take over code, and ask the user if it is unclear.
- Change files in a `core/` folder only if there is no other way, and record it in that folder's `VENDORED.md`.
- Comments say why something is as it is. Keep them true when you change the code.

To add a system: an adapter with an `rm_machine_t`, its line in `src/machines/rm_machine.cpp`, the folder and file types in `src/catalog/rm_systems.cpp`, its button names in `src/input/rm_controls.cpp`, and the core in the build scripts of `game_host`, `game_test`, `game_runner_test` and `launcher_host`.

## Test

Start with the fastest test that can find the fault:

| Test | For |
|---|---|
| `extras/tools/game_host/build.sh`, then `game_host ROM --system ID` | a core on the computer: picture, sound, `--state-test`, `--restart-test`. Has every system |
| `extras/tools/launcher_host/build.sh` | the launcher in a window (needs SDL2 and jpeg-turbo) |
| `extras/tools/game_test ROM.nes`, `game_runner_test ROM.nes`: `build.sh`, then the program | the game loop, in-game menu and saves; the second with real threads, under ThreadSanitizer |
| `extras/tools/audio_ring_test`: `build.sh`, then `audio_ring_test` and `audio_ring_test_tsan` | the sound's ring buffer |
| `extras/tools/settings_test`, `gba_resample_test`, `catalog_job_test <card folder>`: `build.sh`, then the program | these parts |
| `python3 SelfTest/gba_jit_sim/run.py` | after **every** change to the GBA CPU, block cache, JIT or mixer: see its [README](SelfTest/gba_jit_sim/README.md) |
| `extras/tools/emulator_test.py` | the real firmware without a board: does it boot, do games start? See [extras/EMULATOR_TEST.md](extras/EMULATOR_TEST.md) |
| the board | speed, sound, Wi-Fi, Bluetooth, USB hubs |

- `game_host --state-test` differs in the first frame for `snes`. That is the "1 frame delay" setting; with `--set game.snes_late=0` it passes. Arcade games have no save states.
- `game_test` and `game_runner_test` build `game_host`'s cores first, in the same folder: don't build them at the same time.
- Performance is only measured on the board. Results and methods are in [GBA_PERFORMANCE.md](GBA_PERFORMANCE.md) and [JIT_EVALUATION.md](JIT_EVALUATION.md).

## The board

- **Console:** the CP2102N USB port at 115200 baud, on macOS usually `/dev/cu.SLAB_USBtoUART`.
- **Reset over serial:** open the port, then hold RTS (EN low) with DTR false for **1 s**. 200 ms does nothing. Opening the port without the pulse can leave the board hanging. Keep one session open for the whole measurement.
- ESP-IDF logs errors only. The firmware's own `printf` lines come every few seconds.
- **Power:** use the board's own supply. From a computer's port alone the voltage drops when Wi-Fi transmits, and gamepads disconnect.
- **Flash layout** (`partitions/default_16MB.csv`): one app of 10 MB, and behind it `nvs` and a file system partition (`storage`) that isn't used yet. `nvs` has the Bluetooth pairing, the Wi-Fi network and the board's settings (`src/boards/rm_board_store.cpp`). Writing `firmware.factory.bin` at 0x0 leaves it alone. Up to v0.7.1, `nvs` was at 0x9000 and there were two app partitions: coming from there, the pairing is lost once.
- **Writing to the flash needs a stack in internal RAM.** The launcher and `rm_net` have theirs in PSRAM: use `hal_board_store_write()`.
- **Restarts with 120 MHz flash** work only because the bootloader's header says DOUT (`extras/bootloader_dout.py`). Without it the board hangs after every software or watchdog reset.
- **Bluetooth radio:** an ESP32 on header J1. If it gets 3.3 V from J1, unplug that wire before you connect the ESP32's own USB. J1 pin 2, next to pin 1, has 5 V. See [its README](extras/bt_controller_esp32/README.md).

### Find a crash

There is no core dump. Record the serial log while it happens, before any reset, and decode `MEPC`, `RA` and the stack with the `firmware.elf` of the same build:

```sh
~/.platformio/packages/toolchain-riscv32-esp/bin/riscv32-esp-elf-addr2line -pfiaC \
  -e .pio/build/esp32_p4_ev/firmware.elf <addresses>
```

Decode first, then look for causes. An example: restarts while scraping looked like Bluetooth or the power supply. It was the task watchdog, since checking P-384 certificates took 7 s each without `CONFIG_MBEDTLS_ECP_NIST_OPTIM`.

## Pull requests and releases

- Pull requests go to `esp_p4_board` in this fork (`origin`), not to Adafruit (`upstream`). They are merged by squash, with the subject "Title (#n)".
- CodeRabbit reviews after a push, until its limit is used up. Check each finding against the code.
- A pull request stacked on another one conflicts once the first is squash-merged. Merge `esp_p4_board` into it.

A release, when the user asks for it:

1. Change the version in `src/Retro_Metro.h`, `library.json`, `library.properties` and `extras/tools/launcher_host/main.cpp`. Commit "Bump vX.Y.Z" on `esp_p4_board` and push.
2. Push the tag `vX.Y.Z`. The workflow builds the firmware and creates the release. Don't create it by hand.
3. When the workflow is done, add the changes that matter to players to the release text, between "Flash it" and "What's Changed". In the first release after v0.7.1, mention that a paired Bluetooth controller has to be paired again once.

## Decisions and open points

As of 2026-12-29, v0.5.0. Check these against the code before you rely on them.

Decided:

- **No JIT for the other cores:** drawing takes the time there, not the CPU ([JIT_EVALUATION.md](JIT_EVALUATION.md)).
- **No LTO build, no crash reports in flash, no on-screen keyboard** for the Spectrum.
- **"Faster, 1 frame delay"** (`game.snes_late`) stays on by default until more games have been tried.

Open:

- **USB hubs** work through a workaround: full speed only, and a linker wrap of `hcd_port_command` (`src/boards/metro_p4/gamepad_metro_p4.cpp`). After an update of ESP-IDF or `espressif/usb`, check whether [esp-usb #689](https://github.com/espressif/esp-usb/issues/689) is solved, and then remove it. Not tested on the Metro P4.
- **SNES:** one crash when quitting Super Mario Kart, never recorded. Not seen again since the save state fix in #23, which is the likely cause but not proven.
- **ZX Spectrum:** later levels of 48K tape games were never played up to their loading. Not included: +2A/+3, Pentagon, disks, saving to tape, the snow effect.
- **Bluetooth:** only the DualSense. No Bluetooth keyboards.
- **GBA:** few games have been played on the board since the translator became the only way to run them.
