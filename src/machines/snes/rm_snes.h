// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: GPL-3.0-or-later

// Super Nintendo / Super Famicom in Retro_Metro: a ROM in memory in, whole
// frames out. The same shape as the other machines.
//
// Wraps pico-snesPlus's snes9x (core/VENDORED.md). Each
// rm_snes_run_frame() runs one frame and leaves an RGB565 picture whose
// size the game picks (256x224 mostly; 256x239, and the 512-wide and
// interlaced modes some games use: rm_snes_frame_format()) and that frame's
// mono audio. Battery saves in pico-snesPlus's .SAV format (the battery RAM,
// plus the SPC7110 clock). Save states, except for carts with an expansion
// chip other than the DSP-1 (the state wouldn't include the chip's).

#ifndef RM_SNES_RM_SNES_H
#define RM_SNES_RM_SNES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "video/rm_video_scale.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RM_SNES_FPS 60.098814  // NTSC: 21477272 Hz / (1364 x 262)

// Pad bits: snes9x's own (SNES_*_MASK in core/snes9x.h).
#define RM_SNES_R (1u << 4)
#define RM_SNES_L (1u << 5)
#define RM_SNES_X (1u << 6)
#define RM_SNES_A (1u << 7)
#define RM_SNES_RIGHT (1u << 8)
#define RM_SNES_LEFT (1u << 9)
#define RM_SNES_DOWN (1u << 10)
#define RM_SNES_UP (1u << 11)
#define RM_SNES_START (1u << 12)
#define RM_SNES_SELECT (1u << 13)
#define RM_SNES_Y (1u << 14)
#define RM_SNES_B (1u << 15)

// `rom` is used in place, not copied: keep it until rm_snes_stop() (the core
// may patch a few games' bytes in it). Headers and odd sizes are the core's business.
bool rm_snes_start(uint8_t* rom, size_t size, uint32_t sample_rate, const char* save_path, char* err, size_t err_cap);
void rm_snes_stop(void);
void rm_snes_set_pad(uint32_t bits);
void rm_snes_run_frame(void);
// True: the next rm_snes_run_frame() emulates without drawing (rm_machine.h, skip_video).
void rm_snes_skip_video(bool skip);
// True: rm_snes_frame() is the picture before the last one drawn. A frame's delay,
// but then this core never waits for the one that draws (core/snes_draw.c).
void rm_snes_set_late(bool late);
const uint16_t* rm_snes_frame(void);
const rm_video_format_t* rm_snes_frame_format(void);
uint32_t rm_snes_audio(int16_t* out, uint32_t cap);
bool rm_snes_has_battery(void);
bool rm_snes_save(void);
bool rm_snes_state_save(const char* path);
bool rm_snes_state_load(const char* path);
void rm_snes_reset(void);
const char* rm_snes_info(void);  // "LoROM, SA-1"

#ifdef __cplusplus
}
#endif

#endif  // RM_SNES_RM_SNES_H
