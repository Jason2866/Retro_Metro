<!--
SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
SPDX-License-Identifier: MIT
-->

# Vendored Super Nintendo core: snes9x, from pico-snesPlus

Most of this directory is the snes9x derivative in **pico-snesPlus** (github.com/fhoedemakers/pico-snesPlus, `snes9x/src`). It's "a C-only derivative of Snes9x (the ndssfc/CATSFC lineage)", forked from retro-go's snes9x and adapted to the RP2350 with PSRAM. It's copied at commit `1492416530f1f90ed631d348450135c4051915dc` (2026-11-17).

It was chosen over retro-go's own snes9x for its expansion chips. pico-snesPlus adds Super FX, SA-1, S-DD1, SPC7110 and MSU-1. On the test card, *Kirby Super Star* (SA-1) and *Yoshi's Island* (Super FX 2) need them, and *Super Mario Kart* (DSP-1) runs on both.

- **From retro-go:** `snes_snapshot.c` / `snapshot.h` (save states), from retro-go's snes9x at commit `4ced120`. pico-snesPlus had dropped them.
- **Retro_Metro's own:** `rm_snes_config.h`, `VENDORED.md`, and the glue in `../rm_snes.{h,c}`.

## Licensing

Cleared by John Park (2026-11-17) for Retro_Metro: a non-commercial, free educational Learn Guide (DEVNOTES #40).

- **`LICENSE.snes9x`** (also `LICENSES/LicenseRef-Snes9x.txt`) covers the core:
  - ndssfc's code: GPL version 2 or later;
  - the Snes9x-derived code: "Permission to use, copy, modify and/or distribute Snes9x … for non-commercial purposes", "freeware for PERSONAL USE only".
- **`LICENSE.pico-snesplus`:** the pico-snesPlus repository's GPL-3.0. Its own MSU-1 files (`snes_msu1.c`, `msu1.h`) are recorded as GPL-3.0-or-later.
- **The glue** (`../rm_snes.c`) follows pico-snesPlus's `main.cpp` and host harness, so it's GPL-3.0-or-later too.

## Changes from upstream

Each change is marked `Retro_Metro` in the source.

- **Every `.c` file is renamed `snes_<name>.c`.** The library links as one archive with unique file names, and `cpu.c`, `gfx.c`, `apu.c`, `dma.c`, `ppu.c` and others clash with other cores. `snes_sa1cpu.c`'s `#include "cpuops.c"` follows the rename.
- **Every `.c` file's first line includes `rm_snes_config.h`,** and so does `port.h`. That header carries the settings pico-snesPlus passes on its compiler command line, because an Arduino library can't set flags:
  - `RIGHTSHIFT_IS_SAR`, `FAST_LSB_WORD_ACCESS`, `NO_ZERO_LUT`;
  - `ENABLE_SDD1=1`, `ENABLE_SPC7110=1`;
  - `<stddef.h>`/`<stdint.h>`;
  - `no-strict-aliasing` (as a GCC pragma);
  - an empty `S9X_COLD_INIT`, the RP2350's linker-section trick.

  Not defined: `PICO_SNESPLUS_HSTX` (RGB555 output; we use RGB565), `RENDER_TO_FB` (the RP2350 strip renderer; we render whole frames), `ENABLE_MSU1`.
- **`port.h`:** `S9X_COLD_INIT` only if not already defined.
- **`snes_gfx.c`, `S9xSetupOBJ`:** the normal case (no FirstSprite+Y) is rewritten for speed, with the same result. It returns at once if nothing it uses has changed (`OBJKeys`).
- **Drawing on the other CPU core** (`snes_draw.c`, `snes_draw.h`, both new):
  - The emulator queues blocks of lines with what changed: registers, sprites, colours, VRAM pages and scroll values. A task on core 0 applies them to its own copies and draws. Without the task (host builds) the same code draws at once.
  - `snes_gfx.c`, `snes_tile.c`, `snes_clip.c`: `PPU`, `IPPU` and `Memory` mean the drawing side's copies (`SNES_DRAW_SIDE`). `S9xStartScreenRefresh`, `RenderLine`, `S9xUpdateScreen` and `S9xEndScreenRefresh` are split: the emulator's halves are in `snes_draw.c`.
  - `ppu.h`: VRAM writes mark a 256-byte page (`S9xVRAMWritten`) instead of clearing the tile cache's flags, which the drawing side does. `snes_ppu.c` (reset) and `snes_snapshot.c` (load) mark all of VRAM.
  - The emulator waits for its picture at the end of a frame, or with `S9xDrawSetLate` (the setting `game.snes_late`, on by default) for the one before: faster, a frame's delay, no second picture buffer.
  - `snes_ppu.c`, `$213E`: the range/time-over flags are worked out when a game reads them (`S9xSpriteFlags`), for each line from the sprites it was drawn with. Before, a read in a frame that isn't drawn used the next picture's sprites; Axelay reads them all the time.
- **`snes_memmap.c`:** no `<malloc.h>` (not on macOS).
- **`snes_snapshot.c`:** `<stdio.h>`/`<string.h>`, which retro-go's headers had supplied. A DSP-1's state (`S9xDSP1State`, `snes_dsp.c`) comes after the rest, for carts that have one. The file is written through a 16 KB buffer. A state file that is too short is refused before anything is changed. The sound RAM is read to where it is now; retro-go read it to the address stored in the file, which overwrote 64 KB of other memory once the RAM had moved.
- **Left out:** pico-snesPlus's `port_glue.cpp` and `port_alloc.cpp`, which are RP2350-specific. `../rm_snes.c` provides the port layer instead.

## In the glue (`../rm_snes.c`)

- **Render buffers:** 512×480, so the hi-res and interlaced modes fit; pico-snesPlus's full-frame path sized them 256×239, and notes the 512-wide layouts overflowed. The screen and sub-screen share one allocation, and so do the two depth buffers, because `gfx.c` keeps the distance between each pair in an `int`.
- **Guard space:** one line before and after each block. A tile clipped at the left edge reads the depth a few pixels before x = 0, which on the first line is before the buffer. Found by AddressSanitizer in 7 of the card's 19 games.
- **Save states:** declined for carts with an expansion chip (SA-1, Super FX, DSP-2 to 4, S-DD1, SPC7110, C4, OBC1, S-RTC), because the snapshot doesn't hold the chip's state. It does for the DSP-1.
- **Battery saves:** pico-snesPlus's `.SAV` format (the battery RAM, plus a 32-byte "S7RT" clock trailer for SPC7110 carts), so saves move between the two.
- **Two-tier memory:** `port_alloc_sram` asks for internal RAM and `port_alloc_psram` for PSRAM through `heap_caps_malloc` on the board, falling back to `malloc`. The internal RAM leaves out the slow LP SRAM (`MALLOC_CAP_DMA`).

## Not done

- **Other machines:** PAL timing (games run at 60 Hz), the mouse, Super Scope and Justifier, and multitap.
- **Chips:** SETA and BS-X, which pico-snesPlus doesn't emulate either.
- **Interpolated sound:** off, as on the RP2350, for speed. Turn it on if the P4 has room.
