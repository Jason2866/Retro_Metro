// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Where an emulator frame goes on the 1280x720 landscape screen: native
// aspect ratios, three modes (retro_metro_plan.md, "Video scaling").
//
//   Original       the correct shape -- 4:3 for TV consoles (their pixels
//                  weren't square), native for handhelds -- at the largest
//                  whole-number height that fits, so every row is equally
//                  tall; it doesn't stretch to fill the screen. Default.
//   Pixel perfect  whole-number scaling only, every pixel identical.
//   Stretch        fill the screen.
//
// Recompute whenever the core's frame size changes (Genesis 256<->320 wide,
// SNES hi-res, PC Engine widths). The math is pure; the blitter is a
// portable nearest-neighbour reference for checking (and standing in for)
// the P4's PPA, which does scale + rotate in hardware on the board.
// Board-agnostic; tested by extras/tools/scaler_preview.

#ifndef RM_VIDEO_SCALE_H
#define RM_VIDEO_SCALE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RM_SCREEN_W 1280
#define RM_SCREEN_H 720

typedef enum {
	RM_ASPECT_ORIGINAL = 0,  // order matches the "game.aspect" setting's choices
	RM_ASPECT_PIXEL_PERFECT,
	RM_ASPECT_STRETCH,
} rm_aspect_mode_t;

typedef struct {
	uint16_t w, h;                // frame size the core produces
	uint16_t dar_num, dar_den;    // display aspect of the visible picture; 0/0 = square pixels
	uint8_t crop_top, crop_bottom, crop_left, crop_right;  // overscan, removed when cropping
} rm_video_format_t;

typedef struct {
	uint16_t src_x, src_y, src_w, src_h;  // part of the frame shown
	uint16_t dst_x, dst_y, dst_w, dst_h;  // where it lands on the screen
	uint8_t whole;                        // RM_ASPECT_PIXEL_PERFECT: for a panel of another size than the screen
} rm_video_rect_t;

// Fits `fmt` into a screen of `screen_w` x `screen_h`.
void rm_video_fit(const rm_video_format_t* fmt, rm_aspect_mode_t mode, bool crop, uint16_t screen_w, uint16_t screen_h,
                  rm_video_rect_t* out);

// Typical format for a Retro_Metro system id ("nes", "gbc", ...): its usual
// frame size, display aspect and overscan. Cores report real sizes per
// frame; this is the starting point and the preview's reference. NULL if
// the id is unknown.
const rm_video_format_t* rm_video_system_format(const char* system_id);

// Nearest-neighbour RGB565 copy of `r`'s source rectangle to its destination
// rectangle (the caller clears the borders). Strides are in pixels.
void rm_video_blit_rgb565(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, const rm_video_rect_t* r);

#ifdef __cplusplus
}
#endif

#endif  // RM_VIDEO_SCALE_H
