// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// An experiment, in the build esp32_p4_ev_400mhz only: the CPU at 400 MHz on an
// ESP32-P4 before revision 3, which Espressif allows 360 MHz. Chips before
// revision 1.0 stay at 360 MHz.

#pragma once

#if RM_CPU_400MHZ
// Call it first in app_main(), before the SD card is mounted and other tasks run.
// Switches to 400 MHz and tests both cores for about two seconds. Goes back to 360 MHz
// if a result is wrong, and stays there if the test crashed the last time.
void rm_cpu_400mhz_begin(void);
#endif
