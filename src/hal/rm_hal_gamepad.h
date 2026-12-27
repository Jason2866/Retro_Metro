// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Gamepad contract. Up to HAL_GAMEPAD_MAX pads, one per player slot,
// assigned in plug-in order. Buttons are the standard by-position set from
// src/input/usb_gamepad_decode.h (USB_PAD_SOUTH = bottom face button, ...).
//
// The USB stack runs in its own tasks; hal_gamepad_get() takes a consistent
// snapshot and is safe to call from any task.

#ifndef RM_HAL_GAMEPAD_H
#define RM_HAL_GAMEPAD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAL_GAMEPAD_MAX 4
#define HAL_GAMEPAD_REPORT_MAX 64

typedef struct {
	bool connected;
	bool supported;            // false: a HID device the decoder can't read
	uint16_t vid, pid;
	char name[40];             // product string, or the decoder's name
	const char* kind;          // "DualShock 4", "generic", "unsupported"
	uint32_t buttons;          // USB_PAD_* bits
	uint32_t report_count;     // input reports received since it got this slot
	uint16_t report_len;
	uint8_t report[HAL_GAMEPAD_REPORT_MAX];  // the latest raw report
} hal_gamepad_state_t;

// Diagnostic log lines from the USB task (connects, descriptors, errors).
typedef void (*hal_gamepad_log_fn)(const char* line);

bool hal_gamepad_init(hal_gamepad_log_fn log);  // log may be NULL
const char* hal_gamepad_last_error(void);
bool hal_gamepad_get(int slot, hal_gamepad_state_t* out);

#ifdef __cplusplus
}
#endif

#endif  // RM_HAL_GAMEPAD_H
