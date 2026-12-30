// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "boards/board_config.h"
#ifdef RM_BOARD_ESP32_P4_EV

// hal_net_* for the Espressif ESP32-P4-Function-EV-Board:
// Wi-Fi through the onboard ESP32-C6-MINI-1 over SDIO (ESP-Hosted), using
// ESP-IDF's esp_wifi, esp_netif, lwIP sockets, and esp_tls.

#include "hal/rm_hal_net.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <time.h>

#include "esp_event.h"
#include "esp_crt_bundle.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

extern "C" int esp_hosted_init(void);

namespace {

const int MAX_SOCKS = 8;
const int MAX_SERVERS = 2;

struct SockSlot {
	bool used;
	bool tls;
	bool eof;
	int fd;
	esp_tls_t* tls_conn;
};

SockSlot s_socks[MAX_SOCKS];
int s_servers[MAX_SERVERS] = {-1, -1};

bool s_netif_ready = false;
bool s_wifi_started = false;
bool s_ok = false;
volatile bool s_connected = false;
volatile bool s_was_connected = false;
volatile bool s_joining = false;
volatile bool s_no_ssid = false;
volatile bool s_connect_failed = false;
volatile bool s_lost = false;
volatile bool s_rejoin_disconnect = false;
SemaphoreHandle_t s_disconnect_event = nullptr;
bool s_ntp_started = false;
char s_ip_str[20] = "";
char s_ssid_str[33] = "";
char s_err[96] = "not started";

bool fail(const char* what) {
	snprintf(s_err, sizeof(s_err), "%s", what);
	return false;
}

int alloc_sock() {
	for (int i = 0; i < MAX_SOCKS; i++) {
		if (!s_socks[i].used) {
			s_socks[i].used = true;
			s_socks[i].tls = false;
			s_socks[i].eof = false;
			s_socks[i].fd = -1;
			s_socks[i].tls_conn = nullptr;
			return i;
		}
	}
	return -1;
}

hal_net_auth_t hal_auth_mode(wifi_auth_mode_t authmode) {
	switch (authmode) {
		case WIFI_AUTH_OPEN: return HAL_NET_AUTH_OPEN;
		case WIFI_AUTH_WPA_PSK: return HAL_NET_AUTH_WPA;
		case WIFI_AUTH_WPA2_PSK:
		case WIFI_AUTH_WPA_WPA2_PSK: return HAL_NET_AUTH_WPA2;
		case WIFI_AUTH_WPA3_PSK: return HAL_NET_AUTH_WPA3;
		case WIFI_AUTH_WPA2_WPA3_PSK: return HAL_NET_AUTH_WPA2_WPA3;
		default: return HAL_NET_AUTH_UNKNOWN;
	}
}

void on_wifi_event(void*, esp_event_base_t base, int32_t id, void* data) {
	if (base == WIFI_EVENT) {
		if (id == WIFI_EVENT_STA_CONNECTED) {
			auto* ev = static_cast<wifi_event_sta_connected_t*>(data);
			if (ev) snprintf(s_err, sizeof(s_err), "associated (authmode %d)", (int)ev->authmode);
		} else if (id == WIFI_EVENT_STA_DISCONNECTED) {
			auto* ev = static_cast<wifi_event_sta_disconnected_t*>(data);
			s_connected = false;
			s_joining = false;
			s_ip_str[0] = '\0';
			if (!s_rejoin_disconnect) {
				if (s_was_connected) {
					s_lost = true;
				} else if (ev && ev->reason == WIFI_REASON_NO_AP_FOUND) {
					s_no_ssid = true;
				} else {
					s_connect_failed = true;
				}
				if (ev) snprintf(s_err, sizeof(s_err), "station disconnect reason %u", ev->reason);
			}
			if (s_rejoin_disconnect && s_disconnect_event) xSemaphoreGive(s_disconnect_event);
		}
	} else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
		auto* ev = static_cast<ip_event_got_ip_t*>(data);
		if (ev) {
			snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&ev->ip_info.ip));
		}
		s_connected = true;
		s_was_connected = true;
		s_joining = false;
		s_no_ssid = false;
		s_connect_failed = false;
		s_lost = false;
		snprintf(s_err, sizeof(s_err), "ok");
	}
}

// Returns > 0 if bytes are ready to read, 0 if connected with no data, -1 if closed/error.
int sock_fd_avail(int fd) {
	if (fd < 0) return -1;
	int n = 0;
	if (lwip_ioctl(fd, FIONREAD, &n) == 0 && n > 0) return n;
	uint8_t b = 0;
	int r = lwip_recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
	if (r > 0) return 1;
	if (r == 0) return -1;
	return (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
}

}  // namespace

bool hal_net_init(void) {
	s_ok = false;
	s_joining = false;
	if (!s_disconnect_event) s_disconnect_event = xSemaphoreCreateBinary();
	if (!s_disconnect_event) return fail("Wi-Fi disconnect semaphore allocation failed");

	if (!s_netif_ready) {
		esp_err_t err = esp_netif_init();
		if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
			return fail("esp_netif_init failed");
		}
		err = esp_event_loop_create_default();
		if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
			return fail("esp_event_loop_create_default failed");
		}
		esp_netif_create_default_wifi_sta();
		s_netif_ready = true;
	}

	if (!s_wifi_started) {
		esp_hosted_init();
		wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
		if (esp_wifi_init(&cfg) != ESP_OK) {
			return fail("ESP-Hosted Wi-Fi init failed (C6 not responding?)");
		}
		esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, nullptr, nullptr);
		esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi_event, nullptr, nullptr);
		if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_start() != ESP_OK) {
			return fail("ESP-Hosted Wi-Fi start failed");
		}
		s_wifi_started = true;
	}

	s_ok = true;
	snprintf(s_err, sizeof(s_err), "ok");
	return true;
}

const char* hal_net_last_error(void) {
	return s_err;
}

void hal_net_off(void) {
	for (int i = 0; i < MAX_SOCKS; i++) {
		if (s_socks[i].used) hal_net_close(i);
	}
	for (int i = 0; i < MAX_SERVERS; i++) {
		if (s_servers[i] >= 0) {
			lwip_close(s_servers[i]);
			s_servers[i] = -1;
		}
	}
	// Keep WIFI_STA active: toggling WIFI_MODE_NULL -> WIFI_MODE_STA can wedge ESP-Hosted RPC.
	if (s_wifi_started) esp_wifi_disconnect();
	s_ok = false;
	s_connected = false;
	s_was_connected = false;
	s_joining = false;
	s_ip_str[0] = '\0';
	snprintf(s_err, sizeof(s_err), "off");
}

const char* hal_net_firmware(void) {
	return s_ok ? "esp-hosted" : "";
}

int hal_net_scan(hal_net_ap_t* out, int max) {
	if (!s_ok || !out || max <= 0) return -1;

	wifi_scan_config_t scan_cfg = {};
	scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
	scan_cfg.scan_time.active.max = 150;
	if (esp_wifi_scan_start(&scan_cfg, true) != ESP_OK) {
		fail("Wi-Fi scan failed");
		return -1;
	}

	uint16_t num = 0;
	if (esp_wifi_scan_get_ap_num(&num) != ESP_OK || num == 0) return 0;

	wifi_ap_record_t* recs = static_cast<wifi_ap_record_t*>(calloc(num, sizeof(wifi_ap_record_t)));
	if (!recs) return -1;
	if (esp_wifi_scan_get_ap_records(&num, recs) != ESP_OK) {
		free(recs);
		fail("Wi-Fi scan records failed");
		return -1;
	}

	int count = 0;
	for (uint16_t i = 0; i < num && count < max; i++) {
		const char* ssid = reinterpret_cast<const char*>(recs[i].ssid);
		if (!ssid[0]) continue;
		bool dup = false;
		int8_t rssi = recs[i].rssi;
		for (int j = 0; j < count; j++) {
			if (strncmp(out[j].ssid, ssid, sizeof(out[j].ssid)) == 0) {
				if (rssi > out[j].rssi) {
					out[j].rssi = rssi;
					out[j].channel = recs[i].primary;
					out[j].open = (recs[i].authmode == WIFI_AUTH_OPEN);
					out[j].auth = hal_auth_mode(recs[i].authmode);
				}
				dup = true;
				break;
			}
		}
		if (dup) continue;
		snprintf(out[count].ssid, sizeof(out[count].ssid), "%s", ssid);
		out[count].rssi = rssi;
		out[count].channel = recs[i].primary;
		out[count].open = (recs[i].authmode == WIFI_AUTH_OPEN);
		out[count].auth = hal_auth_mode(recs[i].authmode);
		count++;
	}
	free(recs);

	// Sort strongest first.
	for (int i = 0; i < count; i++) {
		for (int j = i + 1; j < count; j++) {
			if (out[j].rssi > out[i].rssi) {
				hal_net_ap_t tmp = out[i];
				out[i] = out[j];
				out[j] = tmp;
			}
		}
	}
	return count;
}

bool hal_net_connect(const char* ssid, const char* password, hal_net_auth_t auth) {
	if (!s_ok || !ssid || !*ssid) return fail("no network name");
	wifi_config_t wc = {};
	size_t ssid_len = strlen(ssid);
	size_t password_len = password ? strlen(password) : 0;
	if (ssid_len > sizeof(wc.sta.ssid)) return fail("network name too long");
	if (password_len > sizeof(wc.sta.password)) return fail("password too long");

	// ESP-Hosted can still be completing an earlier auto-join. In that state
	// it caches set_config() and a second connect request may not start a new
	// association. Wait for the disconnect event before replacing the config.
	if (s_connected || s_joining) {
		xSemaphoreTake(s_disconnect_event, 0);
		s_rejoin_disconnect = true;
		esp_err_t err = esp_wifi_disconnect();
		if (err == ESP_OK) {
			if (xSemaphoreTake(s_disconnect_event, pdMS_TO_TICKS(3000)) != pdTRUE) {
				s_rejoin_disconnect = false;
				return fail("timed out disconnecting previous Wi-Fi attempt");
			}
		} else if (err != ESP_ERR_WIFI_NOT_CONNECT) {
			s_rejoin_disconnect = false;
			return fail("couldn't disconnect previous Wi-Fi attempt");
		}
		s_rejoin_disconnect = false;
	}

	s_connected = false;
	s_was_connected = false;
	s_no_ssid = false;
	s_connect_failed = false;
	s_lost = false;
	s_joining = true;
	snprintf(s_err, sizeof(s_err), "joining");
	snprintf(s_ssid_str, sizeof(s_ssid_str), "%s", ssid);

	memcpy(wc.sta.ssid, ssid, ssid_len);
	if (password_len) memcpy(wc.sta.password, password, password_len);
	wc.sta.threshold.authmode = auth == HAL_NET_AUTH_WPA3 ? WIFI_AUTH_WPA3_PSK : WIFI_AUTH_OPEN;
	wc.sta.pmf_cfg.capable = true;
	wc.sta.pmf_cfg.required = auth == HAL_NET_AUTH_WPA3;
	wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

	if (esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK || esp_wifi_connect() != ESP_OK) {
		s_joining = false;
		return fail("esp_wifi_connect failed");
	}
	return true;
}

void hal_net_disconnect(void) {
	s_joining = false;
	s_connected = false;
	s_was_connected = false;
	s_ip_str[0] = '\0';
	if (s_ok) esp_wifi_disconnect();
}

hal_net_status_t hal_net_status(void) {
	if (!s_ok) return HAL_NET_NO_MODULE;
	if (s_connected) {
		if (!s_ntp_started) {
			esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
			esp_netif_sntp_init(&cfg);
			s_ntp_started = true;
		}
		return HAL_NET_CONNECTED;
	}
	if (s_no_ssid) return HAL_NET_NO_SSID;
	if (s_connect_failed) return HAL_NET_FAILED;
	if (s_lost) return HAL_NET_LOST;
	if (s_joining) return HAL_NET_CONNECTING;
	return HAL_NET_IDLE;
}

bool hal_net_ip(char* out, size_t cap) {
	if (!s_ok || !out || !cap || !s_connected || !s_ip_str[0]) return false;
	snprintf(out, cap, "%s", s_ip_str);
	return true;
}

bool hal_net_ssid(char* out, size_t cap) {
	if (!s_ok || !out || !cap || !s_connected || !s_ssid_str[0]) return false;
	snprintf(out, cap, "%s", s_ssid_str);
	return true;
}

int hal_net_rssi(void) {
	static int s_last_rssi = 0;
	static uint32_t s_last_ms = 0;
	if (!s_ok || !s_connected) {
		s_last_rssi = 0;
		s_last_ms = 0;
		return 0;
	}
	uint32_t now = (uint32_t)(esp_timer_get_time() / 1000ULL);
	if (!s_last_ms || now - s_last_ms >= 15000) {
		wifi_ap_record_t ap = {};
		if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) s_last_rssi = ap.rssi;
		s_last_ms = now;
	}
	return s_last_rssi;
}

int64_t hal_net_time(void) {
	if (!s_ok || !s_ntp_started) return 0;
	time_t now = time(nullptr);
	return now > 1700000000 ? (int64_t)now : 0;
}

int hal_net_listen(uint16_t port) {
	if (!s_ok) return -1;
	for (int i = 0; i < MAX_SERVERS; i++) {
		if (s_servers[i] < 0) {
			int fd = lwip_socket(AF_INET, SOCK_STREAM, 0);
			if (fd < 0) return -1;
			int yes = 1;
			lwip_setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
			struct sockaddr_in addr = {};
			addr.sin_family = AF_INET;
			addr.sin_addr.s_addr = htonl(INADDR_ANY);
			addr.sin_port = htons(port);
			if (lwip_bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0 ||
			    lwip_listen(fd, 4) != 0) {
				lwip_close(fd);
				return -1;
			}
			int flags = lwip_fcntl(fd, F_GETFL, 0);
			lwip_fcntl(fd, F_SETFL, flags | O_NONBLOCK);
			s_servers[i] = fd;
			return i;
		}
	}
	return -1;
}

bool hal_net_unlisten(int server) {
	if (server < 0 || server >= MAX_SERVERS || s_servers[server] < 0) return true;
	lwip_close(s_servers[server]);
	s_servers[server] = -1;
	return true;
}

int hal_net_accept(int server) {
	if (!s_ok || server < 0 || server >= MAX_SERVERS || s_servers[server] < 0) return -1;
	int cfd = lwip_accept(s_servers[server], nullptr, nullptr);
	if (cfd < 0) return -1;
	int sock = alloc_sock();
	if (sock < 0) {
		lwip_close(cfd);
		return -1;
	}
	struct timeval tv = {.tv_sec = 15, .tv_usec = 0};
	lwip_setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	lwip_setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	s_socks[sock].tls = false;
	s_socks[sock].fd = cfd;
	return sock;
}

int hal_net_available(int sock) {
	if (!s_ok || sock < 0 || sock >= MAX_SOCKS || !s_socks[sock].used) return -1;
	SockSlot& s = s_socks[sock];
	if (s.tls) {
		if (s.eof || !s.tls_conn) return -1;
		ssize_t avail = esp_tls_get_bytes_avail(s.tls_conn);
		if (avail > 0) return (int)avail;
		int fd = -1;
		if (esp_tls_get_conn_sockfd(s.tls_conn, &fd) == ESP_OK && fd >= 0) {
			int a = sock_fd_avail(fd);
			if (a < 0) {
				s.eof = true;
				return -1;
			}
			return a;
		}
		return 0;
	}
	return sock_fd_avail(s.fd);
}

bool hal_net_connected(int sock) {
	if (!s_ok || sock < 0 || sock >= MAX_SOCKS || !s_socks[sock].used) return false;
	SockSlot& s = s_socks[sock];
	if (s.tls) {
		if (s.eof || !s.tls_conn) return false;
		if (esp_tls_get_bytes_avail(s.tls_conn) > 0) return true;
		int fd = -1;
		if (esp_tls_get_conn_sockfd(s.tls_conn, &fd) == ESP_OK && fd >= 0) {
			return sock_fd_avail(fd) >= 0;
		}
		return false;
	}
	return sock_fd_avail(s.fd) >= 0;
}

int hal_net_read(int sock, void* buf, size_t max) {
	if (!s_ok || sock < 0 || sock >= MAX_SOCKS || !s_socks[sock].used) return -1;
	if (max == 0) return 0;
	SockSlot& s = s_socks[sock];
	if (s.tls) {
		if (s.eof || !s.tls_conn) return -1;
		ssize_t tls_avail = esp_tls_get_bytes_avail(s.tls_conn);
		size_t want = max;
		if (tls_avail > 0) {
			if ((size_t)tls_avail < want) want = (size_t)tls_avail;
		} else {
			int fd = -1;
			if (esp_tls_get_conn_sockfd(s.tls_conn, &fd) != ESP_OK || fd < 0) return 0;
			int a = sock_fd_avail(fd);
			if (a < 0) {
				s.eof = true;
				return -1;
			}
			if (a == 0) return 0;
		}
		int r = esp_tls_conn_read(s.tls_conn, buf, want);
		if (r == 0) {
			s.eof = true;
			return -1;
		}
		if (r < 0) {
			if (r == ESP_TLS_ERR_SSL_WANT_READ || r == ESP_TLS_ERR_SSL_WANT_WRITE) return 0;
			s.eof = true;
			return -1;
		}
		return r;
	}
	int r = lwip_recv(s.fd, buf, max, MSG_DONTWAIT);
	if (r > 0) return r;
	if (r == 0) return -1;
	return (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
}

int hal_net_write(int sock, const void* buf, size_t n) {
	if (!s_ok || sock < 0 || sock >= MAX_SOCKS || !s_socks[sock].used) return -1;
	SockSlot& s = s_socks[sock];
	const uint8_t* p = static_cast<const uint8_t*>(buf);
	size_t off = 0;
	if (s.tls) {
		if (s.eof || !s.tls_conn) return -1;
		while (off < n) {
			int w = esp_tls_conn_write(s.tls_conn, p + off, n - off);
			if (w < 0) {
				if (w == ESP_TLS_ERR_SSL_WANT_READ || w == ESP_TLS_ERR_SSL_WANT_WRITE) continue;
				return -1;
			}
			if (w == 0) return -1;
			off += (size_t)w;
		}
		return (int)n;
	}
	while (off < n) {
		int w = lwip_send(s.fd, p + off, n - off, 0);
		if (w <= 0) return -1;
		off += (size_t)w;
	}
	return (int)n;
}

void hal_net_close(int sock) {
	if (sock < 0 || sock >= MAX_SOCKS || !s_socks[sock].used) return;
	SockSlot& s = s_socks[sock];
	if (s.tls) {
		if (s.tls_conn) {
			esp_tls_conn_destroy(s.tls_conn);
			s.tls_conn = nullptr;
		}
	} else if (s.fd >= 0) {
		lwip_close(s.fd);
		s.fd = -1;
	}
	s.used = false;
	s.eof = false;
}

int hal_net_open(const char* host, uint16_t port, bool tls) {
	if (!s_ok || !host || !*host) return fail("Wi-Fi is off"), -1;
	int sock = alloc_sock();
	if (sock < 0) return fail("no free socket"), -1;
	s_socks[sock].tls = tls;

	if (tls) {
		esp_tls_t* t = esp_tls_init();
		if (!t) {
			s_socks[sock].used = false;
			return fail("out of memory"), -1;
		}
		esp_tls_cfg_t cfg = {};
		cfg.timeout_ms = 30000;
		cfg.crt_bundle_attach = esp_crt_bundle_attach;
		if (esp_tls_conn_new_sync(host, (int)strlen(host), (int)port, &cfg, t) <= 0) {
			esp_tls_conn_destroy(t);
			s_socks[sock].used = false;
			return fail("couldn't make a secure connection"), -1;
		}
		s_socks[sock].tls_conn = t;
		return sock;
	}

	char port_str[8];
	snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);
	struct addrinfo hints = {};
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	struct addrinfo* res = nullptr;
	if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
		s_socks[sock].used = false;
		return fail("couldn't resolve host"), -1;
	}
	int fd = lwip_socket(res->ai_family, res->ai_socktype, res->ai_protocol);
	if (fd < 0) {
		freeaddrinfo(res);
		s_socks[sock].used = false;
		return fail("couldn't create socket"), -1;
	}
	struct timeval tv = {.tv_sec = 15, .tv_usec = 0};
	lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	lwip_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	if (lwip_connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
		lwip_close(fd);
		freeaddrinfo(res);
		s_socks[sock].used = false;
		return fail("couldn't connect"), -1;
	}
	freeaddrinfo(res);
	s_socks[sock].fd = fd;
	return sock;
}

#endif  // RM_BOARD_ESP32_P4_EV
