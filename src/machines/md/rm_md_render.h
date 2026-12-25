// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: GPL-2.0-only

// Draws the Genesis picture on the other CPU core, from its own copies of the
// video memory. Without a second core (the host tools) or without memory for
// the task, the same code draws on the caller's.
//
//   rm_md_render_open()                 once a game starts; false: out of memory
//   rm_md_render_config(draw, ...)      a frame starts
//   rm_md_render_line(y)                the VDP's state now is line y's
//   rm_md_render_finish()               the picture is complete in `out`
//
// Between finish and the next config nothing runs on the other core, so states
// can be saved and loaded and games changed without further care.

#ifndef RM_MD_RENDER_H
#define RM_MD_RENDER_H

#include <stdbool.h>
#include <stdint.h>

bool rm_md_render_open(void);
// `index`: the core's 8-bit picture, 320 a line. `out`: RGB565, width a line.
void rm_md_render_config(bool draw, uint8_t* index, uint16_t* out, int width, int height);
void rm_md_render_line(int y);
void rm_md_render_finish(void);

#endif  // RM_MD_RENDER_H
