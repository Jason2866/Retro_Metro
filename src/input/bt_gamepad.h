// SPDX-License-Identifier: MIT

// A PS5 DualSense over Bluetooth Classic, one at a time. The ESP32-P4 has no
// radio and the board's ESP32-C6 only does Bluetooth LE, so an ESP32 on a UART
// is the radio (extras/bt_controller_esp32); the stack runs here.

#ifndef BT_GAMEPAD_H
#define BT_GAMEPAD_H

#include <stdbool.h>
#include <stdint.h>

#include "sdkconfig.h"

#include "boards/board_config.h"

// Boards without pins for the radio, and builds without Bluetooth, have none of this.
#if defined(RM_BT_UART_PORT) && CONFIG_BT_HID_HOST_ENABLED
#define BT_GAMEPAD_AVAILABLE 1
#else
#define BT_GAMEPAD_AVAILABLE 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	BT_GAMEPAD_OFF,
	BT_GAMEPAD_BUSY,       // switching on or off
	BT_GAMEPAD_ON,         // a paired controller can connect (PS button)
	BT_GAMEPAD_SEARCHING,  // looking for a controller in pairing mode (Create + PS)
	BT_GAMEPAD_CONNECTED,
	BT_GAMEPAD_NO_RADIO,   // the ESP32 doesn't answer
	BT_GAMEPAD_FAILED,     // could not be switched on, or off: switching again retries
} bt_gamepad_state_t;

bt_gamepad_state_t bt_gamepad_state(void);

// Switches Bluetooth on or off in the background; the last call counts. Off costs
// no CPU time and gives its heap back.
void bt_gamepad_set_enabled(bool enable);

// Searches for about 30 s and connects to the first gamepad found. False: not now
// (off, searching already, or a controller is connected).
bool bt_gamepad_pair(void);

// USB_PAD_* flags, 0 without a controller.
uint32_t bt_gamepad_buttons(void);

// Reports received since Bluetooth was first switched on.
uint32_t bt_gamepad_report_count(void);

#ifdef __cplusplus
}
#endif

#endif  // BT_GAMEPAD_H
