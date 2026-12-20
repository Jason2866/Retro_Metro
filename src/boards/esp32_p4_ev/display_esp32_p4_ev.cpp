// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "boards/board_config.h"
#ifdef RM_BOARD_ESP32_P4_EV

// hal_display_* for the Espressif ESP32-P4-Function-EV-Board: MIPI-DSI
// through ESP-IDF's esp_lcd, using only arduino-esp32's prebuilt libraries.
//
// Supports:
//   * Bundled 7" 1024x600 EK79007 MIPI-DSI panel (RGB565, landscape)

#include "hal/rm_hal_display.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_cache.h"
#include "esp_idf_version.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define EK79007_DPI_CLOCK_MHZ 52.0f
#define EK79007_LANE_MBPS 1000.0f

namespace {

esp_ldo_channel_handle_t s_phy_ldo = nullptr;
esp_lcd_dsi_bus_handle_t s_bus = nullptr;
esp_lcd_panel_io_handle_t s_io = nullptr;
esp_lcd_panel_handle_t s_panel = nullptr;
uint16_t* s_fb = nullptr;
uint16_t* s_back = nullptr;
SemaphoreHandle_t s_refreshed = nullptr;

uint16_t s_w = 0, s_h = 0;
bool s_switching = false;
char s_err[128] = "not initialised";

bool IRAM_ATTR on_refresh_done(esp_lcd_panel_handle_t, esp_lcd_dpi_panel_event_data_t*, void*) {
	BaseType_t woken = pdFALSE;
	xSemaphoreGiveFromISR(s_refreshed, &woken);
	return woken == pdTRUE;
}

bool fail(const char* what, esp_err_t err) {
	if (err == ESP_OK) snprintf(s_err, sizeof(s_err), "%s", what);
	else snprintf(s_err, sizeof(s_err), "%s: %s", what, esp_err_to_name(err));
	return false;
}

struct dsi_cmd_t {
	uint8_t cmd;
	uint8_t data;
	uint16_t delay_ms;
};

// Default EK79007 1024x600 2-lane MIPI-DSI init sequence.
const dsi_cmd_t k_ek79007_init[] = {
	{0x80, 0x8B, 0}, {0x81, 0x78, 0}, {0x82, 0x84, 0}, {0x83, 0x88, 0},
	{0x84, 0xA8, 0}, {0x85, 0xE3, 0}, {0x86, 0x88, 0}, {0xB2, 0x10, 0},  // 2-lane MIPI-DSI mode
};

bool ek79007_init(esp_lcd_panel_io_handle_t io) {
	gpio_config_t rst_cfg = {};
	rst_cfg.pin_bit_mask = 1ULL << EV_P4_DSI_RESET;
	rst_cfg.mode = GPIO_MODE_OUTPUT;
	gpio_config(&rst_cfg);
	gpio_set_level((gpio_num_t)EV_P4_DSI_RESET, 0);
	vTaskDelay(pdMS_TO_TICKS(10));
	gpio_set_level((gpio_num_t)EV_P4_DSI_RESET, 1);
	vTaskDelay(pdMS_TO_TICKS(120));

	for (size_t i = 0; i < sizeof(k_ek79007_init) / sizeof(k_ek79007_init[0]); i++) {
		esp_err_t err = esp_lcd_panel_io_tx_param(io, k_ek79007_init[i].cmd, &k_ek79007_init[i].data, 1);
		if (err != ESP_OK) return false;
		if (k_ek79007_init[i].delay_ms) vTaskDelay(pdMS_TO_TICKS(k_ek79007_init[i].delay_ms));
	}
	if (esp_lcd_panel_io_tx_param(io, 0x11, nullptr, 0) != ESP_OK) return false;  // Sleep Out
	vTaskDelay(pdMS_TO_TICKS(120));
	if (esp_lcd_panel_io_tx_param(io, 0x29, nullptr, 0) != ESP_OK) return false;  // Display On
	vTaskDelay(pdMS_TO_TICKS(20));
	return true;
}

}  // namespace

bool hal_display_init(void) {
	if (s_panel) return true;

	// 1. Power the MIPI D-PHY from on-chip LDO_VO3 (2.5 V).
	esp_ldo_channel_config_t ldo_cfg = {};
	ldo_cfg.chan_id = EV_P4_DSI_PHY_LDO_CHAN;
	ldo_cfg.voltage_mv = EV_P4_DSI_PHY_LDO_VOLTAGE_MV;
	esp_err_t err = esp_ldo_acquire_channel(&ldo_cfg, &s_phy_ldo);
	if (err != ESP_OK) return fail("D-PHY LDO", err);

	// 2. Create MIPI-DSI bus.
	esp_lcd_dsi_bus_config_t bus_cfg = {};
	bus_cfg.bus_id = 0;
	bus_cfg.num_data_lanes = EV_P4_DSI_LANES;
#if CONFIG_ESP32P4_SELECTS_REV_LESS_V3
	bus_cfg.phy_clk_src = MIPI_DSI_PHY_PLLREF_CLK_SRC_DEFAULT_LEGACY;
#else
	bus_cfg.phy_clk_src = MIPI_DSI_PHY_PLLREF_CLK_SRC_DEFAULT;
#endif
	bus_cfg.lane_bit_rate_mbps = EK79007_LANE_MBPS;
	err = esp_lcd_new_dsi_bus(&bus_cfg, &s_bus);
	if (err != ESP_OK) return fail("DSI bus", err);

	// 3. Configure the EK79007 panel over DBI (commands), before any video is sent.
	esp_lcd_dbi_io_config_t dbi_cfg = {};
	dbi_cfg.virtual_channel = 0;
	dbi_cfg.lcd_cmd_bits = 8;
	dbi_cfg.lcd_param_bits = 8;
	err = esp_lcd_new_panel_io_dbi(s_bus, &dbi_cfg, &s_io);
	if (err != ESP_OK) return fail("DBI command channel", err);

	if (!ek79007_init(s_io)) {
		return fail("EK79007 init over DBI failed (panel did not ACK)", ESP_OK);
	}

	// 4. Configure DPI video panel.
	esp_lcd_dpi_panel_config_t dpi_cfg = {};
	dpi_cfg.virtual_channel = 0;
	dpi_cfg.dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT;
	dpi_cfg.dpi_clock_freq_mhz = EK79007_DPI_CLOCK_MHZ;
	dpi_cfg.flags.disable_lp = false;
	dpi_cfg.in_color_format = LCD_COLOR_FMT_RGB565;
	dpi_cfg.out_color_format = LCD_COLOR_FMT_RGB565;
	dpi_cfg.num_fbs = 2;
	dpi_cfg.video_timing.h_size = 1024;
	dpi_cfg.video_timing.v_size = 600;
	dpi_cfg.video_timing.hsync_pulse_width = 1;
	dpi_cfg.video_timing.hsync_back_porch = 160;
	dpi_cfg.video_timing.hsync_front_porch = 160;
	dpi_cfg.video_timing.vsync_pulse_width = 1;
	dpi_cfg.video_timing.vsync_back_porch = 23;
	dpi_cfg.video_timing.vsync_front_porch = 12;
	s_w = 1024;
	s_h = 600;

#if ESP_IDF_VERSION_MAJOR < 6
	dpi_cfg.flags.use_dma2d = 1;
#endif
	err = esp_lcd_new_panel_dpi(s_bus, &dpi_cfg, &s_panel);
	if (err != ESP_OK) return fail("DPI panel", err);
#if ESP_IDF_VERSION_MAJOR >= 6
	err = esp_lcd_dpi_panel_enable_dma2d(s_panel);
	if (err != ESP_OK) return fail("DPI panel DMA2D", err);
#endif
	err = esp_lcd_panel_init(s_panel);
	if (err != ESP_OK) return fail("DPI panel start", err);

	void *fb0 = nullptr, *fb1 = nullptr;
	err = esp_lcd_dpi_panel_get_frame_buffer(s_panel, 2, &fb0, &fb1);
	if (err != ESP_OK || !fb0 || !fb1) return fail("framebuffers", err);
	s_fb = (uint16_t*)fb0;
	s_back = (uint16_t*)fb1;
	memset(s_back, 0, (size_t)s_w * s_h * 2);
	esp_cache_msync(s_back, (size_t)s_w * s_h * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
	memset(s_fb, 0, (size_t)s_w * s_h * 2);
	hal_display_flush();

	s_refreshed = xSemaphoreCreateBinary();
	if (!s_refreshed) return fail("semaphore", ESP_ERR_NO_MEM);
	esp_lcd_dpi_panel_event_callbacks_t cbs = {};
	cbs.on_frame_buf_complete = on_refresh_done;
	err = esp_lcd_dpi_panel_register_event_callbacks(s_panel, &cbs, nullptr);
	if (err != ESP_OK) return fail("refresh callback", err);

	ledc_timer_config_t bl_timer = {};
	bl_timer.speed_mode = LEDC_LOW_SPEED_MODE;
	bl_timer.duty_resolution = LEDC_TIMER_8_BIT;
	bl_timer.timer_num = LEDC_TIMER_0;
	bl_timer.freq_hz = 5000;
	bl_timer.clk_cfg = LEDC_AUTO_CLK;
	ledc_timer_config(&bl_timer);

	ledc_channel_config_t bl_chan = {};
	bl_chan.gpio_num = EV_P4_DSI_BACKLIGHT;
	bl_chan.speed_mode = LEDC_LOW_SPEED_MODE;
	bl_chan.channel = LEDC_CHANNEL_0;
	bl_chan.timer_sel = LEDC_TIMER_0;
	bl_chan.duty = 0;
	bl_chan.hpoint = 0;
	ledc_channel_config(&bl_chan);
	hal_display_set_backlight(100);
	snprintf(s_err, sizeof(s_err), "ok");
	return true;
}

const char* hal_display_last_error(void) {
	return s_err;
}
const char* hal_display_name(void) {
	return "EV-Board 7\" 1024x600 (EK79007)";
}
bool hal_display_rotated(void) {
	return false;
}
uint16_t hal_display_width(void) {
	return s_w;
}
uint16_t hal_display_height(void) {
	return s_h;
}
uint16_t* hal_display_framebuffer(void) {
	return s_fb;
}

void hal_display_flush_rows(uint16_t y0, uint16_t y1) {
	if (!s_fb || y0 >= y1) return;
	if (y1 > s_h) y1 = s_h;
	esp_cache_msync((uint8_t*)s_fb + (size_t)y0 * s_w * 2, (size_t)(y1 - y0) * s_w * 2,
	                ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

void hal_display_flush(void) {
	hal_display_flush_rows(0, s_h);
}
uint16_t* hal_display_back_buffer(void) {
	return s_back;
}

void hal_display_swap_begin(void) {
	if (!s_panel) return;
	hal_display_back_ready();
	xSemaphoreTake(s_refreshed, 0);
	esp_lcd_panel_draw_bitmap(s_panel, 0, 0, s_w, s_h, s_back);
	uint16_t* old = s_fb;
	s_fb = s_back;
	s_back = old;
	s_switching = true;
}

void hal_display_back_ready(void) {
	if (!s_switching) return;
	xSemaphoreTake(s_refreshed, pdMS_TO_TICKS(50));
	s_switching = false;
}

void hal_display_swap(void) {
	hal_display_swap_begin();
	hal_display_back_ready();
}

void hal_display_set_backlight(uint8_t percent) {
	if (percent > 100) percent = 100;
	uint32_t duty = (uint32_t)((percent * 255 + 50) / 100);
	ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
	ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void hal_display_test_pattern(bool on) {
	if (!s_panel) return;
	esp_lcd_dpi_panel_set_pattern(s_panel, on ? MIPI_DSI_PATTERN_BAR_HORIZONTAL : MIPI_DSI_PATTERN_NONE);
}

#endif  // RM_BOARD_ESP32_P4_EV
