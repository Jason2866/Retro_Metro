// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "video/rm_video_scale.h"

#include <string.h>

namespace {

struct SystemFormat {
	const char* id;
	rm_video_format_t fmt;
};

// w, h, display aspect (0/0 = square pixels), overscan top/bottom/left/right.
const SystemFormat FORMATS[] = {
	{"nes", {256, 240, 4, 3, 8, 8, 0, 0}},           // TVs hid 8 lines top and bottom
	{"snes", {256, 224, 4, 3, 0, 0, 0, 0}},
	{"pcengine", {256, 224, 4, 3, 0, 0, 0, 0}},
	{"megadrive", {320, 224, 4, 3, 0, 0, 0, 0}},     // H40; H32 games are 256 wide, same 4:3
	{"mastersystem", {256, 192, 4, 3, 0, 0, 0, 0}},
	{"coleco", {256, 192, 4, 3, 0, 0, 0, 0}},
	{"atari2600", {160, 192, 4, 3, 0, 0, 0, 0}},
	{"zxspectrum", {320, 240, 4, 3, 0, 0, 0, 0}},  // the border included
	{"atarist", {320, 200, 4, 3, 0, 0, 0, 0}},     // without the border
	{"amiga", {360, 284, 4, 3, 0, 0, 0, 0}},
	{"arcade", {224, 288, 3, 4, 0, 0, 0, 0}},  // Pac-Man upright; each game reports its own
	{"gb", {160, 144, 0, 0, 0, 0, 0, 0}},
	{"gbc", {160, 144, 0, 0, 0, 0, 0, 0}},
	{"gamegear", {160, 144, 0, 0, 0, 0, 0, 0}},
	{"gba", {240, 160, 0, 0, 0, 0, 0, 0}},
	{"atarilynx", {160, 102, 0, 0, 0, 0, 0, 0}},
	{"doom", {320, 200, 4, 3, 0, 0, 0, 0}},
};

uint16_t clamp16(int32_t v, int32_t lo, int32_t hi) {
	return (uint16_t)(v < lo ? lo : v > hi ? hi : v);
}

}  // namespace

const rm_video_format_t* rm_video_system_format(const char* id) {
	for (const SystemFormat& f : FORMATS)
		if (!strcmp(f.id, id)) return &f.fmt;
	return nullptr;
}

void rm_video_fit(const rm_video_format_t* fmt, rm_aspect_mode_t mode, bool crop, uint16_t W, uint16_t H,
                  rm_video_rect_t* out) {
	// Visible source.
	int32_t ct = crop ? fmt->crop_top : 0, cb = crop ? fmt->crop_bottom : 0;
	int32_t cl = crop ? fmt->crop_left : 0, cr = crop ? fmt->crop_right : 0;
	int32_t sw = fmt->w - cl - cr, sh = fmt->h - ct - cb;
	if (sw < 1) sw = 1;
	if (sh < 1) sh = 1;
	out->src_x = (uint16_t)cl;
	out->src_y = (uint16_t)ct;
	out->src_w = (uint16_t)sw;
	out->src_h = (uint16_t)sh;
	out->whole = mode == RM_ASPECT_PIXEL_PERFECT;

	int32_t dw, dh;
	switch (mode) {
		case RM_ASPECT_STRETCH:
			dw = W;
			dh = H;
			break;
		case RM_ASPECT_PIXEL_PERFECT: {
			// Raw pixels, square, the largest whole multiple that fits.
			int32_t k = W / sw < H / sh ? W / sw : H / sh;
			if (k < 1) k = 1;
			dw = sw * k;
			dh = sh * k;
			break;
		}
		case RM_ASPECT_ORIGINAL:
		default: {
			// The visible picture's display aspect: as specified, or square pixels.
			int64_t an = fmt->dar_num ? fmt->dar_num : sw;
			int64_t ad = fmt->dar_num ? fmt->dar_den : sh;
			// Even rows and the correct shape come first: the largest whole-number
			// vertical scale that fits, and the width that gives the right aspect
			// at that height. (Never stretch to fill the screen.) If the width
			// doesn't fit, step the scale down; at 1x, fit the width.
			int32_t k = H / sh;
			if (k < 1) k = 1;
			for (;;) {
				dh = sh * k;
				dw = (int32_t)((dh * an + ad / 2) / ad);
				if (dw <= W || k == 1) break;
				k--;
			}
			// Twice the usual lines (monochrome Atari ST, interlaced SNES) only fit
			// once: half as much again is the size that the usual lines have at 3x.
			if (k == 1 && sh * 3 / 2 <= H && (sh * 3 / 2 * an + ad / 2) / ad <= W) {
				dh = sh * 3 / 2;
				dw = (int32_t)((dh * an + ad / 2) / ad);
			}
			if (dw > W) {
				dw = W;
				dh = (int32_t)((dw * ad + an / 2) / an);
			}
			break;
		}
	}
	dw = clamp16(dw, 1, W);
	dh = clamp16(dh, 1, H);
	out->dst_w = (uint16_t)dw;
	out->dst_h = (uint16_t)dh;
	out->dst_x = (uint16_t)((W - dw) / 2);
	out->dst_y = (uint16_t)((H - dh) / 2);
}

void rm_video_blit_rgb565(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride,
                          const rm_video_rect_t* r) {
	// 16.16 fixed-point steps; sample at pixel centers so scaling is symmetric.
	uint32_t step_x = ((uint32_t)r->src_w << 16) / r->dst_w;
	uint32_t step_y = ((uint32_t)r->src_h << 16) / r->dst_h;
	uint32_t fy = step_y / 2;
	for (int y = 0; y < r->dst_h; y++, fy += step_y) {
		const uint16_t* s = src + (r->src_y + (fy >> 16)) * src_stride + r->src_x;
		uint16_t* d = dst + (r->dst_y + y) * dst_stride + r->dst_x;
		uint32_t fx = step_x / 2;
		for (int x = 0; x < r->dst_w; x++, fx += step_x) d[x] = s[fx >> 16];
	}
}
