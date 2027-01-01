// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Retro_Metro: the console. The launcher on the display, games from the SD
// card, USB gamepads and sound output via (I2S) ES8311.

#include <Retro_Metro.h>
#include <lvgl.h>
#include "lvgl_private.h"  // lv_image_cache_drop()

#include <esp_rom_sys.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_vfs_fat.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <nvs_flash.h>
#include <algorithm>
#include <atomic>
#if __has_include("freertos/idf_additions.h")
#include "freertos/idf_additions.h"
#endif
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>

#include <string>
#include <utility>

#include "audio/rm_audio_ring.h"
#include "audio/rm_audio_tone.h"
#include "catalog/rm_catalog.h"
#include "catalog/rm_catalog_job.h"
#include "game/rm_game.h"
#include "game/rm_game_runner.h"
#include "hal/rm_hal_audio.h"
#include "hal/rm_hal_blit.h"
#include "hal/rm_hal_board_store.h"
#include "hal/rm_hal_display.h"
#include "net/rm_net.h"
#include "net/rm_web.h"
#include "net/rm_scrape.h"
#include "hal/rm_hal_gamepad.h"
#include "input/bt_gamepad.h"
#include "input/rm_controls.h"
#include "launcher/launcher.h"
#include "launcher/rm_fonts.h"
#include "machines/amiga/rm_amiga.h"
#include "machines/st/rm_st.h"
#include "machines/rm_machine.h"
#include "boards/esp32_p4_ev/cpu_400mhz.h"
#include "boards/rm_psram_clock.h"
#include "machines/gba/rm_gba.h"  // gba_perf_stats() for the game log
#include "rom/rm_rom_loader.h"
#include "settings/rm_settings.h"
#include "theme/rm_theme.h"
#include "video/rm_bezel.h"
#include "video/rm_fps_overlay.h"
#include "video/rm_video_scale.h"

static inline uint32_t rm_millis() {
	return (uint32_t)(esp_timer_get_time() / 1000ULL);
}
static inline uint32_t rm_micros() {
	return (uint32_t)esp_timer_get_time();
}
static inline void rm_delay(uint32_t ms) {
	vTaskDelay(pdMS_TO_TICKS(ms));
}

static const char* CARD = HAL_STORAGE_ROOT;  // "/sdcard"
static const char* ART = "A:";               // LVGL's stdio driver: "A:/sdcard/..."

static const uint32_t SCAN_STACK = 16384;  // the catalog_selftest prints what the scan really uses
// The game task's stack lives in internal RAM on every board: the
// interpreter's call chain is deep enough that PSRAM stack traffic was
// measurably costly. Keep 32 KB — a 24 KB experiment crashed the MD core.
static const uint32_t GAME_STACK = 32768;  // internal RAM
#ifdef RM_BOARD_ESP32_P4_EV
static const uint32_t NET_STACK = 32768;  // network worker stack in PSRAM
#else
static const uint32_t NET_STACK = 8192;   // the Wi-Fi manager (src/net/rm_net.cpp)
#endif

#ifdef RM_BOARD_ESP32_P4_EV
struct TouchSample {
	int count;
	uint16_t xs[2], ys[2];
};
static QueueHandle_t g_touch_samples;
static std::atomic<bool> g_touch_enabled{true};
static std::atomic<bool> g_touch_ready{false};
static void touch_poll_start();
#endif

// The launcher's button bits are the cores' (rm_machine.h).
static_assert(LAUNCHER_A == RM_BTN_A && LAUNCHER_START == RM_BTN_START && LAUNCHER_HOME == RM_BTN_MENU,
              "launcher and machine button bits differ");

static void log_line(const char* line) {
	printf("%s\n", line);
}

// Halts with a message on the serial log (and the screen, if it's up).
static void fatal(const char* what, const char* why) {
	printf("FAILED: %s: %s\n", what, why);
	for (;;) rm_delay(1000);
}

// ---- The screen -----------------------------------------------------------------
//
// LVGL draws a landscape RGB565 canvas; each refresh,
// the PPA turns what changed onto the portrait panel's back buffer.

static uint16_t* g_canvas;  // the canvas: RM_SCREEN_W x RM_SCREEN_H, LVGL draws here
static bool g_panel_scaled; // non-1280x720 landscape panel (e.g. EV-Board 1024x600)
static uint16_t g_disp_w = RM_SCREEN_W, g_disp_h = RM_SCREEN_H;  // logical-orientation panel size
static uint16_t g_ui_dx = 0, g_ui_dy = 0, g_ui_dw = RM_SCREEN_W, g_ui_dh = RM_SCREEN_H;
// The launcher's picture can be smaller than the panel, and a game's larger: in
// how many framebuffers what a game left around the launcher has to go.
static uint8_t g_clear_edges = 0;

static void clear_edges(uint16_t* fb) {
	// The PPA's steps of 1/16 can leave the picture a pixel short of its rectangle.
	const uint16_t right = g_ui_dx + RM_SCREEN_W * (g_ui_dw * 16 / RM_SCREEN_W) / 16;
	const uint16_t below = g_ui_dy + RM_SCREEN_H * (g_ui_dh * 16 / RM_SCREEN_H) / 16;
	if (g_ui_dy) hal_blit_fill(fb, 0, 0, g_disp_w, g_ui_dy, 0);
	if (below < g_disp_h) hal_blit_fill(fb, 0, below, g_disp_w, g_disp_h - below, 0);
	if (g_ui_dx) hal_blit_fill(fb, 0, 0, g_ui_dx, g_disp_h, 0);
	if (right < g_disp_w) hal_blit_fill(fb, right, 0, g_disp_w - right, g_disp_h, 0);
}

// Launcher frame timing, for bring-up (reported with the memory line):
// drawing (refresh start to its last flush), the PPA blit, the swap's wait.
static struct {
	uint32_t frames, draw_us, blit_us, swap_us, start;
	uint64_t pixels;  // redrawn, summed over the frames
} g_ft;

// What changed on the canvas: this refresh's areas, and the last refresh's.
// The back buffer holds the picture from two refreshes ago (the buffers
// alternate), so it needs both to catch up; only that goes through the PPA.
static lv_area_t g_dirty, g_dirty_prev;
static bool g_have_dirty, g_have_prev;

static void area_join(lv_area_t* into, bool* have, const lv_area_t* a) {
	if (!*have) {
		*into = *a;
		*have = true;
		return;
	}
	lv_area_t j;
	lv_area_join(&j, into, a);
	*into = j;
}

static void flush_cb(lv_display_t* d, const lv_area_t* a, uint8_t*) {
	g_ft.pixels += (uint64_t)lv_area_get_width(a) * lv_area_get_height(a);  // each redrawn area
	area_join(&g_dirty, &g_have_dirty, a);
	// The canvas is whole after the last area of a refresh.
	if (lv_display_flush_is_last(d)) {
		uint32_t t0 = rm_micros();
		hal_display_back_ready();  // the last switch done: the back buffer is free
		uint32_t t1 = rm_micros();
		lv_area_t box = g_dirty;
		bool have = g_have_dirty;
		if (g_have_prev) area_join(&box, &have, &g_dirty_prev);
		else box = {0, 0, RM_SCREEN_W - 1, RM_SCREEN_H - 1};  // the first refresh: everything
		if (g_clear_edges) {
			g_clear_edges--;
			clear_edges(hal_display_back_buffer());
		}
		if (g_panel_scaled) {
			int sx = box.x1 & ~15;
			int sy = box.y1 & ~15;
			int sx2 = (box.x2 + 1 + 15) & ~15;
			int sy2 = (box.y2 + 1 + 15) & ~15;
			if (sx2 > RM_SCREEN_W) sx2 = RM_SCREEN_W;
			if (sy2 > RM_SCREEN_H) sy2 = RM_SCREEN_H;
			uint16_t dx = (uint16_t)(g_ui_dx + (sx * (int)g_ui_dw) / RM_SCREEN_W);
			uint16_t dy = (uint16_t)(g_ui_dy + (sy * (int)g_ui_dh) / RM_SCREEN_H);
			uint16_t dx2 = (uint16_t)(g_ui_dx + (sx2 * (int)g_ui_dw) / RM_SCREEN_W);
			uint16_t dy2 = (uint16_t)(g_ui_dy + (sy2 * (int)g_ui_dh) / RM_SCREEN_H);
			hal_blit_rgb565(g_canvas, RM_SCREEN_W, RM_SCREEN_H, (uint16_t)sx, (uint16_t)sy, (uint16_t)(sx2 - sx),
			                (uint16_t)(sy2 - sy), hal_display_back_buffer(), dx, dy, (uint16_t)(dx2 - dx),
			                (uint16_t)(dy2 - dy));
		} else {
			hal_blit_rgb565(g_canvas, RM_SCREEN_W, RM_SCREEN_H, box.x1, box.y1, lv_area_get_width(&box),
			                lv_area_get_height(&box), hal_display_back_buffer(), box.x1, box.y1,
			                lv_area_get_width(&box), lv_area_get_height(&box));
		}
		uint32_t t2 = rm_micros();
		hal_display_swap_begin();  // LVGL draws on while the panel switches
		g_dirty_prev = g_dirty;
		g_have_prev = g_have_dirty;
		g_have_dirty = false;
		g_ft.frames++;
		g_ft.draw_us += t0 - g_ft.start;
		g_ft.swap_us += t1 - t0;
		g_ft.blit_us += t2 - t1;
	}
	lv_display_flush_ready(d);
}

static uint32_t tick_ms() {
	return rm_millis();
}
static void present_idle();  // a game's frames go on screen from their own task (below)

static void screen_begin() {
	if (!hal_display_init()) fatal("display", hal_display_last_error());
	printf("display: %s, %ux%u native\n", hal_display_name(), hal_display_width(), hal_display_height());
	if (!hal_blit_init()) fatal("PPA", hal_blit_last_error());
	g_panel_scaled =
		!hal_display_rotated() && (hal_display_width() != RM_SCREEN_W || hal_display_height() != RM_SCREEN_H);
	if (g_panel_scaled) {
		g_disp_w = hal_display_width();
		g_disp_h = hal_display_height();
		uint32_t sx16 = ((uint32_t)g_disp_w * 16) / RM_SCREEN_W;
		uint32_t sy16 = ((uint32_t)g_disp_h * 16) / RM_SCREEN_H;
		uint16_t out_w = (uint16_t)((RM_SCREEN_W * sx16) / 16);
		uint16_t out_h = (uint16_t)((RM_SCREEN_H * sy16) / 16);
		g_ui_dx = (g_disp_w - out_w) / 2;
		g_ui_dy = (g_disp_h - out_h) / 2;
		g_ui_dw = g_disp_w - 2 * g_ui_dx;
		g_ui_dh = g_disp_h - 2 * g_ui_dy;
	}
	lv_init();
	lv_tick_set_cb(tick_ms);
	lv_display_t* d = lv_display_create(RM_SCREEN_W, RM_SCREEN_H);
	size_t bytes = (size_t)RM_SCREEN_W * RM_SCREEN_H * 2;
	g_canvas = (uint16_t*)heap_caps_aligned_calloc(128, 1, bytes, MALLOC_CAP_SPIRAM);
	if (!g_canvas) fatal("canvas", "out of PSRAM");
	lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
	lv_display_set_buffers(d, g_canvas, nullptr, bytes, LV_DISPLAY_RENDER_MODE_DIRECT);
	lv_display_set_flush_cb(d, flush_cb);
	lv_display_add_event_cb(
		d,
		[](lv_event_t* e) {
			(void)e;
			g_ft.start = rm_micros();
			present_idle();  // a game's last frame may still be going on screen
		},
		LV_EVENT_REFR_START, nullptr);
	hal_display_set_backlight((uint8_t)rm_settings_get("system.brightness"));
#ifdef RM_BOARD_ESP32_P4_EV
	bool touch_ok = hal_touch_init();
#else
	hal_touch_init();
#endif
	printf("touch: %s\n", hal_touch_last_error());
#ifdef RM_BOARD_ESP32_P4_EV
	if (touch_ok) touch_poll_start();
#endif
}

// ---- Input: every USB pad, by position, through the Button layout, and keyboards ----------------

static uint32_t pads_held() {
	uint32_t m = 0;
	rm_keyboard_t keys = {};
	size_t n = 0;
	int layout = rm_settings_get("input.layout");
	for (int i = 0; i < HAL_GAMEPAD_MAX; i++) {
		hal_gamepad_state_t s;
		if (!hal_gamepad_get(i, &s)) continue;
		if (s.supported) m |= rm_controls_from_pad(s.buttons, layout);
		if (!s.keyboard) continue;
		keys.modifiers |= s.keys.modifiers;  // of two keyboards, the keys of both
		for (uint8_t u : s.keys.usages)
			if (u && n < sizeof(keys.usages) && !memchr(keys.usages, u, n)) keys.usages[n++] = u;
	}
	const char* playing = rm_game_runner_playing() ? rm_game_system() : "";
	const rm_keyboard_mode_t mode = !strcmp(playing, "zxspectrum") ? RM_KEYBOARD_SPECTRUM
	                                : !strcmp(playing, "atarist") ? RM_KEYBOARD_ATARI_ST
	                                : !strcmp(playing, "amiga") ? RM_KEYBOARD_AMIGA
	                                : launcher_keyboard_open() ? RM_KEYBOARD_TEXT
	                                                           : RM_KEYBOARD_PAD;
	hal_mouse_t mouse;
	hal_mouse_take(&mouse);
	if (mode == RM_KEYBOARD_ATARI_ST) rm_st_mouse(mouse.dx, mouse.dy, mouse.buttons);
	else rm_st_mouse_forget();
	if (mode == RM_KEYBOARD_AMIGA) rm_amiga_mouse(mouse.dx, mouse.dy, mouse.buttons);
	else rm_amiga_mouse_forget();
	return m | rm_keyboard_update(&keys, mode, rm_settings_get("input.keyboard"), launcher_type);
}

#ifdef RM_BOARD_ESP32_P4_EV
// Poll from an internal-RAM stack, not rm_launcher's PSRAM stack. The I2C
// driver's critical-section/interrupt path can run while the GBA is active.
static void touch_poll_task(void*) {
	for (;;) {
		TouchSample sample{};
		if (g_touch_enabled.load(std::memory_order_relaxed)) sample.count = hal_touch_read(sample.xs, sample.ys, 2);
		if (sample.count >= 0) {
			TouchSample pending;
			bool unread_press =
				sample.count == 0 && xQueuePeek(g_touch_samples, &pending, 0) == pdTRUE && pending.count > 0;
			if (g_touch_ready.load(std::memory_order_acquire) && !unread_press) {
				xQueueOverwrite(g_touch_samples, &sample);
			}
		}
		vTaskDelay(pdMS_TO_TICKS(20));
	}
}

static void touch_poll_start() {
	g_touch_enabled.store(rm_settings_get("input.touch") != 0, std::memory_order_relaxed);
	g_touch_samples = xQueueCreate(1, sizeof(TouchSample));
	if (!g_touch_samples ||
	    xTaskCreatePinnedToCore(touch_poll_task, "rm_touch", 4096, nullptr, 2, nullptr, 0) != pdPASS) {
		if (g_touch_samples) vQueueDelete(g_touch_samples);
		g_touch_samples = nullptr;
		printf("touch: couldn't start internal-stack poller\n");
	}
}
#endif

// Translates capacitive touch gestures into LAUNCHER_* button pulses.
static uint32_t touch_held(uint32_t now) {
	static struct {
		bool down = false, dragged = false, long_fired = false, two_finger = false;
		int16_t start_x = 0, start_y = 0, anchor_x = 0, anchor_y = 0;
		uint32_t down_ms = 0, last_poll_ms = 0;
	} s;

	bool touch_enabled = rm_settings_get("input.touch") != 0;
#ifdef RM_BOARD_ESP32_P4_EV
	g_touch_enabled.store(touch_enabled, std::memory_order_relaxed);
#endif
	if (!touch_enabled) {
		s.down = false;
#ifdef RM_BOARD_ESP32_P4_EV
		if (g_touch_samples) xQueueReset(g_touch_samples);
#endif
		return 0;
	}

#ifndef RM_BOARD_ESP32_P4_EV
	if (now - s.last_poll_ms < 20) return 0;
	s.last_poll_ms = now;
#endif

	uint16_t xs[2], ys[2];
#ifdef RM_BOARD_ESP32_P4_EV
	TouchSample sample;
	if (!g_touch_samples || xQueueReceive(g_touch_samples, &sample, 0) != pdTRUE) return 0;
	int n = sample.count;
	memcpy(xs, sample.xs, sizeof(xs));
	memcpy(ys, sample.ys, sizeof(ys));
#else
	int n = hal_touch_read(xs, ys, 2);
#endif
	if (n < 0) return 0;

	if (n > 0) {
		int16_t lx, ly;
		if (hal_display_rotated()) {
			lx = (int16_t)ys[0];
			ly = (int16_t)(RM_SCREEN_H - 1 - xs[0]);
		} else {
			lx = (int16_t)((uint32_t)xs[0] * RM_SCREEN_W / hal_display_width());
			ly = (int16_t)((uint32_t)ys[0] * RM_SCREEN_H / hal_display_height());
		}

		if (!s.down) {
			s.down = true;
			s.dragged = false;
			s.long_fired = false;
			s.two_finger = (n >= 2);
			s.start_x = s.anchor_x = lx;
			s.start_y = s.anchor_y = ly;
			s.down_ms = now;
			return 0;
		}
		if (n >= 2) s.two_finger = true;

		int16_t dx = lx - s.anchor_x;
		int16_t dy = ly - s.anchor_y;
		int16_t adx = dx < 0 ? -dx : dx;
		int16_t ady = dy < 0 ? -dy : dy;
		int16_t thresh = s.dragged ? 56 : 36;
		if (adx >= thresh || ady >= thresh) {
			s.dragged = true;
			s.anchor_x = lx;
			s.anchor_y = ly;
			if (adx >= ady) return dx > 0 ? LAUNCHER_LEFT : LAUNCHER_RIGHT;
			return dy > 0 ? LAUNCHER_UP : LAUNCHER_DOWN;
		}
		if (!s.dragged && !s.long_fired && (now - s.down_ms >= 650)) {
			s.long_fired = true;
			return LAUNCHER_SELECT;
		}
		return 0;
	}

	if (!s.down) return 0;
	s.down = false;
	if (s.dragged || s.long_fired) return 0;

	if (rm_game_runner_playing()) {
		if (s.two_finger || (s.start_x > 1020 && s.start_y < 120)) return LAUNCHER_HOME;
		return 0;
	}
	if (s.two_finger || (s.start_x < 260 && s.start_y > 600)) return LAUNCHER_B;
	if (s.start_x > 1020 && s.start_y < 120) return LAUNCHER_START;
	return LAUNCHER_A;
}

// ---- Game session ------------------------------------------------------------------
//
// The game runs on its own task (rm_game_runner) and presents straight to
// the display. While the UI owns the game (the in-game menu), LVGL shows a
// still of the last frame on its top layer, drawn into `still`.

struct Session {
	bool on = false;  // UI task
	lv_obj_t *layer = nullptr, *img = nullptr;
	lv_image_dsc_t dsc{};
	// RM_SCREEN_W x RM_SCREEN_H, allocated once at boot and kept: the bezel
	// while a game runs (has_bezel), and the in-game menu's still, drawn into
	// it (the game's picture in the bezel's window). Allocating 2 x 1.8 MB at
	// every game start fragmented PSRAM until a start failed.
	uint16_t* screen = nullptr;
	bool has_bezel = false;
	// The game task's latest frame, for the still: published to the UI task
	// by the runner's hand-over.
	const uint16_t* frame = nullptr;
	bool bits = false;  // it is a frame_1bit()
	rm_video_format_t fmt{};
	rm_video_rect_t rect{};
	uint8_t clear = 0;  // framebuffers whose borders still need drawing
	std::string sys, rom;       // the game's, for choosing the bezel again
};
static Session g_s;
// The game's frame rate, for the log: frames presented, and time spent presenting.
static std::atomic<uint32_t> g_gt_frames{0}, g_gt_present_us{0}, g_gt_blit_us{0};
static std::atomic<uint32_t> g_gt_emulated{0};  // frames emulated: the audio hand-off comes once a frame
static std::atomic<uint32_t> g_gt_skips{0};     // frames dropped because the presenter was still busy
// Game-task execution vs descheduled time (us): rm_game_runner_step() vs the
// vTaskDelay around it. Preemption inside step() counts as execution.
static std::atomic<uint32_t> g_gt_run_us{0}, g_gt_delay_us{0};
static bool g_wait_release;  // after the hotkey or quitting: ignore buttons until all are up

// The PPA scales in steps of 1/16, rounded down, so a picture can be smaller than
// its block, at the block's start. Moves the start to have it in the middle. The
// block still ends where it did, and is still large enough for the same step.
static void center_in_block(uint16_t* pos, uint16_t* size, uint16_t src) {
	uint32_t picture = (src * ((uint32_t)*size * 16 / src) + 15) / 16;
	uint16_t shift = (uint16_t)((*size - picture) / 2);
	*pos += shift;
	*size -= shift;
}

// Where the game's picture goes on the panel.
static void panel_rect(const rm_video_rect_t* r, bool bits, uint16_t* x, uint16_t* y, uint16_t* w, uint16_t* h) {
	uint16_t dst_x = r->dst_x, dst_y = r->dst_y, dst_w = r->dst_w, dst_h = r->dst_h;
	if (g_panel_scaled && g_s.has_bezel) {  // into the bezel's window
		dst_x = (uint16_t)(g_ui_dx + (uint32_t)dst_x * g_ui_dw / RM_SCREEN_W);
		dst_y = (uint16_t)(g_ui_dy + (uint32_t)dst_y * g_ui_dh / RM_SCREEN_H);
		dst_w = (uint16_t)((uint32_t)dst_w * g_ui_dw / RM_SCREEN_W);
		dst_h = (uint16_t)((uint32_t)dst_h * g_ui_dh / RM_SCREEN_H);
		center_in_block(&dst_x, &dst_w, r->src_w);
		center_in_block(&dst_y, &dst_h, r->src_h);
	} else if (g_panel_scaled) {
		dst_x = (uint16_t)((uint32_t)dst_x * g_disp_w / RM_SCREEN_W);
		dst_y = (uint16_t)((uint32_t)dst_y * g_disp_h / RM_SCREEN_H);
		dst_w = (uint16_t)((uint32_t)dst_w * g_disp_w / RM_SCREEN_W);
		dst_h = (uint16_t)((uint32_t)dst_h * g_disp_h / RM_SCREEN_H);
		// "Pixel perfect" isn't after that: the largest whole multiple for this
		// panel instead. Pixels of half the usual width (640x200, 512x224) get
		// twice as many rows, or the picture would be flat.
		const uint16_t rows = r->src_w >= 2 * r->src_h ? 2 : 1;
		const uint16_t k = std::min(g_disp_w / r->src_w, g_disp_h / (r->src_h * rows));
		if (r->whole && k) {
			dst_w = (uint16_t)(r->src_w * k);
			dst_h = (uint16_t)(r->src_h * rows * k);
			dst_x = (uint16_t)((g_disp_w - dst_w) / 2);
			dst_y = (uint16_t)((g_disp_h - dst_h) / 2);
		}
		// "Original" at half as much again (rm_video_fit()): on this panel, the
		// monochrome Atari ST has room for that with its square pixels.
		if (bits && r->dst_h * 2 == r->src_h * 3 && r->src_w * 3 / 2 <= g_disp_w && r->src_h * 3 / 2 <= g_disp_h) {
			dst_w = (uint16_t)(r->src_w * 3 / 2);
			dst_h = (uint16_t)(r->src_h * 3 / 2);
			dst_x = (uint16_t)((g_disp_w - dst_w) / 2);
			dst_y = (uint16_t)((g_disp_h - dst_h) / 2);
		}
	}
	*x = dst_x;
	*y = dst_y;
	*w = dst_w;
	*h = dst_h;
}

// What each framebuffer shows of the last frame_1bit(), to write only rows that
// have changed: a whole screen of pixels for each frame is much for the memory.
static struct Shown1bit {
	uint16_t* bits = nullptr;            // like the frame; without memory, all rows are written
	const uint16_t* fb = nullptr;        // the framebuffer; NULL: nothing that is still there
	uint16_t x = 0, y = 0, w = 0, h = 0;  // where
	uint32_t lost[16] = {};               // a bit for each of the frame's rows that something was drawn over
} g_shown_1bit[2];

static void blit_1bit(const uint16_t* frame, const rm_video_format_t* fmt, const rm_video_rect_t* r, uint16_t* fb,
                      uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
	Shown1bit* s = g_shown_1bit[1].fb == fb || (g_shown_1bit[0].fb && g_shown_1bit[0].fb != fb) ? &g_shown_1bit[1]
	                                                                                          : &g_shown_1bit[0];
	const bool same = s->bits && s->fb == fb && s->x == x && s->y == y && s->w == w && s->h == h;
	// Rows that were drawn over have to differ from the frame, whatever is in it
	const uint32_t words = fmt->w / 16;
	for (uint32_t i = 0; same && i < fmt->h && i < sizeof(s->lost) * 8; i++)
		if (s->lost[i / 32] >> i % 32 & 1) s->bits[i * words + r->src_x / 16] = ~frame[i * words + r->src_x / 16];
	memset(s->lost, 0, sizeof(s->lost));
	hal_blit_1bit(frame, fmt->w, r->src_x, r->src_y, r->src_w, r->src_h, fb, x, y, w, h, same ? s->bits : nullptr);
	if (s->bits) memcpy(s->bits, frame, (size_t)fmt->w * fmt->h / 8);
	s->fb = fb;
	s->x = x;
	s->y = y;
	s->w = w;
	s->h = h;
}

// Something else was drawn over these rows of the framebuffer, or over all.
static void shown_1bit_lost(const uint16_t* fb, const rm_video_format_t* fmt, uint32_t y, uint32_t rows) {
	for (Shown1bit& s : g_shown_1bit) {
		if (s.fb != fb) continue;
		if (!rows || !s.bits || !s.h || fmt->h > sizeof(s.lost) * 8) {
			s.fb = nullptr;
			continue;
		}
		const uint32_t from = y > s.y ? (y - s.y) * fmt->h / s.h : 0, to = (y + rows - s.y) * fmt->h / s.h + 1;
		for (uint32_t i = from; i <= to && i < fmt->h; i++) s.lost[i / 32] |= 1u << i % 32;
	}
}

// A frame onto the screen: scaled (and turned, on the Pi display) onto the
// back buffer, then swapped in at the panel's next frame.
// `bits`: a frame_1bit(), which only comes here if hal_blit_1bit() can show it
static void present_now(const uint16_t* frame, const rm_video_format_t* fmt, const rm_video_rect_t* r, bool refit,
                        bool bits = false) {
	hal_display_back_ready();  // the launcher's last switch may still be under way
	uint16_t* fb = hal_display_back_buffer();
	if (refit) g_s.clear = 2;  // both framebuffers
	if (g_s.clear) {  // the borders: the bezel, or black
		// The bezel goes where the launcher's picture does, which can leave an edge.
		if (!g_s.has_bezel || g_panel_scaled) hal_blit_fill(fb, 0, 0, g_disp_w, g_disp_h, 0);
		if (g_s.has_bezel)
			hal_blit_rgb565(g_s.screen, RM_SCREEN_W, RM_SCREEN_H, 0, 0, RM_SCREEN_W, RM_SCREEN_H, fb, g_ui_dx, g_ui_dy,
			                g_ui_dw, g_ui_dh);
		g_s.clear--;
		shown_1bit_lost(fb, fmt, 0, 0);
	}
	uint16_t dst_x, dst_y, dst_w, dst_h;
	panel_rect(r, bits, &dst_x, &dst_y, &dst_w, &dst_h);
	const uint32_t t0 = rm_micros();
	if (bits)
		blit_1bit(frame, fmt, r, fb, dst_x, dst_y, dst_w, dst_h);
	else
		hal_blit_rgb565(frame, fmt->w, fmt->h, r->src_x, r->src_y, r->src_w, r->src_h, fb, dst_x, dst_y, dst_w, dst_h);
	g_gt_blit_us.fetch_add(rm_micros() - t0, std::memory_order_relaxed);
	rm_fps_shown();
	if (rm_settings_get("game.show_fps")) {  // "Show frame rate": over the picture's bottom-left corner
		uint16_t w, h;
		const uint16_t* const img = rm_fps_image(rm_millis(), &w, &h);
		if (img && dst_y + dst_h >= RM_FPS_MARGIN + h) {  // not above the screen, in a bezel's tiny window
			const uint16_t y = dst_y + dst_h - RM_FPS_MARGIN - h;  // the systems' own notices are at the top
			hal_blit_rgb565(img, w, h, 0, 0, w, h, fb, dst_x + RM_FPS_MARGIN, y, w, h);
			if (bits) shown_1bit_lost(fb, fmt, y, h);
		}
	}
	// The switch completes at the panel's next frame, while the game emulates
	// the next one; the next present (or the launcher) waits for it first.
	hal_display_swap_begin();
}

// ---- Presenting in the background ---------------------------------------------
//
// The blit can be slow, and it used to run on the game task, so fewer
// frames were shown. Now the game copies its frame into a staging buffer
// (~0.3 ms; larger ones are swapped for it, see fill_stage()) and hands it
// to this task on core 0, which blits and swaps
// while the game emulates the next frame. A frame that comes while the last
// one is still being blitted is skipped; the game never waits.
//
// Not so for the Atari ST: this task would idle until the next frame, and in
// monochrome, faster than the panel with 71 frames/s, only every other one was
// shown. The Amiga's pictures of twice the width take so long to scale that every
// fifth one was lost. For these two such a frame goes to a second buffer and is
// presented right after the last one; a newer one takes its place there. The game
// waits for g_pmutex at most, which is never held during a blit.
static uint16_t* g_stage;          // the frame being presented
static uint16_t* g_stage_next;     // the frame waiting, if g_pwaiting
static bool g_pwaiting;            // g_pmutex guards it, g_pbusy, g_job_next and the buffers' swap
static SemaphoreHandle_t g_pmutex;
static const size_t STAGE_CAP = 640 * 400 * 2;  // the largest frame (Atari ST, monochrome)
static uint16_t* g_stage_arena;    // the one of the two that is in the arena, if any
static uint16_t* g_stage_heap[2];  // the others, to free: with present_swap() the game draws in them too
static std::atomic<bool> g_pbusy{false};  // a frame handed over and not yet on screen
static std::atomic<bool> g_pending_refit{false};  // a refit asked for while a frame was skipped
static SemaphoreHandle_t g_psem;
struct PresentJob {
	rm_video_format_t fmt;
	rm_video_rect_t rect;
	bool refit;
	bool bits;  // a frame_1bit()
};
static PresentJob g_job, g_job_next;

static void presenter_task(void*) {
	for (;;) {
		xSemaphoreTake(g_psem, portMAX_DELAY);
		for (bool more = true; more;) {
			uint32_t t0 = rm_micros();
			present_now(g_stage, &g_job.fmt, &g_job.rect, g_job.refit, g_job.bits);
			g_gt_present_us.fetch_add(rm_micros() - t0, std::memory_order_relaxed);
			g_gt_frames.fetch_add(1, std::memory_order_relaxed);
			xSemaphoreTake(g_pmutex, portMAX_DELAY);
			more = g_pwaiting;
			if (more) {
				std::swap(g_stage, g_stage_next);
				g_job = g_job_next;
				g_pwaiting = false;
				g_s.frame = g_stage;  // the menu's still comes from the frame last presented
				g_s.bits = g_job.bits;
				g_s.fmt = g_job.fmt;
				g_s.rect = g_job.rect;
			} else {
				g_pbusy = false;
			}
			xSemaphoreGive(g_pmutex);
		}
	}
}

static void free_stages() {
	for (uint16_t*& b : g_stage_heap) {  // (the arena's is given back with it)
		free(b);
		b = nullptr;
	}
	g_stage = g_stage_next = g_stage_arena = nullptr;
	for (Shown1bit& s : g_shown_1bit) {
		free(s.bits);
		s = {};
	}
}

// Until the presenter is done with the frame it has (before the UI draws).
static void present_idle() {
	while (g_pbusy) vTaskDelay(1);
}

// The frame for one of the buffers: copied, or with `swap` put in its place, and the
// game gets what was there. An Amiga's picture of twice the width took 6 ms to copy.
static void fill_stage(uint16_t*& stage, const uint16_t*& frame, size_t bytes, bool swap) {
	if (swap) {
		uint16_t* const was = stage;
		stage = (uint16_t*)frame;
		frame = was;
	} else if (stage != frame) {  // (shown again after the menu, it can be there already)
		memcpy(stage, frame, bytes);
	}
}

// Gives the presenter a frame, on the game task. With `swap` (only if there is a
// second buffer) returns the one that the game has instead of the frame's now.
static const uint16_t* hand_over(const uint16_t* frame, size_t bytes, const rm_video_format_t* fmt,
                                 const rm_video_rect_t* r, bool refit, bool bits, bool swap = false) {
	if (refit) g_pending_refit = true;
	if (g_pbusy && !g_stage_next) {  // still on the last one: skip this frame
		g_gt_skips.fetch_add(1, std::memory_order_relaxed);
		return frame;
	}
	if (g_stage_next) {
		xSemaphoreTake(g_pmutex, portMAX_DELAY);
		const bool busy = g_pbusy;
		if (busy) {  // this frame is next
			if (g_pwaiting) g_gt_skips.fetch_add(1, std::memory_order_relaxed);
			fill_stage(g_stage_next, frame, bytes, swap);
			g_job_next = {*fmt, *r, g_pending_refit || (g_pwaiting && g_job_next.refit), bits};
			g_pending_refit = false;
			g_pwaiting = true;
		}
		xSemaphoreGive(g_pmutex);
		if (busy) return frame;
	}
	// The presenter is idle until g_psem
	fill_stage(g_stage, frame, bytes, swap);
	g_job.fmt = *fmt;
	g_job.rect = *r;
	g_job.refit = g_pending_refit;
	g_job.bits = bits;
	g_pending_refit = false;
	g_s.frame = g_stage;  // the menu's still comes from the frame last presented
	g_s.bits = bits;
	g_s.fmt = *fmt;
	g_s.rect = *r;
	g_pbusy = true;
	xSemaphoreGive(g_psem);
	return frame;
}

static const rm_game_platform_t g_game_platform = {
	[](void*) { return (uint32_t)rm_millis(); },
	// Present, on the game task: handed to the presenter (or done here when
	// there's no staging buffer).
	[](const uint16_t* frame, const rm_video_format_t* fmt, const rm_video_rect_t* r, bool refit, void*) {
		size_t bytes = (size_t)fmt->w * fmt->h * 2;
		if (!g_stage || !g_psem || bytes > STAGE_CAP) {
			present_idle();
			uint32_t t0 = rm_micros();
			present_now(frame, fmt, r, refit || g_pending_refit);
			g_pending_refit = false;
			g_gt_present_us.fetch_add(rm_micros() - t0, std::memory_order_relaxed);
			g_gt_frames.fetch_add(1, std::memory_order_relaxed);
			g_s.frame = frame;
			g_s.bits = false;
			g_s.fmt = *fmt;
			g_s.rect = *r;
			return;
		}
		hand_over(frame, bytes, fmt, r, refit, false);
	},
	[](const int16_t* samples, uint32_t n, void*) {
		rm_audio_ring_push(samples, n);
		g_gt_emulated.fetch_add(1, std::memory_order_relaxed);
		rm_fps_emulated();  // the core hands over audio once a frame
	},
	[](void*) { rm_audio_ring_pause(); },
	[](void*) {
		rm_audio_ring_set_volume(rm_audio_ring_volume_for_percent(rm_settings_get("sound.volume")));
		rm_audio_ring_restart();
	},
	nullptr,
	[](const uint16_t* frame, const rm_video_format_t* fmt, const rm_video_rect_t* r, bool refit, void*) {
		uint16_t x, y, w, h;
		panel_rect(r, true, &x, &y, &w, &h);
		// (The menu's still needs the second buffer.)
		if (!g_stage || !g_stage_next || !g_psem || (size_t)fmt->w * fmt->h * 2 > STAGE_CAP ||
		    !hal_blit_1bit_fits(r->src_x, r->src_w, r->src_h, x, y, w, h))
			return false;
		hand_over(frame, (size_t)fmt->w * fmt->h / 8, fmt, r, refit, true);
		return true;
	},
	[](uint16_t* frame, const rm_video_format_t* fmt, const rm_video_rect_t* r, bool refit, void*) -> uint16_t* {
		const size_t bytes = (size_t)fmt->w * fmt->h * 2;
		if (!g_stage || !g_stage_next || !g_psem || bytes > STAGE_CAP) return nullptr;
		return (uint16_t*)hand_over(frame, bytes, fmt, r, refit, false, true);
	},
};

// A game that runs late doesn't sleep between frames, but the launcher task
// (lower priority, same core) must still read the buttons: it's asked to, and
// the game goes on as soon as it has, usually well within the tick it slept before.
static SemaphoreHandle_t g_input_ask, g_input_done;

static void input_turn() {
	if (!g_input_ask || !g_input_done) {
		vTaskDelay(1);
		return;
	}
	xSemaphoreTake(g_input_done, 0);  // from a turn nobody asked for
	xSemaphoreGive(g_input_ask);
	xSemaphoreTake(g_input_done, 1);
}

static void game_task(void*) {
	// Debug: heap floor while a game runs — if min-free approaches zero the
	// "weird crashes" are allocation failures, not emulator bugs.
	static int heap_log_count;
	for (;;) {
		if (++heap_log_count >= 1200) {  // ~every 6 s at the 200 Hz tick
			heap_log_count = 0;
			// "internal" counts the slow LP SRAM too; only L2MEM has MALLOC_CAP_DMA.
			const uint32_t l2mem = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
			printf("heap game: internal free %u KB (min %u KB), of it L2MEM %u KB (largest block %u KB), "
			       "PSRAM free %u KB (min %u KB)\n",
			       (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
			       (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
			       (unsigned)(heap_caps_get_free_size(l2mem) / 1024),
			       (unsigned)(heap_caps_get_largest_free_block(l2mem) / 1024),
			       (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
			       (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM) / 1024));
		}
		uint32_t t0 = rm_micros();
		bool stepping = rm_game_runner_step();
		uint32_t t1 = rm_micros();
		if (stepping && rm_game_runner_behind()) input_turn();
		else vTaskDelay(stepping ? 1 : pdMS_TO_TICKS(5));
		g_gt_run_us.fetch_add(t1 - t0, std::memory_order_relaxed);
		g_gt_delay_us.fetch_add(rm_micros() - t1, std::memory_order_relaxed);
	}
}

// The bezel for the game in g_s (src/video/rm_bezel), and the game fitted
// into its window; none: the whole screen. Only while the game task is idle
// (before the start, or with the in-game menu up).
static void choose_bezel() {
	g_s.has_bezel = false;
	rm_bezel_t b;
	if (!rm_bezel_for_game(CARD, g_s.sys.c_str(), g_s.rom.c_str(), &b)) {
		rm_game_set_viewport(0, 0, 0, 0);
		return;
	}
	int r = launcher_bezel_load_into(b.png, g_s.screen);
	if (r == 1) {
		g_s.has_bezel = true;
		rm_game_set_viewport(b.x, b.y, b.w, b.h);
		printf("bezel: %s, window %ux%u at %u,%u\n", b.png, b.w, b.h, b.x, b.y);
		return;
	}
	// A 1920x1080 bezel takes more memory to convert than the board has
	// beside the launcher: the card is prepared on a computer instead.
	char cached[256];
	launcher_bezel_cache_file(b.png, cached, sizeof(cached));
	if (r == 0)
		printf("bezel: %s isn't prepared: no %s (run launcher_host <card> --prepare on a computer)\n", b.png, cached);
	else printf("bezel: couldn't read the prepared %s\n", b.png);
	rm_game_set_viewport(0, 0, 0, 0);
}

// A word in the middle of the screen, drawn at once, for the seconds a game
// takes to load or to give the launcher back its pictures.
static lv_obj_t* show_note(lv_obj_t* parent, const char* text) {
	lv_obj_t* note = lv_label_create(parent);
	lv_label_set_text(note, text);
	lv_obj_set_style_text_font(note, &lv_font_montserrat_40, 0);
	lv_obj_set_style_text_color(note, lv_color_white(), 0);
	lv_obj_set_style_bg_color(note, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(note, LV_OPA_70, 0);
	lv_obj_set_style_pad_all(note, 24, 0);
	lv_obj_set_style_radius(note, 12, 0);
	lv_obj_center(note);
	lv_refr_now(nullptr);
	return note;
}

static bool game_start_now(const rm_system_t* sys, const rm_entry_t* entry, char* err, size_t cap) {
	char path[512];
	rm_catalog_entry_path(sys, entry, path, sizeof(path));
	// Saves: <card>/retro_metro/saves/<system>/<rom file without extension>.*
	std::string stem = entry->file;
	if (size_t dot = stem.rfind('.'); dot != std::string::npos) stem.resize(dot);
	std::string dir = std::string(CARD) + "/retro_metro/saves/" + sys->info->id;
	mkdir((std::string(CARD) + "/retro_metro").c_str(), 0777);
	mkdir((std::string(CARD) + "/retro_metro/saves").c_str(), 0777);
	mkdir(dir.c_str(), 0777);
	std::string saves = dir + "/" + stem;
#ifdef MGBA_BENCH
	saves = dir + "/_bench";  // the benchmark leaves the player's own saves alone
#endif
	g_s.sys = sys->info->id;
	g_s.rom = entry->file;
	choose_bezel();
	// The launcher's cached pictures (covers, up to LV_CACHE_DEF_SIZE) give
	// their PSRAM to the game; they're decoded again afterwards.
	auto psram = [](const char* when) {
		printf("mem %s: PSRAM %u KB free (largest block %u KB)\n", when,
		       (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
		       (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
	};
	psram("in the list");
	lv_image_cache_drop(nullptr);
	psram("without the image cache");
	// The flattened city's block is the game's arena: the ROM and the SNES
	// buffers go into it (a 4 MB SNES ROM needs one block that big, and after
	// a few games nothing else is).
	size_t lent;
	void* block = launcher_release_memory(&lent);
	rm_arena_set(block, lent);
	psram("without the city");
	if (!rm_game_start(&g_game_platform, sys->info->id, path, saves.c_str(), entry->name, err, cap)) {
		rm_arena_set(nullptr, 0);
		launcher_restore_memory();
		return false;
	}
	// The presenter's staging buffer: from what's left of the arena, or the
	// heap (freed when the game stops); without one, frames present on the
	// game task as before.
	g_stage = (uint16_t*)rm_arena_alloc(STAGE_CAP);
	g_stage_arena = g_stage;
	if (!g_stage) g_stage = g_stage_heap[0] = (uint16_t*)heap_caps_aligned_alloc(128, STAGE_CAP, MALLOC_CAP_SPIRAM);
	const bool has_1bit = rm_game_machine()->frame_1bit;
	// Only where it helps: the GBA needs all its time and gains nothing from it
	if (has_1bit || !strcmp(sys->info->id, "amiga"))
		g_stage_next = g_stage_heap[1] = (uint16_t*)heap_caps_aligned_alloc(128, STAGE_CAP, MALLOC_CAP_SPIRAM);
	if (has_1bit) {
		for (Shown1bit& s : g_shown_1bit) s.bits = (uint16_t*)heap_caps_malloc(STAGE_CAP / 16, MALLOC_CAP_SPIRAM);
	}
	g_pwaiting = false;
	g_pbusy = false;
	g_pending_refit = false;
	g_gt_skips = 0;
	g_gt_run_us = 0;
	g_gt_delay_us = 0;
	g_s.frame = nullptr;
	g_s.clear = 2;
	// The still for the in-game menu, on LVGL's top layer (drawn only then).
	g_s.dsc = {};
	g_s.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
	g_s.dsc.header.cf = LV_COLOR_FORMAT_RGB565;
	g_s.dsc.header.w = RM_SCREEN_W;
	g_s.dsc.header.h = RM_SCREEN_H;
	g_s.dsc.header.stride = RM_SCREEN_W * 2;
	g_s.dsc.data = (const uint8_t*)g_s.screen;
	g_s.dsc.data_size = (uint32_t)RM_SCREEN_W * RM_SCREEN_H * 2;
	g_s.layer = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(g_s.layer);
	lv_obj_set_size(g_s.layer, RM_SCREEN_W, RM_SCREEN_H);
	lv_obj_set_style_bg_color(g_s.layer, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(g_s.layer, LV_OPA_COVER, 0);
	g_s.img = lv_image_create(g_s.layer);
	lv_image_set_src(g_s.img, &g_s.dsc);
	const rm_machine_t* m = rm_game_machine();
	printf("game: %s (%s, %s)\n", path, m->name, m->info());
	printf("free heap: internal %u KB (min %u KB), PSRAM %u KB\n",
	       (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
	       (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
	       (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
	g_s.on = true;
	rm_game_runner_begin();  // the game task has it from here
	return true;
}

// The scraper and the web file manager, off while a game is loaded.
static void net_pause(bool paused) {
	rm_scrape_pause(paused);
	rm_web_pause(paused);
}

static bool game_start(const rm_system_t* sys, const rm_entry_t* entry, char* err, size_t cap) {
	net_pause(true);  // the card is the game's while it plays
	lv_obj_t* loading = show_note(lv_layer_top(), "Loading...");
	bool ok = game_start_now(sys, entry, err, cap);
	lv_obj_delete(loading);
	if (!ok) net_pause(false);
	return ok;
}

// The game's last frame, scaled into the screen buffer for the in-game
// menu's still (the UI owns the game now): over the bezel, inside its
// window, or over black. The window is black in a prepared bezel and the
// game covers its picture every frame, so the bezel needs no restoring
// afterwards, except where the picture's place changes (wipe_still()).
static rm_video_rect_t g_still_rect;
static void make_still() {
	if (!g_s.has_bezel) memset(g_s.screen, 0, (size_t)RM_SCREEN_W * RM_SCREEN_H * 2);
	const uint16_t* frame = g_s.frame;
	if (frame && g_s.bits) {  // as RGB565, in the buffer that no frame waits in now
		const size_t n = (size_t)g_s.fmt.w * g_s.fmt.h;
		for (size_t i = 0; i < n; i++) g_stage_next[i] = frame[i / 16] >> (15 - i % 16) & 1 ? 0xffff : 0;
		frame = g_stage_next;
	}
	if (frame) rm_video_blit_rgb565(frame, g_s.fmt.w, g_s.screen, RM_SCREEN_W, &g_s.rect);
	g_still_rect = g_s.rect;
	g_clear_edges = 2;
	if (g_s.img) lv_obj_invalidate(g_s.img);
}

// Before the game resumes: the bezel's window black again where the still's
// picture was (the picture's place may change: an aspect setting).
static void wipe_still() {
	if (!g_s.has_bezel) return;
	const rm_video_rect_t& r = g_still_rect;
	for (uint32_t y = r.dst_y; y < (uint32_t)r.dst_y + r.dst_h && y < RM_SCREEN_H; y++)
		memset(&g_s.screen[y * RM_SCREEN_W + r.dst_x], 0, (size_t)r.dst_w * 2);
}

static void game_stop() {  // the UI owns the game (from the in-game menu)
	if (!g_s.on) return;
	present_idle();
	rm_game_stop();  // exit state, battery save
	rm_game_runner_end();
	free_stages();
	g_s.on = false;
	g_s.has_bezel = false;
	// Reloading the launcher's city takes a few seconds: say so over the still.
	show_note(g_s.layer, "Quitting...");
	rm_arena_set(nullptr, 0);  // the game has stopped: the block is the launcher's again
	launcher_restore_memory();
	lv_obj_delete(g_s.layer);
	g_s.layer = g_s.img = nullptr;
	lv_obj_invalidate(lv_screen_active());  // the launcher, whole, over the last game frame...
	g_have_prev = false;                    // ...into both framebuffers
	g_wait_release = true;
	printf("%s\n", "game: stopped");
	net_pause(false);
}

static bool game_action(const char* id) {
	char note[160];
	switch (rm_game_action(id, note, sizeof(note))) {
		case RM_GAME_ACTION_DONE:
			printf("game: %s\n", note);
			// Saving and loading say so for a moment ("Saved to slot 2"), over the
			// paused game, then it resumes by itself: a tester couldn't tell
			// whether a save had happened.
			if (!strcmp(id, "game.save") || !strcmp(id, "game.load") || !strncmp(id, "game.program:", 13)) {
				lv_obj_t* n = show_note(lv_layer_top(), note);
				rm_delay(strlen(note) > 40 ? 4000 : 1000);  // a reason to read
				lv_obj_delete(n);
			}
			launcher_game_menu_close();  // back to the game, which resumes
			return true;
		case RM_GAME_ACTION_QUIT:
			launcher_game_menu_close();
			game_stop();
			if (rm_game_take_program_saved()) launcher_system_changed("zxspectrum", "Adding your programs...");
			return true;
		default: return false;  // DECLINED: the menu explains
	}
}

// Every input tick: the game if it runs, else the launcher.
static void drive(uint32_t held, uint32_t now) {
	if (g_s.on) {
		rm_game_runner_set_input(held);
		if (rm_game_runner_take_menu()) {  // the game task paused for the hotkey: the game is ours
			present_idle();  // the last frame on screen, and the staging buffer still
			make_still();
			launcher_game_menu(rm_game_title());
			g_wait_release = true;  // the hotkey's own buttons don't drive the menu
			return;
		}
		if (rm_game_runner_playing()) return;  // the profiler toggle lives in the in-game menu now
		if (!launcher_game_menu_is_open()) {  // the menu closed: back to the game task
			wipe_still();
			rm_game_runner_resume();
			return;
		}
	}
	if (g_wait_release) {
		if (held) {
			launcher_input(0, now);
			return;
		}
		g_wait_release = false;
	}
	launcher_input(held, now);
}

// ---- The launcher's platform -------------------------------------------------------

static void on_play(const rm_system_t* sys, const rm_entry_t* game, void*) {
	if (!rm_machine_for(sys->info->id)) {
		launcher_message("Not yet", "There's no emulator for this system yet.");
		return;
	}
	UBaseType_t free_stack_words = uxTaskGetStackHighWaterMark(nullptr);
	printf("launcher stack before game start: %u bytes minimum free\n",
	       (unsigned)(free_stack_words * sizeof(StackType_t)));
	char err[128];
	if (!game_start(sys, game, err, sizeof(err))) launcher_message("Can't start this game", err);
}

static bool on_action(const char* id, void*) {
	if (!strncmp(id, "game.", 5)) return game_action(id);
	if (!strcmp(id, "rescan") || !strcmp(id, "rescan.auto")) {  // .auto: after a web upload, no "done" box
		launcher_rescan_prepare();
		rm_theme_scan(CARD, log_line);
		rm_settings_set_choices("ui.theme", rm_theme_choices());
		size_t n = rm_catalog_scan(CARD, log_line);
		launcher_art_begin(CARD);
		while (launcher_art_step()) {
		}
		launcher_reload();
		if (id[6]) return true;
		char msg[128];
		snprintf(msg, sizeof(msg), "Found %u systems with games.", (unsigned)n);
		launcher_message("Rescan done", msg);
		return true;
	}
	if (!strcmp(id, "bt.pair")) {
		if (bt_gamepad_pair()) {
			launcher_message("Pair a Bluetooth controller",
			                 "On the PS5 controller, hold Create and PS until its light flashes quickly.\n\nThe search "
			                 "takes up to 30 seconds. Its result is in Bluetooth status.");
			return true;
		}
		switch (bt_gamepad_state()) {
			case BT_GAMEPAD_SEARCHING: break;  // already at it
			case BT_GAMEPAD_CONNECTED:
				launcher_message("Already connected",
				                 "Switch the connected controller off first: hold PS for 10 seconds.");
				break;
			case BT_GAMEPAD_ON: launcher_message("The search didn't start", "Please try again."); break;
			case BT_GAMEPAD_BUSY:
				launcher_message("Please wait", "Bluetooth is being switched on or off.");
				break;
			case BT_GAMEPAD_NO_RADIO:
				launcher_message("The ESP32 doesn't answer",
				                 "Check its power, wiring and firmware, then switch Bluetooth off and on.");
				break;
			case BT_GAMEPAD_FAILED:
				launcher_message("Bluetooth isn't working", "Switch it off and on in Controller settings.");
				break;
			case BT_GAMEPAD_OFF:
				launcher_message("Bluetooth isn't on", "Switch it on in Controller settings.");
				break;
		}
		return true;
	}
	if (!strcmp(id, "sound.test")) {  // the chime, through the amp on D2-D4, at the volume setting
		rm_audio_ring_set_volume(rm_audio_ring_volume_for_percent(rm_settings_get("sound.volume")));
		rm_audio_ring_restart();
		static int16_t buf[RM_AUDIO_RING_MAX_FRAME];
		uint32_t n, t0 = rm_millis();
		for (uint32_t f = 0; (n = rm_audio_test_tone_frame(f, RM_GAME_SAMPLE_RATE, buf, RM_AUDIO_RING_MAX_FRAME));
		     f++) {
			rm_audio_ring_push(buf, n);
			while (rm_millis() - t0 < (f + 1) * 1000 / 60) rm_delay(1);
		}
		rm_delay(80);  // the ring's last ~32 ms play out
		rm_audio_ring_pause();
		return true;
	}
	if (!strcmp(id, "restart")) {
		rm_settings_save();
		rm_delay(100);
		esp_restart();
	}
	return false;
}

static bool on_info(const char* id, char* out, size_t cap, void*) {
	if (!strcmp(id, "game.slot.info")) return rm_game_slot_info(out, cap), true;
	if (!strcmp(id, "game.program")) return rm_game_program_name(out, cap);
	if (!strncmp(id, "game.program.exists:", 20)) return rm_game_program_exists(id + 20);
	if (!strncmp(id, "pad.", 4)) {
		hal_gamepad_state_t s;
		int slot = atoi(id + 4) - 1;
		if (slot < 0 || slot >= HAL_GAMEPAD_MAX || !hal_gamepad_get(slot, &s))
			return snprintf(out, cap, "Not connected"), true;
		return snprintf(out, cap, "%s%s", s.name, s.supported || s.keyboard ? "" : " (not supported)"), true;
	}
	if (!strcmp(id, "bt.status")) {
		if (!BT_GAMEPAD_AVAILABLE) return false;  // the launcher leaves Bluetooth's rows out
		const char* text = "Off";
		switch (bt_gamepad_state()) {
			case BT_GAMEPAD_OFF: break;
			case BT_GAMEPAD_BUSY: text = "Please wait..."; break;
			case BT_GAMEPAD_ON: text = "On, press PS to connect"; break;
			case BT_GAMEPAD_SEARCHING: text = "Searching..."; break;
			case BT_GAMEPAD_CONNECTED: text = "Connected"; break;
			case BT_GAMEPAD_NO_RADIO: text = "The ESP32 doesn't answer"; break;
			case BT_GAMEPAD_FAILED:
				text = rm_settings_get("input.bluetooth") ? "Didn't start" : "Didn't switch off";
				break;
		}
		return snprintf(out, cap, "%s", text), true;
	}
	if (!strcmp(id, "version")) {
#if RM_CPU_400MHZ
		return snprintf(out, cap, "%s, test with the CPU at %u MHz", RETRO_METRO_VERSION,
		                (unsigned)esp_rom_get_cpu_ticks_per_us()),
		       true;
#else
		return snprintf(out, cap, "%s", RETRO_METRO_VERSION), true;
#endif
	}
	if (!strcmp(id, "hardware")) return snprintf(out, cap, "Metro ESP32-P4, %s", hal_display_name()), true;
	if (!strcmp(id, "storage")) {
		uint64_t total_bytes = 0, free_bytes = 0;
		if (esp_vfs_fat_info(CARD, &total_bytes, &free_bytes) == ESP_OK && total_bytes > 0) {
			double total = total_bytes / 1e9, free_gb = free_bytes / 1e9;
			return snprintf(out, cap, "%.1f GB free of %.1f GB", free_gb, total), true;
		}
		return snprintf(out, cap, "unavailable"), true;
	}
	return false;
}

static void on_setting(const char* key, int value, void*) {
	if (!strcmp(key, "input.bluetooth")) bt_gamepad_set_enabled(value != 0);
	if (!strcmp(key, "system.brightness")) hal_display_set_backlight((uint8_t)value);
	// The arcade rotation, changed in the in-game menu (the game is ours), can
	// call for another bezel (upright or on its side); it shows when it resumes.
	if (g_s.on && !strncmp(key, "game.arcade_rotation", 20)) choose_bezel();
}

static const launcher_platform_t g_platform = {on_play, on_action, on_info, on_setting, nullptr};

// ---- Startup -------------------------------------------------------------------------

static void scan_task(void*) {
	rm_catalog_job_run(CARD);
	vTaskDelete(nullptr);
}

// The splash while the card is scanned (on core 0) and the box art cached.
static void splash_and_scan() {
	// A parallax panorama, flattened: scaling and blending its layers every
	// frame ran the launcher at 2-6 fps here (DEVNOTES #55).
	launcher_set_flat_panorama(true);
	launcher_set_jpeg(false);  // theme backgrounds: no hardware JPEG decoding yet
	launcher_set_splash_sound_delay(0);
	launcher_splash(ART);
	rm_catalog_job_reset();
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY)
	if (xTaskCreatePinnedToCoreWithCaps(scan_task, "rm_scan", SCAN_STACK, nullptr, 2, nullptr, 0, MALLOC_CAP_SPIRAM) !=
	    pdPASS)
#else
	if (xTaskCreatePinnedToCore(scan_task, "rm_scan", SCAN_STACK, nullptr, 2, nullptr, 0) != pdPASS)
#endif
		fatal("scan", "couldn't start the scan task");
	uint32_t t0 = rm_millis();
	size_t n = 0;
	char line[128];
	for (;;) {
		bool done = rm_catalog_job_done(&n);
		if (rm_catalog_job_status(line, sizeof(line))) {
			printf("%s\n", line);
			char status[96];
			snprintf(status, sizeof(status), "SCANNING  %.80s", line);
			launcher_splash_status(status);
		}
		if (done) break;
		lv_timer_handler();
		rm_delay(5);
	}
	printf("catalog: %u systems in %lu ms\n", (unsigned)n, (unsigned long)(rm_millis() - t0));
	if (!n) printf("catalog: %s\n", rm_catalog_error());
	launcher_art_begin(CARD);
	t0 = rm_millis();
	while (launcher_art_step()) lv_timer_handler();
	if (launcher_art_built())
		printf("art cache: %u pictures in %lu ms\n", (unsigned)launcher_art_built(), (unsigned long)(rm_millis() - t0));
	launcher_splash_status("READY");
	while (!launcher_splash_ready()) {
		lv_timer_handler();
		rm_delay(5);
	}
}

static void app_setup() {
	printf("\nRetro_Metro %s\n", RETRO_METRO_VERSION);

	if (!hal_storage_mount(true)) fatal("SD card", hal_storage_last_error());
	rm_theme_scan(CARD, log_line);
	rm_settings_set_choices("ui.theme", rm_theme_choices());
	rm_bezel_scan(CARD);
	rm_settings_set_choices("game.bezel", rm_bezel_choices());
	rm_settings_set_store([]() { return hal_board_store_read("settings"); },
	                      [](const char* text) { return hal_board_store_write("settings", text); });
	rm_settings_load((std::string(CARD) + "/retro_metro/settings.json").c_str());

	screen_begin();
	g_s.screen = (uint16_t*)heap_caps_aligned_calloc(128, 1, (size_t)RM_SCREEN_W * RM_SCREEN_H * 2, MALLOC_CAP_SPIRAM);
	if (!g_s.screen) fatal("screen buffer", "out of PSRAM");

	// Sound out first, then any game (DEVNOTES #39).
	rm_audio_ring_init(RM_AUDIO_RING_TARGET_DEFAULT);
	if (!hal_audio_init(RM_GAME_SAMPLE_RATE)) printf("audio: %s (playing silently)\n", hal_audio_last_error());
	else printf("audio: %s\n", hal_audio_last_error());
	if (!hal_gamepad_init(log_line)) printf("gamepads: %s\n", hal_gamepad_last_error());

#ifdef RM_BOARD_ESP32_P4_EV
	// Init ESP-Hosted SDIO after SD_MMC/Display/Audio/USB, but BEFORE game_task (32 KB)
	// and splash_and_scan() fragment internal DMA RAM.
	if (!hal_net_init()) printf("wifi pre-init: %s\n", hal_net_last_error());
#endif

	rm_net_begin(CARD);
	rm_net_set_store([]() { return hal_board_store_read("wifi"); },
	                 [](const char* text) { return hal_board_store_write("wifi", text); });
	rm_scrape_begin(CARD);
	rm_web_begin(CARD, [](uint64_t* total, uint64_t* free_bytes) {
		return esp_vfs_fat_info(CARD, total, free_bytes) == ESP_OK && *total != 0;
	});
	rm_web_set_log([](const char* line) { printf("%s\n", line); });
	rm_net_web(rm_settings_get("net.web") != 0);
	rm_net_set_log([](const char* line) { printf("%s\n", line); });
	rm_net_set_clock([](int64_t when) {  // the board's clock: localtime(), and the SD card's file times
		struct timeval tv = {(time_t)when, 0};
		settimeofday(&tv, nullptr);
	});
#if defined(RM_BOARD_ESP32_P4_EV) && defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY)
	BaseType_t net_ok = xTaskCreatePinnedToCoreWithCaps([](void*) { rm_net_run(); }, "rm_net", NET_STACK, nullptr, 1,
	                                                    nullptr, 0, MALLOC_CAP_SPIRAM);
#else
	BaseType_t net_ok =
		xTaskCreatePinnedToCore([](void*) { rm_net_run(); }, "rm_net", NET_STACK, nullptr, 1, nullptr, 0);
#endif
	if (net_ok == pdPASS) rm_net_enable(rm_settings_get("net.wifi") != 0);
	else printf("%s\n", "wifi: couldn't start its task");
	g_input_ask = xSemaphoreCreateBinary();
	g_input_done = xSemaphoreCreateBinary();
	// No MALLOC_CAP_SPIRAM: the game task's stack must stay in internal RAM
	// (see GAME_STACK above); only ~42 KB are free there while gaming.
	// Prio 5 on core 1: the emulator must never queue behind the Arduino
	// loopTask or driver work while a game is running.
	if (xTaskCreatePinnedToCore(game_task, "rm_game", GAME_STACK, nullptr, 5, nullptr, 1) != pdPASS)
		fatal("game", "couldn't start the game task");
	g_pmutex = xSemaphoreCreateMutex();
	g_psem = xSemaphoreCreateBinary();
	// Internal stack on purpose: the PPA blit path hands queue buffers that
	// live on this stack to the display driver — PSRAM stack memory broke
	// that (interrupt watchdog in ppa_do_scale_rotate_mirror).
	if (!g_pmutex || !g_psem || xTaskCreatePinnedToCore(presenter_task, "rm_present", 4096, nullptr, 4, nullptr, 0) != pdPASS)
		g_psem = nullptr;  // presents stay on the game task

  // Put small LVGL / catalog / std::string allocations in PSRAM from here on,
  // after IDF drivers (display, PPA/DMA2D, audio, USB) have allocated their
  // internal control structs and spinlocks.
	heap_caps_malloc_extmem_enable(0);

	splash_and_scan();
	launcher_create(ART, &g_platform);
#ifdef RM_BOARD_ESP32_P4_EV
	if (g_touch_samples) xQueueReset(g_touch_samples);
	g_touch_ready.store(true, std::memory_order_release);
#endif
	if (rm_settings_get("input.bluetooth")) bt_gamepad_set_enabled(true);
	printf("ready: free internal %u KB, PSRAM %u KB\n", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
	       (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
}

// Every 10 s, for bring-up: free and lowest-ever internal RAM, free PSRAM.
static void log_memory() {
	static uint32_t last;
	if (rm_millis() - last < 10000) return;
	last = rm_millis();
	// Not the largest free block: heap_caps_get_largest_free_block() walks the
	// whole heap with interrupts off on this core, and in a game (a fragmented
	// PSRAM heap) that held off the display's frame interrupt: the 7" flashed
	// white for ~100 ms right after these lines (DEVNOTES #65). Free sizes are
	// counters, instant. The largest block is logged at a game start.
	printf("mem: internal %u KB free (lowest %u KB), PSRAM %u KB free\n",
	       (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
	       (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
	       (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
	if (uint32_t n = g_gt_frames.load(std::memory_order_relaxed)) {
		uint32_t e = g_gt_emulated.load(std::memory_order_relaxed);
		uint32_t skips = g_gt_skips.exchange(0, std::memory_order_relaxed);
		uint32_t run = g_gt_run_us.exchange(0, std::memory_order_relaxed);
		uint32_t dly = g_gt_delay_us.exchange(0, std::memory_order_relaxed);
		uint64_t catchup = 0, pacing_skips = 0;
		rm_game_frame_stats(&catchup, &pacing_skips);
		printf(
			"game: %.1f frames/s emulated, %.1f shown; catch-up %lu, presenter skips %u, pacing skips %lu; "
			"task %.0f ms run / %.0f ms idle; per frame shown: %.1f ms presenting, %.1f ms of it scaling\n",
			e / 10.0, n / 10.0, (unsigned long)catchup, skips, (unsigned long)pacing_skips, run / 1000.0, dly / 1000.0,
			g_gt_present_us.load(std::memory_order_relaxed) / 1000.0 / n,
			g_gt_blit_us.exchange(0, std::memory_order_relaxed) / 1000.0 / n);
		g_gt_frames.store(0, std::memory_order_relaxed);
		g_gt_present_us.store(0, std::memory_order_relaxed);
		g_gt_emulated.store(0, std::memory_order_relaxed);
	}
	if (rm_game_active()) {
		rm_audio_ring_stats_t a;
		rm_audio_ring_take_stats(&a);
		printf("audio: %u samples from the game, %u missing (silence), %u too many (lost)\n", (unsigned)a.produced,
		       (unsigned)a.underruns, (unsigned)a.overruns);
	}
	if (rm_game_active() && !strcmp(rm_game_system(), "gba")) {
		uint64_t f, us, rus, ch, cm;
		uint32_t mx;
		gba_perf_stats(&f, &us, &rus, &mx, &ch, &cm);
		if (f)
			printf("gba: %.2f ms/frame avg (max %.2f, render %.2f), rom cache %lu hit / %lu miss\n", us / 1000.0 / f,
			       mx / 1000.0, rus / 1000.0 / f, (unsigned long)ch, (unsigned long)cm);
	}
	if (g_ft.frames) {
		uint32_t n = g_ft.frames;
		printf(
			"launcher: %.1f fps; per frame: draw %.1f ms, blit %.1f ms, swap wait %.1f ms, redrawn %u%% of the "
			"screen\n",
			n / 10.0, g_ft.draw_us / 1000.0 / n, g_ft.blit_us / 1000.0 / n, g_ft.swap_us / 1000.0 / n,
			(unsigned)(g_ft.pixels * 100 / n / ((uint64_t)RM_SCREEN_W * RM_SCREEN_H)));
		g_ft.frames = g_ft.draw_us = g_ft.blit_us = g_ft.swap_us = 0;
		g_ft.pixels = 0;
	}
}

#ifdef MGBA_BENCH
// Starts the benchmark's game by itself: the first GBA game whose file name
// has MGBA_BENCH_GAME in it. rm_gba.cpp does the rest.
#ifndef MGBA_BENCH_GAME
#define MGBA_BENCH_GAME "Spyro - Season of Ice"
#endif
static void bench_start() {
	for (size_t i = 0; i < rm_catalog_system_count(); i++) {
		const rm_system_t* sys = rm_catalog_system(i);
		if (strcmp(sys->info->id, "gba")) continue;
		for (uint32_t e = 0; e < sys->entry_count; e++) {
			if (sys->entries[e].is_folder || !strstr(sys->entries[e].file, MGBA_BENCH_GAME)) continue;
			on_play(sys, &sys->entries[e], nullptr);
			return;
		}
	}
	printf("bench: no GBA game called %s\n", MGBA_BENCH_GAME);
}
#endif

static void app_loop() {
#ifdef MGBA_BENCH
	static bool bench_started;
	if (!bench_started) {
		bench_started = true;
		bench_start();
	}
#endif
	log_memory();
	uint32_t now = rm_millis();
	drive(pads_held() | touch_held(now), now);
	if (rm_game_runner_playing()) {
		// The game task has the screen; LVGL sleeps. The buttons are read again in
		// 4 ms, or at once when the game asks (input_turn).
		if (g_input_ask && g_input_done) {
			xSemaphoreGive(g_input_done);
			xSemaphoreTake(g_input_ask, pdMS_TO_TICKS(4));
		} else {
			rm_delay(4);
		}
		return;
	}
	uint32_t next = lv_timer_handler();
	rm_delay(next < 5 ? next : 5);
}

static void launcher_task(void*) {
	app_setup();
	for (;;) {
		app_loop();
	}
}

extern "C" void app_main(void) {
#if RM_CPU_400MHZ
	rm_cpu_400mhz_begin();
#endif
	printf("psram: %d MHz\n", rm_psram_mhz());

	// Initialize NVS on app_main's internal-RAM stack before spawning
	// rm_launcher with a PSRAM stack (SPI flash / MMU ops forbid PSRAM stacks).
	esp_err_t nvs = nvs_flash_init();
	if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
		nvs_flash_erase();
		nvs_flash_init();
	}

	static const uint32_t LAUNCHER_STACK = 32 * 1024;
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY)
	BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(launcher_task, "rm_launcher", LAUNCHER_STACK, nullptr, 1, nullptr,
	                                                1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
	BaseType_t ok = xTaskCreatePinnedToCore(launcher_task, "rm_launcher", LAUNCHER_STACK, nullptr, 1, nullptr, 1);
#endif
	if (ok != pdPASS) {
		printf("FAILED: launcher: couldn't start launcher task\n");
	}
}
