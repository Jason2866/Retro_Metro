// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// "Show frame rate" (Game settings): a small label over the game's bottom-left
// corner, "GAME 60 DISPLAYED 52", refreshed once a second.
//
//   GAME       frames the core ran in the last second (below the system's
//              rate: the emulator can't keep up, and the game runs slow)
//   DISPLAYED  frames that reached the screen (below GAME: frames were
//              drawn but skipped on the way to the display; the game still
//              runs at full speed)
//
// The platform counts both and draws the label with its own blit:
//
//   each frame the core runs:      rm_fps_emulated();
//   each frame put on the screen:  rm_fps_shown();
//   when presenting, if the setting is on:
//     uint16_t w, h;
//     if (const uint16_t *img = rm_fps_image(now_ms, &w, &h))  // RGB565, pitch w
//       blit img to (rect.dst_x + RM_FPS_MARGIN, rect.dst_y + rect.dst_h - RM_FPS_MARGIN - h)
//
// At the bottom because the systems show their own notices at the top.
//
// Board-agnostic. The counters may be bumped from one task and the label
// read from another: a count off by one in a second doesn't matter.

#ifndef RM_FPS_OVERLAY_H
#define RM_FPS_OVERLAY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RM_FPS_MARGIN 8  // from the game picture's corner, in screen pixels

void rm_fps_emulated(void);
void rm_fps_shown(void);

// The label for the last full second, or NULL for the first second of
// play (and after a pause, the in-game menu, of over a second).
const uint16_t* rm_fps_image(uint32_t now_ms, uint16_t* w, uint16_t* h);

#ifdef __cplusplus
}
#endif

#endif  // RM_FPS_OVERLAY_H
