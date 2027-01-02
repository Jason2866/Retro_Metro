<!--
SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
SPDX-License-Identifier: MIT
-->

<p align="center">
  <img src="docs/images/bamboo-dojo.gif" width="800" alt="The Retro_Metro launcher with the Bamboo Dojo theme: Mochi the panda runs through a bamboo forest at night and opens a system with a flying kick">
</p>

# Retro_Metro fork for the Espressif ESP32-P4-Function-EV-Board

<p align="center">
  <img src="docs/images/bamboo-dojo-splash.png" width="32%" alt="Startup splash: Mochi practicing in front of the full moon">
  <img src="docs/images/bamboo-dojo-dojo.png" width="32%" alt="Systems view: Mochi at the training hut">
  <img src="docs/images/bamboo-dojo-kick.png" width="32%" alt="Mochi's flying kick when a system opens">
</p>
<p align="center"><em>The bundled <a href="#themes">Bamboo Dojo</a> theme, starring Mochi the kung fu panda (launcher preview on a computer)</em></p>

A multi-system retro game console with an EmulationStation-style launcher, for the Espressif ESP32-P4-Function-EV-Board.

Games come from a microSD card laid out like RetroPie's, with box art, screenshots and game details, which the console can also scrape over Wi-Fi. USB gamepads plug into the USB-A port. The launcher has themes, favorites, sorting, folders, save states, bezels around the game, and a web page for copying files to the card from a computer.

**Systems:** NES, Super Nintendo, Game Boy, Game Boy Color, Game Boy Advance, Sega Genesis / Mega Drive, Master System, Game Gear, PC Engine / TurboGrafx-16, Atari 2600, Sinclair ZX Spectrum (48K and 128K; needs its [system ROMs](extras/SD_CARD_LAYOUT.md#zx-spectrum)), Atari ST and STE (needs a [TOS](extras/ATARI_ST.md)), Commodore Amiga 500 (needs its [Kickstart](extras/AMIGA.md#kickstart)), and six arcade games (Pac-Man, Ms. Pac-Man, Galaga, Donkey Kong, BurgerTime, Space Invaders) from MAME ROM sets. The Atari ST and the Amiga are still prototypes.

## Hardware

Supported board:
- **Espressif ESP32-P4-Function-EV-Board**:
  - Bundled 7" 1024x600 MIPI-DSI display (EK79007, scaled from 1280x720 via PPA) with GT911 capacitive touchscreen
  - Onboard ES8311 audio codec + NS4150B speaker amplifier (MCLK 13, BCLK 12, LRC 10, DOUT 9, PA_CTRL 53)
  - Onboard microSD slot (4-bit SDMMC slot 0, power on GPIO 45)
  - Onboard ESP32-C6-MINI-1 Wi-Fi via ESP-Hosted (SDIO)
  - USB 2.0 High-Speed OTG port for USB gamepads (PS5 DualSense / DualSense Edge, DualShock 4, Xbox / XInput, and generic USB HID pads)
  - Optional: a board with an original ESP32 on header J1 as the Bluetooth radio, see [extras/bt_controller_esp32](extras/bt_controller_esp32/README.md)

### Power supply

Power the board from its own power supply, not only from a computer's USB port.

A computer's USB port doesn't supply enough current for the board, the display, Wi-Fi and a gamepad together. A gamepad with a battery, such as the DualSense, also charges from the board. When Wi-Fi transmits, for example while it joins the network at startup, the 5 V supply drops for a moment. The gamepad then disconnects from USB and doesn't come back by itself. The serial log shows `[usb] player 1 unplugged`.

With its own power supply, the gamepad stays connected. You can still connect a computer for uploading and for the serial log.

## Controls

- **USB Gamepads:** PS5 DualSense / DualSense Edge, DualShock 4, Xbox-style (XInput, including 8BitDo 2.4 GHz receivers in X mode), Retro-Bit, and generic USB HID gamepads.
- **Bluetooth:** a PS5 DualSense, with the optional ESP32 radio. Off by default; switch it on and pair in Controller settings.
- **ZX Spectrum games:** a USB or Bluetooth controller is the Kempston joystick, with nothing to set up. Most games ask how you want to play: choose Kempston there, or the D-pad does nothing. The controller also has the number keys and some letters. See [the buttons and how to start a game](extras/SD_CARD_LAYOUT.md#zx-spectrum-controller). It also [starts as a computer](extras/SD_CARD_LAYOUT.md#zx-spectrum-as-a-computer), to write and keep your own BASIC programs.
- **Atari ST and Amiga games:** the controller is the joystick or the mouse, **R** (R1) changes between them, and **L** (L1) puts in the next disk. Both also start as a computer, with the desktop or your own Workbench. See the guides for the [Atari ST](extras/ATARI_ST.md) and the [Amiga](extras/AMIGA.md).
- **USB Keyboards:** for the menus and games, and as the keyboard of the ZX Spectrum, the Atari ST and the Amiga, with an American or German layout. It works through a USB hub too, together with a controller.
- **Touchscreen (GT911):**
  - **Swipe Left / Right / Up / Down:** Navigate systems, game lists, and menus (natural vertical scrolling)
  - **Tap:** Open / Launch / Select (`A`)
  - **Tap bottom-left** or **2-finger tap:** Back (`B`)
  - **Tap top-right:** Main menu (`START`)
  - **Long press (> 650 ms):** Options / Favorites (`SELECT`)
  - **In-game (tap top-right or 2-finger tap):** Open in-game menu (`HOME`)

## Installing

[Install pioarduino](https://github.com/pioarduino/platform-espressif32)

### Build it

The pioarduino configuration targets the Espressif ESP32-P4-Function-EV-Board by default. Build and upload with:

```sh
pio run -e esp32_p4_ev
pio run -e esp32_p4_ev -t upload
```

## The SD card

See [`extras/SD_CARD_LAYOUT.md`](extras/SD_CARD_LAYOUT.md): one folder per system under `/roms` (`nes`, `snes`, `gb`, `gba`, `megadrive`, `atarist`, `amiga`, `arcade`, ...) with RetroPie's names and `gamelist.xml`, so RetroPie and Skyscraper folders copy straight over. Game Boy Advance games go in `/roms/gba` as `.gba` files or ZIPs containing one ROM. An optional real BIOS can go at `/bios/gba_bios.bin`; without it, GBA games use the built-in HLE BIOS. When it is there, **Game settings → Original GBA BIOS** switches between the two for the next game started. The built-in BIOS is faster, but a save state made with one BIOS often does not load with the other. The console keeps its settings, saves and a cache in `/retro_metro`.

After adding games, art, themes or bezels, **prepare the card on a computer**. It converts pictures in seconds that the board would convert slowly, or not at all:

```sh
extras/tools/launcher_host/build.sh
extras/tools/launcher_host/launcher_host /Volumes/<card> --prepare
```

`launcher_host` is also a preview of the console on a computer (macOS, SDL2): the same launcher and emulators, played with the keyboard or a gamepad.

## Themes

The launcher has a built-in look. More themes go in `/themes` on the card; pick one under START > User interface settings > Theme.

- **Desk of Ladyada** is included, in [`extras/themes/`](extras/themes). Copy its folder to `/themes/` on the card. It has an animated splash, a panning city and a mascot.
- **Bamboo Dojo** is included too: Mochi, a kung fu panda, in a bamboo forest at night. Same features, copied the same way; `extras/tools/make_bamboo_dojo_theme.py` draws it.
- **EmulationStation and Batocera themes** (Carbon, Pixel, Art Book Next, ...) convert with `extras/tools/theme_convert.py`. See [Themes](extras/SD_CARD_LAYOUT.md#themes) in `SD_CARD_LAYOUT.md`.
- **Making your own:** [`extras/THEMES.md`](extras/THEMES.md) covers every file and setting, and how to keep a theme fast on the board.

## Bezels

Artwork around the game, in Batocera's "decorations" layout, in `/bezels` on the card. None are included. Batocera sets copy straight over, and [The Bezel Project](https://github.com/thebezelproject)'s RetroPie packs convert with `extras/tools/bezel_convert.py`, which picks the bezels for the games on your card. See [Bezels](extras/SD_CARD_LAYOUT.md#bezels) in `SD_CARD_LAYOUT.md`.

## Layout

```
src/Retro_Metro.h              umbrella header; every sketch includes it first
src/hal/                       board-agnostic contracts (display, storage, input, audio, network)
src/boards/esp32_p4_ev/        the ESP32-P4-Function-EV-Board implementation
src/machines/<system>/         each system; core/ holds its vendored emulator (see its VENDORED.md)
src/cpu/                       CPU cores for the arcade machines
src/launcher/                  the launcher (LVGL)
src/catalog/ src/net/ ...      the card scan, Wi-Fi, scraper, web page, settings
RetroMetro/                    the console
SelfTest/                      one sketch per part
extras/tools/                  computer tools: preview, card preparation, theme and bezel converters, tests
extras/ATARI_ST.md             Atari ST games: copy protection, TOS versions, controls
extras/AMIGA.md                Amiga games: Kickstart, controls, changing disks, saving
extras/EMULATOR_TEST.md        testing the firmware in an emulator, without a board (for people and AI agents)
extras/themes/                 themes to copy to the card
```

## Licenses

The library's own code is MIT. Licensing is per file, recorded with [REUSE](https://reuse.software) in [`REUSE.toml`](REUSE.toml) and file headers, with the license texts in [`LICENSES/`](LICENSES). The exceptions:

- **The emulators keep their own licenses.** NES (nofrendo), Game Boy (gnuboy), PC Engine (PCE-GO) and Atari 2600 (Stella): GPL-2.0-only. Game Boy Advance (mGBA): MPL-2.0 (see [`src/machines/gba/core/LICENSE`](src/machines/gba/core/LICENSE)). Master System / Game Gear (SMS Plus): GPL-2.0-or-later, with an MIT Z80. Genesis (GwENESIS): GPL-3.0-or-later, with the Musashi 68000 and Marat Fayzullin's Z80 under **non-commercial** terms. ZX Spectrum (ESPectrum): GPL-3.0-or-later. Atari ST and Amiga: MIT, with a newer Musashi 68000 that is MIT too. SNES (snes9x): the **non-commercial** Snes9x license. Each core's `VENDORED.md` says where it came from and what was changed. Because of the non-commercial parts, don't sell anything with this firmware on it.
- `src/boards/metro_p4/pi_display2/pi_display2_init_tables.h` is GPL-2.0-only: panel register values from the Raspberry Pi Linux driver.
- The launcher's fonts are OFL-1.1 and Bitstream-Vera.

Games, BIOS files, scraped art, converted themes and bezel art are not included and keep their own terms.
