// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// On chips older than RM_PSRAM_FULL_SPEED_REV, runs the PSRAM at RM_PSRAM_MHZ
// instead of the 200 or 250 MHz the IDF sets (CONFIG_SPIRAM_SPEED). At 200 MHz
// an ESP32-P4 v0.1 reads a cache line wrong now and then; v1.0 showed no error
// at 200 or 250 MHz, see SelfTest/psram_stress. Takes effect before
// app_main(). -DRM_PSRAM_MHZ=<CONFIG_SPIRAM_SPEED> turns it off.

#pragma once

#ifndef RM_PSRAM_MHZ
#define RM_PSRAM_MHZ 160
#endif

// Chip revision, major * 100 + minor, from which the IDF's speed stays.
#ifndef RM_PSRAM_FULL_SPEED_REV
#define RM_PSRAM_FULL_SPEED_REV 100
#endif

#ifdef __cplusplus
extern "C" {
#endif

// The clock in use. Calling this is also what links the change in.
int rm_psram_mhz(void);

#ifdef __cplusplus
}
#endif
