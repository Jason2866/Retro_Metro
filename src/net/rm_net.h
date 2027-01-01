// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// The Wi-Fi manager: what the launcher asks of the network, over the
// board's hal_net (src/hal/rm_hal_net.h). Scanning takes ~5 s and joining
// ~5 s, so the work runs on a worker the platform starts (a FreeRTOS task on
// the board, a thread in the preview), in rm_net_run(); the UI only posts
// requests and reads a snapshot, never waiting.
//
// The network to join is a text that is written when a network chosen on screen joins:
//   ssid=MyNetwork
//   password=my password
// The board keeps it in its flash (rm_net_set_store). Without that, and to give the
// board a network by hand, it lives in <root>/retro_metro/wifi.txt.
// Board-agnostic.

#ifndef RM_NET_H
#define RM_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hal/rm_hal_net.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	bool enabled;             // Wi-Fi is wanted on
	bool module;              // the co-processor answered
	hal_net_status_t status;
	bool scanning;
	bool joining;
	char ssid[33];            // the network joined, or being joined
	char ip[16];              // while connected
	int rssi;                 // dBm, while connected
	int64_t time;             // seconds since 1970 at time_ms, 0 if not known yet
	uint32_t time_ms;         // rm_net's clock (ms) when `time` was read
	uint32_t scan_seq;        // +1 each time a scan finishes
	uint32_t change_seq;      // +1 whenever anything here changes
	char firmware[16];        // the co-processor's ("3.3.0")
	char message[96];         // the last thing that went wrong, or ""
} rm_net_state_t;

// Where wifi.txt lives (<root>/retro_metro/wifi.txt), before the worker starts.
void rm_net_begin(const char* root);

// Where the network is kept instead. read: free() its result, NULL if there is none.
// A wifi.txt on the card is taken over when Wi-Fi starts, and then removed from the card.
void rm_net_set_store(char* (*read)(void), bool (*write)(const char* text));

// Where the worker reports what it does (never a password), or NULL.
void rm_net_set_log(void (*log)(const char* line));

// Called on the worker with the network's time (seconds since 1970) when it
// first arrives after joining, and hourly while connected: for setting the
// platform's clock. NULL for none.
void rm_net_set_clock(void (*set)(int64_t when));

// The worker: loops forever. Run it on a task or thread that may block.
void rm_net_run(void);

// ---- From the UI (any thread; none of these wait) ----
void rm_net_enable(bool on);   // on: start the co-processor, join the saved network
void rm_net_scan(void);        // finished when scan_seq goes up
// The last scan's networks, strongest first (at most `max`).
int rm_net_scan_results(hal_net_ap_t* out, int max);
// Joins, and saves it once it has joined.
void rm_net_join(const char* ssid, const char* password, hal_net_auth_t auth);
void rm_net_get(rm_net_state_t* out);
// The web file manager (src/net/rm_web.h) on or off; it serves while
// connected. rm_web_begin() first.
void rm_net_web(bool on);
// The saved network's name, false if none.
bool rm_net_saved_ssid(char* out, size_t cap);

// Seconds since 1970 now, from the network's time, 0 if not known.
int64_t rm_net_now(void);

#ifdef __cplusplus
}
#endif

#endif  // RM_NET_H
