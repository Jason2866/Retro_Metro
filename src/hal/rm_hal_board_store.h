// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

// A few short texts that belong to the board and not to the SD card, such as the
// Wi-Fi network. They are in the flash and stay when the firmware is updated.

#ifndef RM_HAL_BOARD_STORE_H
#define RM_HAL_BOARD_STORE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// From any task. key: up to 15 characters.
char* hal_board_store_read(const char* key);  // free() it; NULL: there is none
bool hal_board_store_write(const char* key, const char* text);

#ifdef __cplusplus
}
#endif

#endif
