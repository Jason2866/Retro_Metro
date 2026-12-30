// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Network contract: Wi-Fi through a co-processor that does the networking
// itself (an AirLift: Adafruit's nina-fw on an ESP32 or ESP32-C6, driven
// over SPI), so the main chip spends almost no RAM on it.
//
// Calls block for at most the times given; call them from a task that may
// wait (the UI's, or a worker), never from the game loop.

#ifndef RM_HAL_NET_H
#define RM_HAL_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	HAL_NET_NO_MODULE = 0,   // no co-processor answered (not started)
	HAL_NET_IDLE,            // started, not joined
	HAL_NET_CONNECTING,
	HAL_NET_CONNECTED,
	HAL_NET_NO_SSID,         // that network isn't in range
	HAL_NET_FAILED,          // wrong password, or refused
	HAL_NET_LOST,            // was connected
} hal_net_status_t;

typedef enum {
	HAL_NET_AUTH_UNKNOWN = 0,
	HAL_NET_AUTH_OPEN,
	HAL_NET_AUTH_WPA,
	HAL_NET_AUTH_WPA2,
	HAL_NET_AUTH_WPA3,
	HAL_NET_AUTH_WPA2_WPA3,
} hal_net_auth_t;

typedef struct {
	char ssid[33];
	int8_t rssi;     // dBm
	uint8_t channel;
	bool open;       // no password
	hal_net_auth_t auth;
} hal_net_ap_t;

// Resets the co-processor into Wi-Fi mode and checks it answers (~1 s).
bool hal_net_init(void);
const char* hal_net_last_error(void);
// Wi-Fi off: the co-processor held in reset (hal_net_init() starts it again).
void hal_net_off(void);
// The co-processor's firmware version ("3.3.0"), "" before init.
const char* hal_net_firmware(void);

// The networks in range, strongest first, one entry per name (~3 s).
// Returns how many were written to `out` (at most `max`), -1 on error.
int hal_net_scan(hal_net_ap_t* out, int max);

// Starts joining; follow with hal_net_status(). `password` NULL or "" for an
// open network.
bool hal_net_connect(const char* ssid, const char* password, hal_net_auth_t auth);
void hal_net_disconnect(void);
hal_net_status_t hal_net_status(void);

// While connected.
bool hal_net_ip(char* out, size_t cap);        // "192.168.1.20"
bool hal_net_ssid(char* out, size_t cap);
int hal_net_rssi(void);                        // dBm, 0 if not connected
// Seconds since 1970 from the co-processor's NTP client, 0 if not known yet.
int64_t hal_net_time(void);

// ---- A TCP server (the web file manager) ----
// Sockets are small numbers; -1 is an error or "none".
int hal_net_listen(uint16_t port);                      // the listening socket
// Stops listening, so that connections are refused. False if the co-processor
// can't: the socket stays, and what connects waits for hal_net_accept().
bool hal_net_unlisten(int server);
int hal_net_accept(int server);                         // a new connection, -1 if none waiting
int hal_net_available(int sock);                        // bytes ready, 0 none yet, -1 closed
bool hal_net_connected(int sock);
int hal_net_read(int sock, void* buf, size_t max);      // bytes read: 0 none yet, -1 closed
int hal_net_write(int sock, const void* buf, size_t n); // writes it all; n, or -1
void hal_net_close(int sock);
// An outgoing connection to host:port (TLS: the server's certificate checked
// against the co-processor's root certificates). Blocks while it connects,
// up to ~30 s. The socket, or -1 (hal_net_last_error() says why).
int hal_net_open(const char* host, uint16_t port, bool tls);

#ifdef __cplusplus
}
#endif

#endif  // RM_HAL_NET_H
