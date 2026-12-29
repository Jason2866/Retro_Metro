// SPDX-License-Identifier: MIT

#include "bt_hci_uart.h"
#include "bt_gamepad.h"

#if BT_GAMEPAD_AVAILABLE

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "boards/board_config.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_bluedroid_hci.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define PORT RM_BT_UART_PORT
#define BAUD 921600           // the most the ESP32's controller offers
#define PACKET_MAX 1100       // an ACL packet: type, 4 bytes of header, up to 1021 of data
#define DRIVER_BUFFER 4096    // each way
#define RTS_THRESHOLD 100     // of the 128 bytes the UART holds
#define IDLE_MS 20
#define BODY_MS 100           // the rest of a packet follows at once
#define PROBE_TRIES 4
#define PROBE_MS 300
#define RX_STACK 3072
#define RX_PRIORITY 12

enum { H4_ACL = 2, H4_SCO = 3, H4_EVENT = 4 };

static esp_bluedroid_hci_driver_callbacks_t s_host;
static uint8_t* s_packet;
static SemaphoreHandle_t s_rx_ended;
static atomic_bool s_run;
static atomic_bool s_send_waits;  // the stack was told to wait with its next packet
static bool s_open;

// Reads one packet into s_packet. 0: none, or a broken one, which is dropped.
static int read_packet(TickType_t wait) {
	uint8_t* p = s_packet;
	if (uart_read_bytes(PORT, p, 1, wait) != 1) return 0;
	int header = p[0] == H4_ACL ? 4 : p[0] == H4_SCO ? 3 : p[0] == H4_EVENT ? 2 : 0;
	if (!header) return 0;  // not a packet's start: look at the next byte
	if (uart_read_bytes(PORT, p + 1, header, pdMS_TO_TICKS(BODY_MS)) != header) return 0;
	int body = p[0] == H4_ACL ? p[3] | p[4] << 8 : p[0] == H4_SCO ? p[3] : p[2];
	if (1 + header + body > PACKET_MAX) return 0;
	if (body && uart_read_bytes(PORT, p + 1 + header, body, pdMS_TO_TICKS(BODY_MS)) != body) return 0;
	return 1 + header + body;
}

static bool can_send(void) {
	size_t room = 0;
	return uart_get_tx_buffer_free_size(PORT, &room) == ESP_OK && room >= PACKET_MAX;
}

static void rx_task(void* arg) {
	(void)arg;
	while (atomic_load(&s_run)) {
		int n = read_packet(pdMS_TO_TICKS(IDLE_MS));
		if (n) s_host.notify_host_recv(s_packet, (uint16_t)n);
		if (atomic_load(&s_send_waits) && can_send()) {
			atomic_store(&s_send_waits, false);
			s_host.notify_host_send_available();
		}
	}
	xSemaphoreGive(s_rx_ended);
	vTaskDelete(NULL);
}

// ---- What Bluedroid calls -------------------------------------------------------

static void hci_send(uint8_t* data, uint16_t len) {
	uart_write_bytes(PORT, data, len);  // copied; can_send() said there's room
}

static bool hci_can_send(void) {
	if (can_send()) return true;
	atomic_store(&s_send_waits, true);
	return false;
}

static esp_err_t hci_register_host(const esp_bluedroid_hci_driver_callbacks_t* host) {
	s_host = *host;
	atomic_store(&s_run, true);
	if (xTaskCreatePinnedToCore(rx_task, "bt_uart", RX_STACK, NULL, RX_PRIORITY, NULL, 0) != pdPASS) {
		atomic_store(&s_run, false);
		return ESP_ERR_NO_MEM;
	}
	return ESP_OK;
}

// ---------------------------------------------------------------------------------

static const uint8_t reset[] = {0x01, 0x03, 0x0C, 0x00};  // the HCI command

// Resets the radio's controller and waits for its answer. Without this check a
// missing ESP32 would leave Bluedroid waiting for good.
static bool probe(void) {
	for (int i = 0; i < PROBE_TRIES; i++) {
		uart_flush_input(PORT);
		uart_write_bytes(PORT, reset, sizeof(reset));
		TickType_t start = xTaskGetTickCount();
		while (xTaskGetTickCount() - start < pdMS_TO_TICKS(PROBE_MS)) {
			int n = read_packet(pdMS_TO_TICKS(IDLE_MS));
			const uint8_t* p = s_packet;
			// Command Complete for Reset, status 0
			if (n >= 7 && p[0] == H4_EVENT && p[1] == 0x0E && p[4] == 0x03 && p[5] == 0x0C && p[6] == 0) return true;
		}
	}
	return false;
}

esp_err_t bt_hci_uart_open(void) {
	if (s_open) return ESP_ERR_INVALID_STATE;
	atomic_store(&s_run, false);
	atomic_store(&s_send_waits, false);
	if (!s_rx_ended) s_rx_ended = xSemaphoreCreateBinary();
	s_packet = heap_caps_malloc(PACKET_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	if (!s_rx_ended || !s_packet) {
		free(s_packet);
		s_packet = NULL;
		return ESP_ERR_NO_MEM;
	}
	const uart_config_t cfg = {
		.baud_rate = BAUD,
		.data_bits = UART_DATA_8_BITS,
		.parity = UART_PARITY_DISABLE,
		.stop_bits = UART_STOP_BITS_1,
		.flow_ctrl = UART_HW_FLOWCTRL_CTS_RTS,
		.rx_flow_ctrl_thresh = RTS_THRESHOLD,
		.source_clk = UART_SCLK_DEFAULT,
	};
	esp_err_t err = uart_driver_install(PORT, DRIVER_BUFFER, DRIVER_BUFFER, 0, NULL, 0);
	if (err != ESP_OK) {
		free(s_packet);
		s_packet = NULL;
		return err;
	}
	s_open = true;
	err = uart_param_config(PORT, &cfg);
	if (err == ESP_OK) err = uart_set_pin(PORT, RM_BT_UART_TX, RM_BT_UART_RX, RM_BT_UART_RTS, RM_BT_UART_CTS);
	// Unconnected, these must not float: the UART would read noise, or send into nothing.
	if (err == ESP_OK) err = gpio_pullup_en(RM_BT_UART_RX);
	if (err == ESP_OK) err = gpio_pullup_en(RM_BT_UART_CTS);
	if (err == ESP_OK && !probe()) err = ESP_ERR_NOT_FOUND;
	if (err == ESP_OK) {
		static const esp_bluedroid_hci_driver_operations_t ops = {
			.send = hci_send,
			.check_send_available = hci_can_send,
			.register_host_callback = hci_register_host,
		};
		err = esp_bluedroid_attach_hci_driver(&ops);
	}
	if (err != ESP_OK) bt_hci_uart_close();
	return err;
}

void bt_hci_uart_stop(void) {
	if (atomic_exchange(&s_run, false)) xSemaphoreTake(s_rx_ended, portMAX_DELAY);
}

void bt_hci_uart_close(void) {
	if (!s_open) return;
	bt_hci_uart_stop();
	// The radio would go on answering a paired controller.
	if (can_send()) uart_write_bytes(PORT, reset, sizeof(reset));
	uart_wait_tx_done(PORT, pdMS_TO_TICKS(BODY_MS));
	esp_bluedroid_detach_hci_driver();
	uart_driver_delete(PORT);
	free(s_packet);
	s_packet = NULL;
	s_open = false;
}

#endif  // BT_GAMEPAD_AVAILABLE
