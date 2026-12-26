// SPDX-FileCopyrightText: 2021-2025 Espressif Systems (Shanghai) CO LTD
//
// SPDX-License-Identifier: Unlicense OR CC0-1.0

// The Bluetooth radio of the console: runs only the controller of an ESP32 and
// passes HCI packets over UART1 (H4, with RTS/CTS) to the stack on the ESP32-P4.
// After ESP-IDF's example controller_hci_uart_esp32.

#include "driver/uart.h"
#include "esp_bt.h"
#include "esp_log.h"
#include "hal/uart_ll.h"
#include "hal/uhci_ll.h"
#include "nvs_flash.h"

#define PIN_TX 5
#define PIN_RX 18
#define PIN_RTS 19
#define PIN_CTS 23

static const char* TAG = "bt_controller";

static void uart_begin(void) {
	int __DECLARE_RCC_ATOMIC_ENV __attribute__((unused));
	uart_ll_enable_bus_clock(CONFIG_BTDM_CTRL_HCI_UART_NO, true);
	uart_ll_reset_register(CONFIG_BTDM_CTRL_HCI_UART_NO);
	uhci_ll_enable_bus_clock(0, true);
	uhci_ll_reset_register(0);
	ESP_ERROR_CHECK(uart_set_pin(CONFIG_BTDM_CTRL_HCI_UART_NO, PIN_TX, PIN_RX, PIN_RTS, PIN_CTS));
}

void app_main(void) {
	esp_err_t err = nvs_flash_init();  // the radio's calibration
	if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
		ESP_ERROR_CHECK(nvs_flash_erase());
		err = nvs_flash_init();
	}
	ESP_ERROR_CHECK(err);

	uart_begin();
	esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
	ESP_ERROR_CHECK(esp_bt_controller_init(&cfg));
	ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));
	ESP_LOGI(TAG, "ready: TX %d, RX %d, RTS %d, CTS %d, %d baud", PIN_TX, PIN_RX, PIN_RTS, PIN_CTS,
	         CONFIG_BTDM_CTRL_HCI_UART_BAUDRATE);
}
