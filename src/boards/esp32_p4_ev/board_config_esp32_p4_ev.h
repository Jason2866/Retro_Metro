// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Espressif ESP32-P4-Function-EV-Board: pin and peripheral definitions for
// Retro_Metro. Arduino pin numbers are raw ESP32-P4 GPIO numbers.

#ifndef BOARD_CONFIG_ESP32_P4_EV_H
#define BOARD_CONFIG_ESP32_P4_EV_H

#include "sdkconfig.h"

#if !defined(CONFIG_IDF_TARGET_ESP32P4)
#error "Retro_Metro targets the ESP32-P4 only."
#endif

// ---- I2C (shared: ES8311 audio codec, GT911 touch) ----------------------
#define EV_P4_I2C_SDA 7
#define EV_P4_I2C_SCL 8

// ---- MIPI-DSI display (bundled 7" 1024x600 EK79007) ----------------------
#define EV_P4_DSI_RESET 27
#define EV_P4_DSI_BACKLIGHT 26
#define EV_P4_DSI_LANES 2
#define EV_P4_DSI_PHY_LDO_CHAN 3
#define EV_P4_DSI_PHY_LDO_VOLTAGE_MV 2500

// ---- microSD (4-bit SDMMC, slot 0, GPIO39-44) ----------------------------
// In arduino-esp32's esp32p4 variant, GPIO45 is BOARD_SDMMC_POWER_PIN (active
// LOW) and is driven by SD_MMC itself. There is no separate card-detect pin.

// ---- Onboard I2S audio: ES8311 codec + NS4150B speaker amplifier ----------
#define EV_P4_I2S_MCLK 13
#define EV_P4_I2S_BCLK 12
#define EV_P4_I2S_LRC 10
#define EV_P4_I2S_DOUT 9
#define EV_P4_I2S_DIN 11
#define EV_P4_PA_CTRL 53  // active HIGH speaker amplifier enable
#define EV_P4_ES8311_ADDR 0x18

// ---- USB host (high-speed OTG) --------------------------------------------
// VBUS is hardware-powered on the EV-Board. Do NOT drive GPIO14 (it is
// connected to the onboard ESP32-C6's SDIO_D0).

// ---- Bluetooth: an ESP32 as the radio (extras/bt_controller_esp32) -----------
// Free pins of the header J1. Not GPIO46-48: they run from the SD card's supply,
// which can be 1.8 V.
#define EV_P4_BT_TX 20   // header pin 13 -> the ESP32's RX
#define EV_P4_BT_RX 21   // header pin 11 <- its TX
#define EV_P4_BT_RTS 22  // header pin 12 -> its CTS
#define EV_P4_BT_CTS 23  // header pin 7  <- its RTS

// ---- Misc -----------------------------------------------------------------
#define EV_P4_BOOT_BTN 35
#define EV_P4_LED -1  // no dedicated user LED on the EV-Board

#endif  // BOARD_CONFIG_ESP32_P4_EV_H
