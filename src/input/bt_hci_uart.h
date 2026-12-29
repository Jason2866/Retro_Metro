// SPDX-License-Identifier: MIT

// Bluetooth HCI over a UART (H4 with RTS/CTS): connects ESP-IDF's Bluetooth
// stack to an ESP32 that is the radio (extras/bt_controller_esp32).

#ifndef BT_HCI_UART_H
#define BT_HCI_UART_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Opens the UART, checks that the radio answers and connects it to Bluedroid,
// which must not be initialized yet. ESP_ERR_NOT_FOUND: no answer.
esp_err_t bt_hci_uart_open(void);

// Ends receiving: nothing reaches Bluedroid any more. Call it between disabling
// and deinitializing Bluedroid, which frees its queues without a lock.
void bt_hci_uart_stop(void);

// Closes it again. Bluedroid must be deinitialized. Fine if it isn't open.
void bt_hci_uart_close(void);

#ifdef __cplusplus
}
#endif

#endif  // BT_HCI_UART_H
