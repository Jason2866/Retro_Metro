// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "boards/board_config.h"
#ifdef RM_BOARD_METRO_P4

#include "hal/rm_hal_net.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {

enum : uint8_t {
	SET_NET = 0x10,
	SET_PASSPHRASE = 0x11,
	GET_CONN_STATUS = 0x20,
	GET_IPADDR = 0x21,
	GET_CURR_SSID = 0x23,
	GET_CURR_RSSI = 0x25,
	SCAN_NETWORKS = 0x27,
	DISCONNECT = 0x30,
	GET_IDX_RSSI = 0x32,
	GET_IDX_ENCT = 0x33,
	START_SCAN = 0x36,
	GET_FW_VERSION = 0x37,
	GET_TIME = 0x3B,
	GET_IDX_CHAN = 0x3D,
	START_SERVER_TCP = 0x28,
	START_CLIENT_TCP = 0x2D,
	AVAIL_DATA_TCP = 0x2B,
	STOP_CLIENT_TCP = 0x2E,
	GET_CLIENT_STATE_TCP = 0x2F,
	GET_SOCKET = 0x3F,
	SEND_DATA_TCP = 0x44,
	GET_DATABUF_TCP = 0x45,
	START = 0xE0,
	END = 0xEE,
	ERR = 0xEF,
	REPLY = 0x80,
};
enum : uint8_t {
	WL_IDLE = 0,
	WL_NO_SSID = 1,
	WL_SCAN_DONE = 2,
	WL_CONNECTED = 3,
	WL_FAILED = 4,
	WL_LOST = 5,
	WL_DISCONNECTED = 6
};
// A scanned network's encryption: on the C6 build nina-fw passes ESP-IDF's
// wifi_auth_mode_t through (WIFI_AUTH_OPEN = 0; WPA2/WPA3 is 7, which the
// older Arduino codes, used for the current network, call "none").
const uint8_t AUTH_OPEN = 0;

const size_t CHUNK = 4000;     // socket data per SPI transaction (nina-fw's buffer is 4092 with the header)
const size_t BUF = CHUNK + 16;
spi_device_handle_t s_dev;
uint8_t *s_tx, *s_rx;  // DMA-capable
bool s_ok = false, s_joining = false;
char s_err[96] = "not started";
char s_fw[16] = "";

int64_t now_us() {
	return esp_timer_get_time();
}
uint32_t s_reply_ms = 10000;  // how long a reply may take (a TLS handshake: longer)

bool fail(const char* what) {
	snprintf(s_err, sizeof(s_err), "%s", what);
	return false;
}

bool ready() {
	return gpio_get_level((gpio_num_t)METRO_P4_C6_READY) == 0;
}

// READY low within `ms`. The C6 usually answers within tens of
// microseconds, so it spins for the first 2 ms, then yields: sleeping a
// tick (1 ms) every time was most of a transfer's time (DEVNOTES #74).
bool wait_ready(uint32_t ms) {
	int64_t start = now_us(), until = start + (int64_t)ms * 1000;
	while (!ready()) {
		int64_t t = now_us();
		if (t > until) return false;
		if (t - start < 2000) esp_rom_delay_us(2);
		else vTaskDelay(1);
	}
	return true;
}

// CS low, then READY high: the C6 is listening.
bool select() {
	gpio_set_level((gpio_num_t)METRO_P4_C6_CS, 0);
	int64_t until = now_us() + 1000000;
	while (ready()) {
		if (now_us() > until) {
			gpio_set_level((gpio_num_t)METRO_P4_C6_CS, 1);
			return false;
		}
		esp_rom_delay_us(5);
	}
	return true;
}
void deselect() {
	gpio_set_level((gpio_num_t)METRO_P4_C6_CS, 1);
}

bool xfer(const uint8_t* tx, uint8_t* rx, size_t n) {
	if (!n) return true;
	spi_transaction_t t = {};
	t.length = n * 8;
	t.tx_buffer = tx;
	t.rx_buffer = rx;
	return spi_device_polling_transmit(s_dev, &t) == ESP_OK;
}

struct Param {
	const void* data;
	size_t len;
};

bool send(uint8_t cmd, const Param* p, int np) {
	size_t n = 0;
	s_tx[n++] = START;
	s_tx[n++] = cmd & ~REPLY;
	s_tx[n++] = (uint8_t)np;
	for (int i = 0; i < np; i++) {
		if (n + 1 + p[i].len + 1 > BUF) return fail("command too long");
		s_tx[n++] = (uint8_t)p[i].len;
		memcpy(s_tx + n, p[i].data, p[i].len);
		n += p[i].len;
	}
	s_tx[n++] = END;
	while (n % 4) s_tx[n++] = 0;
	if (!wait_ready(10000)) return fail("the C6 didn't get ready (firmware on it?)");
	if (!select()) return fail("the C6 didn't answer its select");
	bool ok = xfer(s_tx, s_rx, n);
	deselect();
	return ok || fail("SPI write failed");
}

// One byte of the reply, with CS held.
bool read1(uint8_t* b) {
	s_tx[0] = 0xFF;
	if (!xfer(s_tx, s_rx, 1)) return false;
	*b = s_rx[0];
	return true;
}

// The reply to `cmd`: up to `max` parameters into `out` (each up to `cap`
// bytes; longer ones cut), their lengths into `lens`. Returns the count, -1 on
// error.
int receive(uint8_t cmd, uint8_t (*out)[64], size_t* lens, int max) {
	if (!wait_ready(s_reply_ms)) return fail("no reply from the C6"), -1;
	if (!select()) return fail("the C6 didn't answer its select"), -1;
	uint8_t b = 0;
	int got = -1;
	for (int i = 0; i < 100; i++) {  // the start byte, after a little wait
		if (!read1(&b) || b == ERR) break;
		if (b == START) {
			got = 0;
			break;
		}
		esp_rom_delay_us(100);
	}
	if (got < 0) {
		deselect();
		return fail(b == ERR ? "the C6 refused the command" : "no reply start from the C6"), -1;
	}
	uint8_t c = 0, np = 0;
	if (!read1(&c) || c != (cmd | REPLY) || !read1(&np)) {
		deselect();
		return fail("garbled reply from the C6"), -1;
	}
	for (int i = 0; i < np; i++) {
		uint8_t len = 0;
		if (!read1(&len)) break;
		memset(s_tx, 0xFF, len);
		if (!xfer(s_tx, s_rx, len)) break;
		if (i < max) {
			size_t keep = len < 64 ? len : 64;
			memcpy(out[i], s_rx, keep);
			lens[i] = keep;
		}
	}
	uint8_t e = 0;
	read1(&e);
	deselect();
	if (e != END) return fail("reply didn't end right"), -1;
	return np;
}

// A command with one reply parameter; true if it came back.
bool ask(uint8_t cmd, const Param* p, int np, uint8_t* reply, size_t* len) {
	uint8_t out[1][64];
	size_t lens[1] = {0};
	if (!send(cmd, p, np)) return false;
	int n = receive(cmd, out, lens, 1);
	if (n < 1) return false;
	if (reply) memcpy(reply, out[0], lens[0]);
	if (len) *len = lens[0];
	return true;
}

// The socket data commands (0x44, 0x45): parameters with 16-bit lengths.
bool send16(uint8_t cmd, const Param* p, int np) {
	size_t n = 0;
	s_tx[n++] = START;
	s_tx[n++] = cmd & ~REPLY;
	s_tx[n++] = (uint8_t)np;
	for (int i = 0; i < np; i++) {
		if (n + 2 + p[i].len + 1 > BUF) return fail("command too long");
		s_tx[n++] = (uint8_t)(p[i].len >> 8);
		s_tx[n++] = (uint8_t)p[i].len;
		memcpy(s_tx + n, p[i].data, p[i].len);
		n += p[i].len;
	}
	s_tx[n++] = END;
	while (n % 4) s_tx[n++] = 0;
	if (!wait_ready(10000)) return fail("the C6 didn't get ready");
	if (!select()) return fail("the C6 didn't answer its select");
	bool ok = xfer(s_tx, s_rx, n);
	deselect();
	return ok || fail("SPI write failed");
}

// GET_DATABUF_TCP's reply: one parameter with a 16-bit length, into `out`.
// Returns its length, -1 on error.
int receive_data(uint8_t cmd, uint8_t* out, size_t cap) {
	if (!wait_ready(10000)) return fail("no reply from the C6"), -1;
	if (!select()) return fail("the C6 didn't answer its select"), -1;
	uint8_t b = 0;
	bool started = false;
	for (int i = 0; i < 100 && !started; i++) {
		if (!read1(&b) || b == ERR) break;
		started = b == START;
		if (!started) esp_rom_delay_us(100);
	}
	uint8_t c = 0, np = 0, hi = 0, lo = 0;
	if (!started || !read1(&c) || c != (cmd | REPLY) || !read1(&np) || np < 1 || !read1(&hi) || !read1(&lo)) {
		deselect();
		return fail("garbled data reply from the C6"), -1;
	}
	size_t len = (size_t)hi << 8 | lo;
	if (len > BUF - 8) {
		deselect();
		return fail("data reply too long"), -1;
	}
	memset(s_tx, 0xFF, len + 1);
	bool ok = xfer(s_tx, s_rx, len + 1);  // the data, and END
	deselect();
	if (!ok || s_rx[len] != END) return fail("data reply didn't end right"), -1;
	if (len > cap) len = cap;
	memcpy(out, s_rx, len);
	return (int)len;
}

const uint8_t FF = 0xFF;
const Param ARG_FF = {&FF, 1};

}  // namespace

// The C6's own console (its UART0 TX reaches P4 GPIO26, the pin the C6
// programmer sketch reads), copied to ours line by line as "C6> ...": nina-fw
// logs its errors there (warnings and up), the only way to see why it drops
// a connection (DEVNOTES #77). Receive only; nothing is sent to it.
static const int C6_CONSOLE_RX = 26;
static const uart_port_t C6_CONSOLE_UART = UART_NUM_2;

static void c6_console_task(void*) {
	static char line[160];
	size_t n = 0;
	uint8_t buf[64];
	for (;;) {
		int got = uart_read_bytes(C6_CONSOLE_UART, buf, sizeof(buf), pdMS_TO_TICKS(100));
		for (int i = 0; i < got; i++) {
			char c = (char)buf[i];
			if (c == '\r') continue;
			if (c == '\n' || n + 1 >= sizeof(line)) {
				line[n] = 0;
				if (n) printf("C6> %s\n", line);
				n = 0;
				if (c == '\n') continue;
			}
			if (c >= 0x20 && c < 0x7F) line[n++] = c;
		}
	}
}

static void c6_console_start() {
	static bool started = false;
	if (started) return;
	uart_config_t cfg = {};
	cfg.baud_rate = 115200;
	cfg.data_bits = UART_DATA_8_BITS;
	cfg.parity = UART_PARITY_DISABLE;
	cfg.stop_bits = UART_STOP_BITS_1;
	cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
	cfg.source_clk = UART_SCLK_DEFAULT;
	if (uart_driver_install(C6_CONSOLE_UART, 2048, 0, 0, nullptr, 0) != ESP_OK) return;
	uart_param_config(C6_CONSOLE_UART, &cfg);
	uart_set_pin(C6_CONSOLE_UART, UART_PIN_NO_CHANGE, C6_CONSOLE_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
	started = xTaskCreate(c6_console_task, "c6log", 3072, nullptr, 1, nullptr) == pdPASS;
}

bool hal_net_init(void) {
	s_ok = false;
	if (!s_dev) {
		gpio_config_t out = {};
		out.pin_bit_mask = (1ULL << METRO_P4_C6_CS) | (1ULL << METRO_P4_C6_ENABLE) | (1ULL << METRO_P4_C6_BOOT);
		out.mode = GPIO_MODE_OUTPUT;
		gpio_config(&out);
		gpio_config_t in = {};
		in.pin_bit_mask = 1ULL << METRO_P4_C6_READY;
		in.mode = GPIO_MODE_INPUT;
		in.pull_up_en = GPIO_PULLUP_ENABLE;
		gpio_config(&in);
		gpio_set_level((gpio_num_t)METRO_P4_C6_CS, 1);

		spi_bus_config_t bus = {};
		bus.mosi_io_num = METRO_P4_C6_MOSI;
		bus.miso_io_num = METRO_P4_C6_MISO;
		bus.sclk_io_num = METRO_P4_C6_SCK;
		bus.quadwp_io_num = -1;
		bus.quadhd_io_num = -1;
		bus.max_transfer_sz = BUF;
		if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return fail("SPI bus");
		spi_device_interface_config_t dev = {};
		dev.mode = 0;
		dev.clock_speed_hz =
			20 * 1000 * 1000;  // 2.5x the CircuitPython library's 8 MHz; 40 MHz gained nothing (DEVNOTES #74)
		dev.spics_io_num = -1;                 // CS is ours: it brackets the READY handshake
		dev.queue_size = 1;
		if (spi_bus_add_device(SPI2_HOST, &dev, &s_dev) != ESP_OK) return fail("SPI device");
		s_tx = (uint8_t*)heap_caps_malloc(BUF, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
		s_rx = (uint8_t*)heap_caps_malloc(BUF, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
		if (!s_tx || !s_rx) return fail("SPI buffers");
	}
	// Reset into Wi-Fi mode: BOOT high (run, not download), CS high (low would
	// start Bluetooth).
	gpio_set_level((gpio_num_t)METRO_P4_C6_BOOT, 1);
	gpio_set_level((gpio_num_t)METRO_P4_C6_CS, 1);
	c6_console_start();
	gpio_set_level((gpio_num_t)METRO_P4_C6_ENABLE, 0);
	vTaskDelay(pdMS_TO_TICKS(10));
	gpio_set_level((gpio_num_t)METRO_P4_C6_ENABLE, 1);
	vTaskDelay(pdMS_TO_TICKS(750));
	gpio_set_direction((gpio_num_t)METRO_P4_C6_BOOT, GPIO_MODE_INPUT);  // its pull-up holds it

	uint8_t v[64];
	size_t n = 0;
	if (!ask(GET_FW_VERSION, nullptr, 0, v, &n)) return false;
	size_t k = 0;
	for (size_t i = 0; i < n && k + 1 < sizeof(s_fw); i++)
		if (v[i]) s_fw[k++] = (char)v[i];
	s_fw[k] = 0;
	s_ok = true;
	s_joining = false;
	snprintf(s_err, sizeof(s_err), "ok");
	return true;
}

const char* hal_net_last_error(void) {
	return s_err;
}

void hal_net_off(void) {
	if (!s_dev) return;
	gpio_set_level((gpio_num_t)METRO_P4_C6_ENABLE, 0);  // held in reset: off, and quiet
	s_ok = false;
	s_joining = false;
	snprintf(s_err, sizeof(s_err), "off");
}
const char* hal_net_firmware(void) {
	return s_fw;
}

int hal_net_scan(hal_net_ap_t* out, int max) {
	if (!s_ok) return -1;
	uint8_t r[64];
	if (!ask(START_SCAN, nullptr, 0, r, nullptr) || r[0] != 1) return fail("couldn't start a scan"), -1;
	static uint8_t names[32][64];
	static size_t lens[32];
	int n = 0;
	for (int tries = 0; tries < 10 && n <= 0; tries++) {
		vTaskDelay(pdMS_TO_TICKS(tries ? 500 : 2000));
		if (!send(SCAN_NETWORKS, nullptr, 0)) return -1;
		n = receive(SCAN_NETWORKS, names, lens, 32);
		if (n < 0) return -1;
	}
	if (n > 32) n = 32;
	int count = 0;
	for (int i = 0; i < n; i++) {
		if (!lens[i]) continue;  // a hidden network
		char ssid[33];
		size_t l = lens[i] < 32 ? lens[i] : 32;
		memcpy(ssid, names[i], l);
		ssid[l] = 0;
		uint8_t idx = (uint8_t)i, v[64];
		Param p = {&idx, 1};
		int32_t rssi = -100;
		uint8_t enc = 0, chan = 0;
		if (ask(GET_IDX_RSSI, &p, 1, v, nullptr)) memcpy(&rssi, v, 4);
		if (ask(GET_IDX_ENCT, &p, 1, v, nullptr)) enc = v[0];
		if (ask(GET_IDX_CHAN, &p, 1, v, nullptr)) chan = v[0];
		int dup = -1;  // one entry per name, the strongest
		for (int j = 0; j < count; j++)
			if (!strcmp(out[j].ssid, ssid)) dup = j;
		if (dup >= 0) {
			if (rssi > out[dup].rssi) out[dup].rssi = (int8_t)rssi, out[dup].channel = chan;
			continue;
		}
		if (count >= max) continue;
		hal_net_ap_t& a = out[count++];
		memcpy(a.ssid, ssid, l + 1);
		a.rssi = (int8_t)(rssi < -128 ? -128 : rssi);
		a.channel = chan;
		a.open = enc == AUTH_OPEN;
		a.auth = a.open ? HAL_NET_AUTH_OPEN : HAL_NET_AUTH_UNKNOWN;
	}
	for (int i = 1; i < count; i++)  // strongest first
		for (int j = i; j > 0 && out[j].rssi > out[j - 1].rssi; j--) {
			hal_net_ap_t t = out[j];
			out[j] = out[j - 1];
			out[j - 1] = t;
		}
	return count;
}

bool hal_net_connect(const char* ssid, const char* password, hal_net_auth_t) {
	if (!s_ok || !ssid || !*ssid) return false;
	uint8_t r[64];
	Param p[2] = {{ssid, strlen(ssid)}, {password, password ? strlen(password) : 0}};
	bool secured = password && *password;
	// A second join used to reset the C6 (nina-fw restarted its running NTP
	// client: an lwIP assert). Fixed in the C6's firmware (the metro_p4_c6
	// build, DEVNOTES #71), so no restart here.
	// Leave the last network first: it also clears how the last join ended,
	// which the C6 otherwise keeps reporting until this one gets going.
	ask(DISCONNECT, &ARG_FF, 1, nullptr, nullptr);
	r[0] = 0;
	if (!(secured ? ask(SET_PASSPHRASE, p, 2, r, nullptr) : ask(SET_NET, p, 1, r, nullptr)))
		return false;  // s_err says why
	if (r[0] != 1) return fail("the C6 didn't take the network");
	s_joining = true;
	return true;
}

void hal_net_disconnect(void) {
	if (!s_ok) return;
	ask(DISCONNECT, &ARG_FF, 1, nullptr, nullptr);
	s_joining = false;
}

hal_net_status_t hal_net_status(void) {
	if (!s_ok) return HAL_NET_NO_MODULE;
	uint8_t r[64];
	if (!ask(GET_CONN_STATUS, nullptr, 0, r, nullptr)) return HAL_NET_NO_MODULE;
	switch (r[0]) {
		case WL_CONNECTED: s_joining = false; return HAL_NET_CONNECTED;
		case WL_NO_SSID: s_joining = false; return HAL_NET_NO_SSID;
		case WL_FAILED: s_joining = false; return HAL_NET_FAILED;
		case WL_LOST: return HAL_NET_LOST;
		default: return s_joining ? HAL_NET_CONNECTING : HAL_NET_IDLE;
	}
}

bool hal_net_ip(char* out, size_t cap) {
	if (!s_ok) return false;
	uint8_t p[3][64];
	size_t lens[3] = {0};
	if (!send(GET_IPADDR, &ARG_FF, 1) || receive(GET_IPADDR, p, lens, 3) < 1 || lens[0] < 4) return false;
	snprintf(out, cap, "%u.%u.%u.%u", p[0][0], p[0][1], p[0][2], p[0][3]);
	return true;
}

bool hal_net_ssid(char* out, size_t cap) {
	uint8_t v[64];
	size_t n = 0;
	if (!s_ok || !ask(GET_CURR_SSID, &ARG_FF, 1, v, &n)) return false;
	if (n >= cap) n = cap - 1;
	memcpy(out, v, n);
	out[n] = 0;
	return true;
}

int hal_net_rssi(void) {
	uint8_t v[64];
	int32_t r = 0;
	if (s_ok && ask(GET_CURR_RSSI, &ARG_FF, 1, v, nullptr)) memcpy(&r, v, 4);
	return (int)r;
}

int64_t hal_net_time(void) {
	uint8_t v[64];
	size_t n = 0;
	if (!s_ok || !ask(GET_TIME, nullptr, 0, v, &n)) return 0;
	if (n == 8) {
		int64_t t;
		memcpy(&t, v, 8);
		return t;
	}
	int32_t t = 0;
	if (n == 4) memcpy(&t, v, 4);
	return t;
}

// ---- TCP server (the web file manager) ----
// nina-fw keeps the sockets; ours are its slot numbers.

int hal_net_listen(uint16_t port) {
	if (!s_ok) return fail("Wi-Fi is off"), -1;
	uint8_t r[64];
	if (!ask(GET_SOCKET, nullptr, 0, r, nullptr) || r[0] == 255) return fail("the C6 has no free socket"), -1;
	uint8_t sock = r[0], mode = 0;  // TCP
	uint8_t pb[2] = {(uint8_t)(port >> 8), (uint8_t)port};
	Param p[3] = {{pb, 2}, {&sock, 1}, {&mode, 1}};
	if (!ask(START_SERVER_TCP, p, 3, r, nullptr) || r[0] != 1) return fail("the C6 couldn't listen"), -1;
	return sock;
}

bool hal_net_unlisten(int) {
	return false;  // nina-fw can't close a listening socket to listen again
}

int hal_net_accept(int server) {
	if (!s_ok || server < 0) return -1;
	uint8_t s = (uint8_t)server, accept = 1, r[64];
	Param p[2] = {{&s, 1}, {&accept, 1}};
	size_t n = 0;
	if (!ask(AVAIL_DATA_TCP, p, 2, r, &n) || n < 2) return -1;
	uint16_t v = (uint16_t)(r[0] | r[1] << 8);
	return v == 255 ? -1 : v;
}

int hal_net_available(int sock) {
	if (!s_ok || sock < 0) return -1;
	uint8_t s = (uint8_t)sock, r[64];
	Param p = {&s, 1};
	size_t n = 0;
	if (!ask(AVAIL_DATA_TCP, &p, 1, r, &n) || n < 2) return -1;
	int avail = r[0] | r[1] << 8;
	if (avail) return avail;
	return hal_net_connected(sock) ? 0 : -1;
}

bool hal_net_connected(int sock) {
	if (!s_ok || sock < 0) return false;
	uint8_t s = (uint8_t)sock, r[64];
	Param p = {&s, 1};
	return ask(GET_CLIENT_STATE_TCP, &p, 1, r, nullptr) && r[0] == 4;
}

// Straight to GET_DATABUF (it returns what's there, maybe nothing): asking
// AVAIL_DATA first doubled the round trips. Only an empty read asks whether
// the connection is still there.
int hal_net_read(int sock, void* buf, size_t max) {
	if (!s_ok || sock < 0) return -1;
	size_t want = max < CHUNK ? max : CHUNK;
	uint8_t s = (uint8_t)sock;
	uint8_t len[2] = {(uint8_t)want, (uint8_t)(want >> 8)};  // nina-fw reads this one little-endian
	Param p[2] = {{&s, 1}, {len, 2}};
	if (!send16(GET_DATABUF_TCP, p, 2)) return printf("net: read %d: request failed (%s)\n", sock, s_err), -1;
	int n = receive_data(GET_DATABUF_TCP, (uint8_t*)buf, max);
	if (n < 0) printf("net: read %d: reply failed (%s)\n", sock, s_err);
	if (n == 0 && !hal_net_connected(sock)) return printf("net: read %d: closed\n", sock), -1;
	return n;
}

int hal_net_write(int sock, const void* buf, size_t n) {
	if (!s_ok || sock < 0) return -1;
	const uint8_t* d = (const uint8_t*)buf;
	size_t done = 0;
	int stalls = 0;
	while (done < n) {
		size_t k = n - done < CHUNK ? n - done : CHUNK;
		uint8_t s = (uint8_t)sock, r[64];
		Param p[2] = {{&s, 1}, {d + done, k}};
		size_t rn = 0;
		if (!send16(SEND_DATA_TCP, p, 2)) return -1;
		uint8_t out[1][64];
		size_t lens[1] = {0};
		if (receive(SEND_DATA_TCP, out, lens, 1) < 1) return -1;
		memcpy(r, out[0], lens[0]);
		rn = lens[0];
		uint16_t wrote = rn >= 2 ? (uint16_t)(r[0] | r[1] << 8) : 0;
		if (!wrote) {
			if (++stalls > 50 || !hal_net_connected(sock)) return fail("the connection closed"), -1;
			vTaskDelay(pdMS_TO_TICKS(20));
			continue;
		}
		stalls = 0;
		done += wrote;
	}
	return (int)done;
}

void hal_net_close(int sock) {
	if (!s_ok || sock < 0) return;
	uint8_t s = (uint8_t)sock;
	Param p = {&s, 1};
	ask(STOP_CLIENT_TCP, &p, 1, nullptr, nullptr);
}

// An outgoing connection: plain TCP, or TLS checked against the C6's root
// certificate bundle. The C6 connects (and handshakes) before it answers.
int hal_net_open(const char* host, uint16_t port, bool tls) {
	if (!s_ok || !host || !*host) return fail("Wi-Fi is off"), -1;
	uint8_t r[64];
	if (!ask(GET_SOCKET, nullptr, 0, r, nullptr) || r[0] == 255) return fail("the C6 has no free socket"), -1;
	uint8_t sock = r[0], mode = tls ? 2 : 0;
	uint8_t ip[4] = {0, 0, 0, 0};
	uint8_t pb[2] = {(uint8_t)(port >> 8), (uint8_t)port};
	Param p[5] = {{host, strlen(host)}, {ip, 4}, {pb, 2}, {&sock, 1}, {&mode, 1}};
	s_reply_ms = 30000;
	uint8_t out[1][64];
	size_t lens[1] = {0};
	bool sent = send(START_CLIENT_TCP, p, 5);
	int n = sent ? receive(START_CLIENT_TCP, out, lens, 1) : -1;
	s_reply_ms = 10000;
	if (n < 1 || out[0][0] != 1) {
		if (sent && n == 0) fail(tls ? "couldn't make a secure connection" : "couldn't connect");
		// Give the socket back whatever happened. Without a reply (a handshake
		// past 30 s) the C6 may still finish connecting and then hold the slot
		// for good: after a few, "no free socket" (DEVNOTES #77). The stop
		// waits for the C6 to be ready, so it lands after that.
		char why[sizeof(s_err)];
		snprintf(why, sizeof(why), "%s", s_err);
		hal_net_close(sock);
		snprintf(s_err, sizeof(s_err), "%s", why);
		return -1;
	}
	return sock;
}

#endif  // RM_BOARD_METRO_P4
