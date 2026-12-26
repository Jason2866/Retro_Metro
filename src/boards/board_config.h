// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Selects the active ESP32-P4 board configuration at compile time.
//   * Adafruit Metro ESP32-P4 Hydra: define RM_BOARD_METRO_P4
//   * Espressif ESP32-P4-Function-EV-Board: default ESP32-P4 target

#ifndef RM_BOARD_CONFIG_H
#define RM_BOARD_CONFIG_H

#include "sdkconfig.h"

#if !defined(CONFIG_IDF_TARGET_ESP32P4)
#error "Retro_Metro targets the ESP32-P4 only."
#endif

#if defined(RM_BOARD_METRO_P4)
#include "boards/metro_p4/board_config_metro_p4.h"
#define RM_I2C_SDA METRO_P4_I2C_SDA
#define RM_I2C_SCL METRO_P4_I2C_SCL
#define RM_DSI_RESET METRO_P4_DSI_RESET
#define RM_DSI_LANES METRO_P4_DSI_LANES
#define RM_USB_HOST_POWER_PIN METRO_P4_USB_HOST_POWER
#define RM_BOOT_BTN METRO_P4_BOOT_BTN
#define RM_LED METRO_P4_LED
#else
#define RM_BOARD_ESP32_P4_EV 1
#include "boards/esp32_p4_ev/board_config_esp32_p4_ev.h"
#define RM_I2C_SDA EV_P4_I2C_SDA
#define RM_I2C_SCL EV_P4_I2C_SCL
#define RM_DSI_RESET EV_P4_DSI_RESET
#define RM_DSI_LANES EV_P4_DSI_LANES
#define RM_BOOT_BTN EV_P4_BOOT_BTN
#define RM_LED EV_P4_LED
#define RM_BT_UART_PORT 1
#define RM_BT_UART_TX EV_P4_BT_TX
#define RM_BT_UART_RX EV_P4_BT_RX
#define RM_BT_UART_RTS EV_P4_BT_RTS
#define RM_BT_UART_CTS EV_P4_BT_CTS
#endif

#endif  // RM_BOARD_CONFIG_H
