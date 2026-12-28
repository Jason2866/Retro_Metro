/*

ESPectrum, a Sinclair ZX Spectrum emulator for Espressif ESP32 SoC

Copyright (c) 2023-2025 Víctor Iborra [Eremus] and 2023 David Crespo [dcrespo3d]
https://github.com/EremusOne/ESPectrum

Based on ZX-ESPectrum-Wiimote
Copyright (c) 2020-2022 David Crespo [dcrespo3d]
https://github.com/dcrespo3d/ZX-ESPectrum-Wiimote

Based on previous work by Ramón Martinez and Jorge Fuertes
https://github.com/rampa069/ZX-ESPectrum

Original project by Pete Todd
https://github.com/retrogubbins/paseVGA

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <https://www.gnu.org/licenses/>.

To Contact the dev team you can write to zxespectrum@gmail.com
*/

#include "zx_core.h"

namespace zx {

// Retro_Metro: RGB565 pixels, drawn as the beam goes, instead of 6-bit VGA.
// The colors are the usual 0xD7 / 0xFF levels.
#define RGB(r, g, b) (uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3))
#define N 0xD7
#define B 0xFF
static const uint16_t spectrum_colors[16] = {
    RGB(0, 0, 0), RGB(0, 0, N), RGB(N, 0, 0), RGB(N, 0, N), RGB(0, N, 0), RGB(0, N, N), RGB(N, N, 0), RGB(N, N, N),
    RGB(0, 0, 0), RGB(0, 0, B), RGB(B, 0, 0), RGB(B, 0, B), RGB(0, B, 0), RGB(0, B, B), RGB(B, B, 0), RGB(B, B, B),
};
#undef N
#undef B

#define TSTATES_PER_LINE_48 224
#define TSTATES_PER_LINE_128 228
#define TS_SCREEN_48 14335           // START OF ULA DRAW PAPER 48K
#define TS_SCREEN_128 14361          // START OF ULA DRAW PAPER 128K
#define TS_BORDER_320x240 8948       // START OF BORDER 48
#define TS_BORDER_320x240_128 8878   // START OF BORDER 128

uint16_t* VIDEO::frame;
uint8_t* VIDEO::grmem;
uint16_t VIDEO::offBmp[SPEC_H];
uint16_t VIDEO::offAtt[SPEC_H];
uint8_t VIDEO::borderColor = 0;
bool VIDEO::brdChange = false;
bool VIDEO::brdnextframe = true;
bool VIDEO::hidden = false;
uint32_t VIDEO::lastBrdTstate;
uint8_t VIDEO::brdnextline;
uint8_t VIDEO::tStatesPerLine;
unsigned int VIDEO::tStatesScreen;
unsigned int VIDEO::tStatesBorder;
uint8_t VIDEO::flashing = 0;
uint8_t VIDEO::flash_ctr = 0;

void (*VIDEO::Draw)(unsigned int, bool) = &VIDEO::Blank;
void (*VIDEO::Draw_Opcode)(bool) = &VIDEO::Blank_Opcode;
void (*VIDEO::DrawBorder)() = &VIDEO::TopBorder_Blank;

static uint16_t* lineptr;
static uint16_t* brdptr;
static uint16_t brd;  // the border's pixel

static const unsigned int lin_end = 24, lin_end2 = 216;  // the paper's first line, and the one after its last

static unsigned int tstateDraw;  // Drawing start point (in Tstates)
static unsigned int linedraw_cnt;
static unsigned int coldraw_cnt;
static unsigned int video_rest;
static unsigned int bmpOffset;  // offset for bitmap in graphic memory
static unsigned int attOffset;  // offset for attrib in graphic memory

static const uint8_t wait_states[8] = {6, 5, 4, 3, 2, 1, 0, 0};

// T-states a contended access waits, `t` after the line's first paper pixel.
static inline unsigned int wait_st(unsigned int t) { return t < 128 ? wait_states[t & 7] : 0; }

#define ULA_SWAP(y) ((y & 0xC0) | ((y & 0x38) >> 3) | ((y & 0x07) << 3))

void VIDEO::SetBorder(uint8_t color) {
    borderColor = color;
    brd = spectrum_colors[color];
}

void VIDEO::Reset() {

    for (int i = 0; i < SPEC_H; i++) {
        offBmp[i] = ULA_SWAP(i) << 5;
        offAtt[i] = ((i >> 3) << 5) + 0x1800;
    }

    SetBorder(7);

    tStatesPerLine = Z80Ops::is48 ? TSTATES_PER_LINE_48 : TSTATES_PER_LINE_128;
    tStatesScreen = Z80Ops::is48 ? TS_SCREEN_48 : TS_SCREEN_128;
    tStatesBorder = Z80Ops::is48 ? TS_BORDER_320x240 : TS_BORDER_320x240_128;
    brdnextline = tStatesPerLine - 160;  // T-states to advance to next border line

    grmem = MemESP::videoLatch ? MemESP::ram[7] : MemESP::ram[5];
    flashing = flash_ctr = 0;

    // Retro_Metro: ready for a frame's start (upstream leaves the first one blank)
    DrawBorder = &TopBorder_Blank;
    brdChange = false;
    EndFrame();
    brdnextframe = true;

}

IRAM_ATTR void VIDEO::MainScreen_Blank(unsigned int statestoadd, bool contended) {

    CPU::tstates += statestoadd;

    if (CPU::tstates >= tstateDraw) {

        if (brdChange) DrawBorder();

        lineptr = frame + linedraw_cnt * ZX_FRAME_W + 32;

        coldraw_cnt = 0;

        bmpOffset = offBmp[linedraw_cnt - lin_end];
        attOffset = offAtt[linedraw_cnt - lin_end];

        Draw = &MainScreen;
        Draw_Opcode = &MainScreen_Opcode;

        video_rest = CPU::tstates - tstateDraw;
        Draw(0, false);

    }

}

IRAM_ATTR void VIDEO::MainScreen_Blank_Opcode(bool contended) { MainScreen_Blank(4, contended); }

IRAM_ATTR void VIDEO::MainScreen(unsigned int statestoadd, bool contended) {

    if (contended) statestoadd += wait_st(CPU::tstates - tstateDraw);

    CPU::tstates += statestoadd;
    statestoadd += video_rest;
    video_rest = statestoadd & 0x03;
    unsigned int loopCount = statestoadd >> 2;
    coldraw_cnt += loopCount;

    if (coldraw_cnt >= 32) {
        tstateDraw += tStatesPerLine;
        if (++linedraw_cnt == lin_end2) {
            Draw = &Blank;
            Draw_Opcode = &Blank_Opcode;
        } else {
            Draw = &MainScreen_Blank;
            Draw_Opcode = &MainScreen_Blank_Opcode;
        }
        loopCount -= coldraw_cnt - 32;
    }

    if (hidden) {  // Retro_Metro: the timing alone
        attOffset += loopCount;
        bmpOffset += loopCount;
        lineptr += loopCount * 8;
        return;
    }

    for (; loopCount--;) {
        uint8_t att = grmem[attOffset++];
        uint8_t bmp = att & flashing ? ~grmem[bmpOffset++] : grmem[bmpOffset++];
        const uint16_t* pal = &spectrum_colors[(att >> 3) & 8];
        const uint16_t ink = pal[att & 7], paper = pal[(att >> 3) & 7];
        for (int m = 0x80; m; m >>= 1) *lineptr++ = bmp & m ? ink : paper;
    }

}

IRAM_ATTR void VIDEO::MainScreen_Opcode(bool contended) { Draw(4, contended); }

IRAM_ATTR void VIDEO::Blank(unsigned int statestoadd, bool contended) { CPU::tstates += statestoadd; }
IRAM_ATTR void VIDEO::Blank_Opcode(bool contended) { CPU::tstates += 4; }

IRAM_ATTR void VIDEO::EndFrame() {

    linedraw_cnt = lin_end;
    tstateDraw = tStatesScreen;

    Draw = &MainScreen_Blank;
    Draw_Opcode = &MainScreen_Blank_Opcode;

    if (brdChange || brdnextframe) {
        DrawBorder();
        brdnextframe = brdChange || hidden;  // a hidden border is still to be drawn
    }

    // Restart border drawing
    DrawBorder = &TopBorder_Blank;
    lastBrdTstate = tStatesBorder;
    brdChange = false;

}

//----------------------------------------------------------------------------------------------------------------
// Border Drawing: 8 pixels every 4 T-states
//----------------------------------------------------------------------------------------------------------------

static unsigned int brdcol_cnt = 0;
static unsigned int brdlin_cnt = 0;

static inline void border8() {
    if (VIDEO::hidden) {
        brdptr += 8;
        return;
    }
    for (int i = 0; i < 8; i++) *brdptr++ = brd;
}

// The end of a border line
static inline void nextBorderLine() {
    brdlin_cnt++;
    brdptr = VIDEO::frame + brdlin_cnt * ZX_FRAME_W;
    brdcol_cnt = 0;
    VIDEO::lastBrdTstate += VIDEO::brdnextline;
}

IRAM_ATTR void VIDEO::TopBorder_Blank() {

    if (CPU::tstates >= tStatesBorder) {
        brdcol_cnt = 0;
        brdlin_cnt = 0;
        brdptr = frame;
        DrawBorder = &TopBorder;
        DrawBorder();
    }

}

IRAM_ATTR void VIDEO::TopBorder() {

    while (lastBrdTstate <= CPU::tstates) {

        border8();
        lastBrdTstate += 4;

        if (++brdcol_cnt == 40) {
            nextBorderLine();
            if (brdlin_cnt == lin_end) {
                DrawBorder = &MiddleBorder;
                MiddleBorder();
                return;
            }
        }

    }

}

IRAM_ATTR void VIDEO::MiddleBorder() {

    while (lastBrdTstate <= CPU::tstates) {

        border8();
        lastBrdTstate += 4;

        if (++brdcol_cnt == 4) {
            lastBrdTstate += 128;
            brdptr += SPEC_W;
            brdcol_cnt += 32;
        } else if (brdcol_cnt == 40) {
            nextBorderLine();
            if (brdlin_cnt == lin_end2) {
                DrawBorder = &BottomBorder;
                DrawBorder();
                return;
            }
        }

    }

}

IRAM_ATTR void VIDEO::BottomBorder() {

    while (lastBrdTstate <= CPU::tstates) {

        border8();
        lastBrdTstate += 4;

        if (++brdcol_cnt == 40) {
            nextBorderLine();
            if (brdlin_cnt == ZX_FRAME_H) {
                DrawBorder = &Border_Blank;
                return;
            }
        }

    }

}

IRAM_ATTR void VIDEO::Border_Blank() {}

}  // namespace zx
