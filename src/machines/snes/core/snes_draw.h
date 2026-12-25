// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: GPL-3.0-or-later

// Retro_Metro: drawing on the other CPU core (snes_draw.c). The drawing files
// (snes_gfx.c, snes_tile.c, snes_clip.c) define SNES_DRAW_SIDE and include this
// last: PPU, IPPU and Memory then mean the drawing side's own copies.

#ifndef SNES_DRAW_H
#define SNES_DRAW_H

#include "snes9x.h"
#include "memmap.h"
#include "ppu.h"
#include "gfx.h"

typedef struct {
	uint8_t* FillRAM;  // only $2100-$213F are kept up to date
	uint8_t* VRAM;
} SDrawMemory;

extern SPPU* S9xDrawPPU;
extern InternalPPU* S9xDrawIPPU;
extern SDrawMemory S9xDrawMemory;

// The emulator's side
bool S9xDrawOpen(void);
void S9xDrawClose(void);
void S9xDrawSetLate(bool late);     // from the next frame on: show each picture a frame later
void S9xDrawNext(void);             // before each frame: the last picture's buffer is free again
void S9xDrawFinish(void);           // after a drawn frame: waits for its picture (late: the one before)
void S9xDrawSync(void);             // waits until nothing is left to draw
uint8_t S9xSpriteFlags(void);       // $213E's range and time over

// The drawing side (snes_gfx.c)
void rm_snes_picture(void);         // rm_snes.c: a picture is done in GFX.Screen
void S9xDrawStart(void);
void S9xDrawBlock(void);
void S9xDrawEnd(void);
void S9xDrawLines(uint32_t first, uint32_t n, const SLineData* lines, const SLineMatrixData* matrix);

#ifdef SNES_DRAW_SIDE
#define PPU (*S9xDrawPPU)
#define IPPU (*S9xDrawIPPU)
#define Memory S9xDrawMemory
#endif

#endif
