// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "boards/rm_psram_clock.h"

#include <stdint.h>

#include "esp_attr.h"
#include "esp_private/rtc_clk.h"
#include "esp_private/startup_internal.h"
#include "esp_rom_sys.h"
#include "esp32p4/rom/cache.h"
#include "hal/efuse_hal.h"
#include "sdkconfig.h"

// The IDF's MPLL for each PSRAM speed (esp_psram_impl_ap_hex.c); the divider
// it derives from that stays when the MPLL is changed below.
#if CONFIG_SPIRAM_SPEED == 80
#define RM_PSRAM_IDF_MPLL_MHZ 320
#elif CONFIG_SPIRAM_SPEED == 250
#define RM_PSRAM_IDF_MPLL_MHZ 500
#else
#define RM_PSRAM_IDF_MPLL_MHZ 400
#endif

int rm_psram_mhz(void) {
	return (int)rtc_clk_mpll_get_freq() / (RM_PSRAM_IDF_MPLL_MHZ / CONFIG_SPIRAM_SPEED);
}

#if CONFIG_SPIRAM_SPEED >= 200 && RM_PSRAM_MHZ != CONFIG_SPIRAM_SPEED

// The PSRAM clock is half of the MPLL, which nothing else here runs on. The
// read timing the driver found at its speed stays; at 200 MHz it has margin
// left at 160. Newer chips keep the driver's speed.
// This early only one core runs, without tasks, so with no unwritten data in
// the caches nothing uses the PSRAM while its clock changes.
ESP_SYSTEM_INIT_FN(rm_psram_clock, CORE, BIT(0), 900) {
	if (efuse_hal_chip_revision() >= RM_PSRAM_FULL_SPEED_REV) return ESP_OK;
	Cache_WriteBack_All(CACHE_MAP_DCACHE_MASK);
	rtc_clk_mpll_configure(CONFIG_XTAL_FREQ, 2 * RM_PSRAM_MHZ, false);
	esp_rom_delay_us(1000);
	return ESP_OK;
}

#endif
