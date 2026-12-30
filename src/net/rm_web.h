// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// The web file manager: a small web server on port 80, so a browser on the
// same network can look through the SD card, add ROMs, and fetch saves.
// One page (embedded here) and a few calls:
//   GET    /api/list?path=/roms        a folder, as JSON
//   GET    /api/file?path=...          a file
//   PUT    /api/file?path=...          a file, the request's body
//   DELETE /api/file?path=...          a file or an empty folder
//   POST   /api/mkdir?path=...         a folder
//   POST   /api/rename?path=...&to=... a file or folder, renamed in place
//   GET    /api/info                   the card's size and free space
// Paths are inside the card; ".." is refused, and so is wifi.txt (the Wi-Fi
// password). There is no password: it's for a home network, and only on
// while the "Web file manager" setting is.
//
// It runs on the network worker (src/net/rm_net.cpp), one request at a
// time, over the board's hal_net sockets. Board-agnostic.

#ifndef RM_WEB_H
#define RM_WEB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The card's root ("/sdcard"), and its size for /api/info (NULL for none).
void rm_web_begin(const char* root, bool (*card_space)(uint64_t* total, uint64_t* free_bytes));

// From the worker while connected: listens when first `on`, then serves
// what's waiting (when not `on`, turns requests away). Returns at once if
// nothing is waiting; a transfer takes as long as it takes.
void rm_web_poll(bool on);

// A game is running: the server is off, and a transfer under way is broken off
// (the card, the network and core 0 are the game's). Waits until it is, for 2 s at
// most. Any thread but rm_web_poll()'s.
void rm_web_pause(bool paused);

// Where it reports each transfer (size, time, where the time went), or NULL.
void rm_web_set_log(void (*log)(const char* line));

// The co-processor restarted: its sockets are gone.
void rm_web_reset(void);

// True once after something under /roms changed over the web and nothing
// has changed for `quiet_ms` since: time to rescan the games. Any thread.
bool rm_web_roms_changed(uint32_t quiet_ms);

#ifdef __cplusplus
}
#endif

#endif  // RM_WEB_H
