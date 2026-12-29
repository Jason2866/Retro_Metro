// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// hal_blit_* on the ESP32-P4's PPA (pixel-processing accelerator): scale,
// rotate and fill by DMA, from ESP-IDF's esp_driver_ppa.
//
// LANDSCAPE TO NATIVE. DEVNOTES #7 measured the mounting: landscape pixel
// (u, v) is native (x = W-1-v, y = u), W the native width (720). So a
// landscape rectangle (dx, dy, dw, dh) is the native block at
// (W - dy - dh, dx), dh wide and dw tall, and the picture is turned 90
// degrees clockwise to fill it. The PPA turns counter-clockwise, so that is
// its 270.
//
// SCALING. The PPA scales the input block by scale_x and scale_y (before
// rotating), in steps of 1/16. A factor is rounded down to a step and the
// result can be a pixel short of the rectangle; the borders around a game
// are cleared anyway.

#include "hal/rm_hal_blit.h"
#include "hal/rm_hal_display.h"

#include <stdio.h>
#include <string.h>

#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_err.h"

namespace {

ppa_client_handle_t s_srm = nullptr, s_fill = nullptr;
char s_err[64] = "not initialised";

bool fail(const char* what, esp_err_t err) {
	snprintf(s_err, sizeof(s_err), "%s: %s", what, esp_err_to_name(err));
	return false;
}

// The native block for a landscape rectangle: the same on an unrotated
// panel, rotated on the Pi display.
void native_block(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint32_t* nx, uint32_t* ny, uint32_t* nw,
                  uint32_t* nh) {
	if (!hal_display_rotated()) {
		*nx = x;
		*ny = y;
		*nw = w;
		*nh = h;
		return;
	}
	*nx = hal_display_width() - y - h;
	*ny = x;
	*nw = h;
	*nh = w;
}

}  // namespace

bool hal_blit_init(void) {
	if (s_srm) return true;
	ppa_client_config_t cfg = {};
	cfg.oper_type = PPA_OPERATION_SRM;
	cfg.max_pending_trans_num = 1;
	esp_err_t err = ppa_register_client(&cfg, &s_srm);
	if (err != ESP_OK) return fail("PPA scale-rotate client", err);
	cfg.oper_type = PPA_OPERATION_FILL;
	err = ppa_register_client(&cfg, &s_fill);
	if (err != ESP_OK) return fail("PPA fill client", err);
	snprintf(s_err, sizeof(s_err), "ok");
	return true;
}

const char* hal_blit_last_error(void) {
	return s_err;
}

bool hal_blit_rgb565(const uint16_t* src, uint16_t src_w, uint16_t src_h, uint16_t sx, uint16_t sy, uint16_t sw,
                     uint16_t sh, uint16_t* dst, uint16_t dx, uint16_t dy, uint16_t dw, uint16_t dh) {
	if (!s_srm || !src || !dst || !sw || !sh || !dw || !dh) return false;
	// The PPA reads memory, not the CPU's cache; sync only the source rows being blitted.
	esp_cache_msync((uint8_t*)src + (size_t)sy * src_w * 2, (size_t)sh * src_w * 2,
	                ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
	uint32_t nx, ny, nw, nh;
	native_block(dx, dy, dw, dh, &nx, &ny, &nw, &nh);

	// Reject a block that would leave the native picture. nx is computed in
	// uint32 (W - y - h), so an oversized rect underflows it and the PPA's
	// DMA writes pixels over whatever PSRAM follows the framebuffer (seen:
	// the dma2d pool's spinlock pointer zeroed -> crash in dma2d_connect).
	{
		uint32_t pic_w = hal_display_width(), pic_h = hal_display_height();
		uint32_t out_w = hal_display_rotated() ? (uint32_t)dh : (uint32_t)dw;
		uint32_t out_h = hal_display_rotated() ? (uint32_t)dw : (uint32_t)dh;
		if (nx >= pic_w || ny >= pic_h || out_w > pic_w - nx || out_h > pic_h - ny) {
			static uint32_t s_rejects = 0;
			if (++s_rejects <= 4)
				printf("[blit] rejected OOB block: dst=(%u,%u %ux%u) native=(%lu,%lu %lux%lu) pic=%lux%lu\n", dx, dy,
				       dw, dh, (unsigned long)nx, (unsigned long)ny, (unsigned long)nw, (unsigned long)nh,
				       (unsigned long)pic_w, (unsigned long)pic_h);
			return false;
		}
	}

	ppa_srm_oper_config_t op = {};
	op.in.buffer = src;
	op.in.pic_w = src_w;
	op.in.pic_h = src_h;
	op.in.block_w = sw;
	op.in.block_h = sh;
	op.in.block_offset_x = sx;
	op.in.block_offset_y = sy;
	op.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
	op.out.buffer = dst;
	op.out.buffer_size = (uint32_t)hal_display_width() * hal_display_height() * 2;
	op.out.pic_w = hal_display_width();
	op.out.pic_h = hal_display_height();
	op.out.block_offset_x = nx;
	op.out.block_offset_y = ny;
	op.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
	// = 90 clockwise on the Pi display (see the top of this file).
	op.rotation_angle = hal_display_rotated() ? PPA_SRM_ROTATION_ANGLE_270 : PPA_SRM_ROTATION_ANGLE_0;
	op.scale_x = (float)dw / sw;  // along the input's x (native y when turned)
	op.scale_y = (float)dh / sh;
	op.mode = PPA_TRANS_MODE_BLOCKING;
	esp_err_t err = ppa_do_scale_rotate_mirror(s_srm, &op);
	if (err != ESP_OK) return fail("PPA scale-rotate", err);
	(void)nw;
	(void)nh;
	return true;
}

bool hal_blit_1bit_fits(uint16_t sx, uint16_t sw, uint16_t sh, uint16_t dx, uint16_t dy, uint16_t dw, uint16_t dh) {
	const uint32_t w = hal_display_width(), h = hal_display_height();
	return !hal_display_rotated() && sw && sh && dw && dh && sw <= 1024 && dw <= 1024 && !(sx % 16) && !(sw % 16) &&
	       (uint32_t)dx + dw <= w && (uint32_t)dy + dh <= h && !(w * 2 % CONFIG_CACHE_L2_CACHE_LINE_SIZE);
}

bool hal_blit_1bit(const uint16_t* src, uint16_t src_w, uint16_t sx, uint16_t sy, uint16_t sw, uint16_t sh,
                   uint16_t* dst, uint16_t dx, uint16_t dy, uint16_t dw, uint16_t dh, const uint16_t* was) {
	if (!src || !dst || !hal_blit_1bit_fits(sx, sw, sh, dx, dy, dw, dh)) return false;
	// Pairs of pixels, the left one's bit is the high one
	static const uint32_t PAIRS[4] = {0, 0xffff0000, 0x0000ffff, 0xffffffff};
	static uint32_t row[1024 / 2];  // in internal RAM: some rows are needed twice
	static uint16_t scaled[1024];
	// 1.5x: 2x2 pixels become 3x3, the ones in the middle mixed from their
	// neighbours. A pair of the upper row and one of the lower to 3 pixels.
	const bool half_more = dw * 2 == sw * 3 && dh * 2 == sh * 3 && !(sh % 2);
	static uint16_t mixed[16][3];
	if (half_more && !mixed[15][0])
		for (int i = 0; i < 16; i++) {
			const int left = (i >> 3 & 1) + (i >> 1 & 1), right = (i >> 2 & 1) + (i & 1);
			const int quarters[3] = {2 * left, left + right, 2 * right};
			for (int x = 0; x < 3; x++) {
				const int v = quarters[x] * 255 / 4;
				mixed[i][x] = (uint16_t)(v >> 3 << 11 | v >> 2 << 5 | v >> 3);
			}
		}
	const uint32_t w = hal_display_width(), step = ((uint32_t)sh << 16) / dh, across = ((uint32_t)sw << 16) / dw;
	const uint32_t words = src_w / 16, n = sw / 16;
	const size_t offset = (size_t)sy * words + sx / 16;
	uint32_t at = step / 2, have = UINT32_MAX, first = dh;  // the middle of the row; the first row not yet in memory
	uint16_t* const top = dst + (size_t)dy * w;
	bool ok = true;
	for (uint32_t y = 0; y <= dh; y++, at += step) {
		uint32_t upper = at >> 16, lower = upper;  // the rows it is made of
		if (half_more) {
			upper = y / 3 * 2 + (y % 3 == 2);
			lower = y / 3 * 2 + (y % 3 != 0);
		}
		const uint16_t *a = src + offset + upper * words, *b = src + offset + lower * words;
		if (y == dh || (was && !memcmp(a, was + offset + upper * words, n * 2) &&
		                (a == b || !memcmp(b, was + offset + lower * words, n * 2)))) {
			// To memory, for the panel, and out of the cache, since the PPA writes there too
			if (first < y)
				ok &= esp_cache_msync(top + first * w, (size_t)(y - first) * w * 2,
				                      ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE) == ESP_OK;
			first = dh;
			continue;
		}
		if (first == dh) first = y;
		if (half_more) {
			uint16_t* out = scaled;
			for (uint32_t i = 0; i < n; i++) {
				const uint32_t u = (uint32_t)a[i] << 2, l = b[i];
				for (int s = 14; s >= 0; s -= 2, out += 3) {
					const uint16_t* m = mixed[(u >> s & 12) | (l >> s & 3)];
					out[0] = m[0];
					out[1] = m[1];
					out[2] = m[2];
				}
			}
		} else if (upper != have) {
			have = upper;
			uint32_t* out = row;
			for (uint32_t i = 0; i < n; i++)
				for (int s = 14; s >= 0; s -= 2) *out++ = PAIRS[a[i] >> s & 3];
			if (dw != sw) {
				const uint16_t* const from = (const uint16_t*)row;
				uint32_t sum = across / 2;
				for (int i = 0; i < dw; i++, sum += across) scaled[i] = from[sum >> 16];
			}
		}
		memcpy(top + y * w + dx, dw == sw ? (const void*)row : scaled, (size_t)dw * 2);
	}
	return ok;
}

bool hal_blit_fill(uint16_t* dst, uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color) {
	if (!s_fill || !dst || !w || !h) return false;
	uint32_t nx, ny, nw, nh;
	native_block(x, y, w, h, &nx, &ny, &nw, &nh);
	{
		uint32_t pic_w = hal_display_width(), pic_h = hal_display_height();
		if (nx >= pic_w || ny >= pic_h || nw > pic_w - nx || nh > pic_h - ny) return false;
	}
	ppa_fill_oper_config_t op = {};
	op.out.buffer = dst;
	op.out.buffer_size = (uint32_t)hal_display_width() * hal_display_height() * 2;
	op.out.pic_w = hal_display_width();
	op.out.pic_h = hal_display_height();
	op.out.block_offset_x = nx;
	op.out.block_offset_y = ny;
	op.out.fill_cm = PPA_FILL_COLOR_MODE_RGB565;
	op.fill_block_w = nw;
	op.fill_block_h = nh;
	// RGB565 -> the fill's ARGB8888 color word.
	uint32_t r = (color >> 11) & 0x1F, g = (color >> 5) & 0x3F, b = color & 0x1F;
	op.fill_argb_color.val = 0xFF000000u | ((r * 255 / 31) << 16) | ((g * 255 / 63) << 8) | (b * 255 / 31);
	op.mode = PPA_TRANS_MODE_BLOCKING;
	esp_err_t err = ppa_do_fill(s_fill, &op);
	if (err != ESP_OK) return fail("PPA fill", err);
	return true;
}
