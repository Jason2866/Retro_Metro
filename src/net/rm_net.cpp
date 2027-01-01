// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// See rm_net.h.

#include "net/rm_net.h"
#include "net/rm_web.h"
#include "net/rm_scrape.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>

namespace {

const int MAX_APS = 24;
const uint32_t POLL_MS = 1000;      // status while on
const uint32_t JOIN_TIMEOUT_MS = 25000;
// The C6 keeps saying how the last join ended until a new one gets going, so
// a failure read before it has said anything else is taken as the old one's
// for this long (a real wrong password still shows, just later at worst).
const uint32_t STALE_FAIL_MS = 8000;

std::mutex g_mu;
std::mutex g_file_mu;  // wifi.txt and wifi.tmp: the worker saves, the UI reads. Taken before g_mu.
std::string g_file;  // <root>/retro_metro/wifi.txt
std::string g_tmp;   // wifi.tmp beside it, while saving (rm_web.cpp keeps both private)

// Requests (UI -> worker), under g_mu.
bool g_want_on = false;
bool g_want_scan = false;
bool g_want_join = false;
bool g_want_web = false;
std::string g_join_ssid, g_join_pass;
hal_net_auth_t g_join_auth = HAL_NET_AUTH_UNKNOWN;

// Results (worker -> UI), under g_mu.
rm_net_state_t g_st = {};
hal_net_ap_t g_aps[MAX_APS];
int g_nap = 0;

uint32_t now_ms() {
	using namespace std::chrono;
	return (uint32_t)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void sleep_ms(uint32_t ms) {
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

char* (*g_store_read)(void) = nullptr;
bool (*g_store_write)(const char*) = nullptr;
void (*g_log)(const char*) = nullptr;
void (*g_set_clock)(int64_t) = nullptr;

void logf(const char* fmt, ...) {
	if (!g_log) return;
	char line[160];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	g_log(line);
}

void changed() {
	g_st.change_seq++;
}  // under g_mu

void set_message(const char* m) {
	std::lock_guard<std::mutex> l(g_mu);
	snprintf(g_st.message, sizeof(g_st.message), "%s", m);
	changed();
}

// Under g_file_mu.
bool read_card(std::string* text) {
	// A power cut between the two last steps of save() leaves only the new file.
	struct stat st;
	if (stat(g_file.c_str(), &st) != 0) rename(g_tmp.c_str(), g_file.c_str());
	FILE* f = fopen(g_file.c_str(), "r");
	if (!f) return false;
	// All of it or nothing: what is read here goes to the store, and the file is removed
	const size_t MOST = 16 * 1024;
	char buf[512];
	size_t n;
	text->clear();
	while (text->size() <= MOST && (n = fread(buf, 1, sizeof(buf), f)) > 0) text->append(buf, n);
	const bool ok = !ferror(f) && text->size() <= MOST;
	fclose(f);
	if (!ok) logf("wifi: couldn't read %s, or it is too long", g_file.c_str());
	return ok;
}

bool parse(const std::string& text, std::string* ssid, std::string* pass, hal_net_auth_t* auth) {
	ssid->clear();  // nothing of another text that didn't do
	pass->clear();
	if (auth) *auth = HAL_NET_AUTH_UNKNOWN;
	for (size_t at = 0; at < text.size();) {
		const size_t end = std::min(text.find_first_of("\r\n", at), text.size());
		const std::string line = text.substr(at, end - at);
		at = end + 1;
		if (!line.compare(0, 5, "ssid=")) *ssid = line.substr(5);
		else if (!line.compare(0, 9, "password=")) *pass = line.substr(9);
		else if (auth && !line.compare(0, 5, "auth=")) {
			int value = atoi(line.c_str() + 5);
			if (value >= HAL_NET_AUTH_UNKNOWN && value <= HAL_NET_AUTH_WPA2_WPA3) *auth = (hal_net_auth_t)value;
		}
	}
	return !ssid->empty();
}

bool read_store(std::string* text) {
	char* const t = g_store_read ? g_store_read() : nullptr;
	if (t) *text = t;
	free(t);
	return t != nullptr;
}

// Under g_file_mu. The card's file goes first: somebody has put it there by hand, or
// an older firmware did.
bool read_file(std::string* ssid, std::string* pass, hal_net_auth_t* auth) {
	std::string text, kept;
	if (!read_card(&text) || !parse(text, ssid, pass, auth)) return read_store(&text) && parse(text, ssid, pass, auth);
	// It goes from the card only when the store really has it
	if (g_store_write && g_store_write(text.c_str()) && read_store(&kept) && kept == text) remove(g_file.c_str());
	return true;
}

bool read_saved(std::string* ssid, std::string* pass, hal_net_auth_t* auth) {
	std::lock_guard<std::mutex> l(g_file_mu);
	return read_file(ssid, pass, auth);
}

void save(const std::string& ssid, const std::string& pass, hal_net_auth_t auth) {
	std::lock_guard<std::mutex> l(g_file_mu);
	// This runs after every join, so mostly there is nothing new to write.
	std::string old_ssid, old_pass;
	hal_net_auth_t old_auth = HAL_NET_AUTH_UNKNOWN;
	if (read_file(&old_ssid, &old_pass, &old_auth) && old_ssid == ssid && old_pass == pass && old_auth == auth) return;
	// A new file, then a rename: truncating the old one would make FatFs look for
	// free space from there on, and the next save would read through the whole FAT
	// (4 s on a full card).
	const char* failed = "Joined, but couldn't save the network";
	const std::string text = "# Retro_Metro Wi-Fi: the network it joins (written by Network settings)\nssid=" + ssid +
	                         "\npassword=" + pass + "\nauth=" + std::to_string((int)auth) + "\n";
	if (g_store_write) {
		// A file that is still on the card would go first, and bring the old network back
		if (!g_store_write(text.c_str()) || (remove(g_file.c_str()) != 0 && errno != ENOENT)) set_message(failed);
		return;
	}
	FILE* f = fopen(g_tmp.c_str(), "w");
	if (!f) return set_message(failed);
	const bool written = fputs(text.c_str(), f) >= 0;
	if (fclose(f) != 0 || !written) return set_message(failed);
	remove(g_file.c_str());  // FAT's rename won't overwrite
	if (rename(g_tmp.c_str(), g_file.c_str()) != 0) set_message(failed);
}

const char* why(hal_net_status_t s) {
	switch (s) {
		case HAL_NET_NO_SSID: return "isn't in range";
		case HAL_NET_FAILED: return "refused to join (wrong password?)";
		case HAL_NET_LOST: return "dropped the connection";
		default: return "didn't answer";
	}
}

const char* auth_name(hal_net_auth_t auth) {
	switch (auth) {
		case HAL_NET_AUTH_OPEN: return "open";
		case HAL_NET_AUTH_WPA: return "WPA";
		case HAL_NET_AUTH_WPA2: return "WPA2";
		case HAL_NET_AUTH_WPA3: return "WPA3-Personal";
		case HAL_NET_AUTH_WPA2_WPA3: return "WPA2/WPA3";
		default: return "unknown security";
	}
}

}  // namespace

void rm_net_set_store(char* (*read)(void), bool (*write)(const char* text)) {
	g_store_read = read;
	g_store_write = write;
}

void rm_net_set_log(void (*log)(const char* line)) {
	g_log = log;
}
void rm_net_set_clock(void (*set)(int64_t when)) {
	g_set_clock = set;
}

void rm_net_begin(const char* root) {
	g_file = std::string(root) + "/retro_metro/wifi.txt";
	g_tmp = std::string(root) + "/retro_metro/wifi.tmp";
}

void rm_net_run(void) {
	bool on = false;               // the co-processor started
	bool joining = false, save_it = false;
	bool join_heard = false;  // the C6 has said something other than a failure since the join was sent
	uint32_t join_at = 0, next_poll = 0, next_rssi = 0, next_clock = 0;
	bool clock_set = false;  // since joining
	std::string jssid, jpass;
	hal_net_auth_t j_auth = HAL_NET_AUTH_UNKNOWN;
	for (;;) {
		bool want_on, want_scan, want_join, want_web;
		{
			std::lock_guard<std::mutex> l(g_mu);
			want_on = g_want_on;
			want_web = g_want_web;
			want_scan = g_want_scan;
			want_join = g_want_join;
			g_want_scan = g_want_join = false;
			if (want_join) {
				jssid = g_join_ssid;
				jpass = g_join_pass;
				j_auth = g_join_auth;
			}
		}

		if (want_on && !on) {  // start, and join the saved network
			rm_web_reset();
			on = hal_net_init();
			std::string s, p;
			hal_net_auth_t saved_auth = HAL_NET_AUTH_UNKNOWN;
			bool saved = on && read_saved(&s, &p, &saved_auth);
			if (on)
				logf("wifi: C6 started: %s%s%s", hal_net_firmware(), saved ? "; joining saved " : "",
				     saved ? s.c_str() : "");
			else logf("wifi: C6 didn't start: %s", hal_net_last_error());
			std::lock_guard<std::mutex> l(g_mu);
			g_st.module = on;
			snprintf(g_st.firmware, sizeof(g_st.firmware), "%s", hal_net_firmware());
			if (!on) snprintf(g_st.message, sizeof(g_st.message), "Wi-Fi didn't start: %s", hal_net_last_error());
			else g_st.message[0] = 0;
			if (saved && !want_join) {
				want_join = true;
				jssid = s;
				jpass = p;
				j_auth = saved_auth;
			}
			changed();
		}
		if (!want_on && on) {  // off
			hal_net_disconnect();
			hal_net_off();
			rm_web_reset();
			on = joining = false;
			logf("wifi: off");
			std::lock_guard<std::mutex> l(g_mu);
			g_st.module = g_st.joining = g_st.scanning = false;
			g_st.status = HAL_NET_IDLE;
			g_st.ip[0] = 0;
			g_st.rssi = 0;
			changed();
		}

		if (on && want_scan) {
			{
				std::lock_guard<std::mutex> l(g_mu);
				g_st.scanning = true;
				changed();
			}
			static hal_net_ap_t aps[MAX_APS];
			int n = hal_net_scan(aps, MAX_APS);
			if (n >= 0) logf("wifi: scan found %d networks", n);
			else logf("wifi: scan failed: %s", hal_net_last_error());
			std::lock_guard<std::mutex> l(g_mu);
			g_st.scanning = false;
			if (n >= 0) {
				memcpy(g_aps, aps, sizeof(hal_net_ap_t) * (size_t)n);
				g_nap = n;
			} else {
				snprintf(g_st.message, sizeof(g_st.message), "The scan failed: %s", hal_net_last_error());
			}
			g_st.scan_seq++;
			changed();
		}

		if (on && want_join) {
			if (j_auth == HAL_NET_AUTH_UNKNOWN && !jpass.empty()) {
				hal_net_ap_t aps[MAX_APS];
				int n = hal_net_scan(aps, MAX_APS);
				for (int i = 0; i < n; i++) {
					if (!strcmp(aps[i].ssid, jssid.c_str())) {
						j_auth = aps[i].auth;
						break;
					}
				}
			}
			// (The web file manager's listening socket stays: it's the C6's, and
			// nina-fw can't close one to listen again.)
			bool ok = hal_net_connect(jssid.c_str(), jpass.c_str(), j_auth);
			if (ok)
				logf("wifi: joining %s (%s, %s)", jssid.c_str(), auth_name(j_auth),
				     jpass.empty() ? "no password" : "with password");
			else logf("wifi: couldn't join %s: %s", jssid.c_str(), hal_net_last_error());
			joining = ok;
			save_it = ok;
			join_heard = false;
			join_at = now_ms();
			next_poll = 0;
			std::lock_guard<std::mutex> l(g_mu);
			g_st.joining = ok;
			snprintf(g_st.ssid, sizeof(g_st.ssid), "%s", jssid.c_str());
			g_st.ip[0] = 0;
			if (!ok)
				snprintf(g_st.message, sizeof(g_st.message), "Couldn't join %s: %s", jssid.c_str(),
				         hal_net_last_error());
			else g_st.message[0] = 0;
			changed();
		}

		uint32_t t = now_ms();
		if (on && (int32_t)(t - next_poll) >= 0) {
			next_poll = t + (joining ? 250 : POLL_MS);
			hal_net_status_t s = hal_net_status();
			char ip[16] = "";
			int rssi = 0;
			int64_t when = 0;
			if (s == HAL_NET_CONNECTED) {
				hal_net_ip(ip, sizeof(ip));
				if ((int32_t)(t - next_rssi) >= 0) {
					rssi = hal_net_rssi();
					next_rssi = t + 3000;
				}
				when = hal_net_time();
			}
			bool failed = s == HAL_NET_NO_SSID || s == HAL_NET_FAILED;
			if (joining && !failed) join_heard = true;
			bool done_ok = joining && s == HAL_NET_CONNECTED;
			bool done_bad = joining && ((failed && (join_heard || (int32_t)(t - join_at) > (int32_t)STALE_FAIL_MS)) ||
			                            (int32_t)(t - join_at) > (int32_t)JOIN_TIMEOUT_MS);
			if (done_ok) {
				char a[16] = "";
				hal_net_ip(a, sizeof(a));
				logf("wifi: joined %s in %u ms, %s", jssid.c_str(), (unsigned)(t - join_at), a);
			}
			if (done_bad) logf("wifi: %s %s (status %d; %s)", jssid.c_str(), why(s), (int)s, hal_net_last_error());
			if (done_ok && save_it) save(jssid, jpass, j_auth);
			if (s != HAL_NET_CONNECTED) clock_set = false;
			if (when && (!clock_set || (int32_t)(t - next_clock) >= 0)) {
				if (!clock_set) {
					time_t tt = (time_t)when;
					struct tm u;
					gmtime_r(&tt, &u);
					logf("wifi: time %04d-%02d-%02d %02d:%02d:%02d UTC, %u ms after joining", u.tm_year + 1900,
					     u.tm_mon + 1, u.tm_mday, u.tm_hour, u.tm_min, u.tm_sec, (unsigned)(t - join_at));
				}
				if (g_set_clock) g_set_clock(when);
				clock_set = true;
				next_clock = t + 3600000;
			}
			std::lock_guard<std::mutex> l(g_mu);
			if (done_ok || done_bad) joining = g_st.joining = false;
			if (done_bad) {
				snprintf(g_st.message, sizeof(g_st.message), "%s %s", jssid.c_str(), why(s));
				g_st.status = s == HAL_NET_CONNECTED ? HAL_NET_IDLE : s;
			}
			bool diff = s != g_st.status || strcmp(ip, g_st.ip) || (rssi && rssi != g_st.rssi);
			g_st.status = s;
			snprintf(g_st.ip, sizeof(g_st.ip), "%s", ip);
			if (rssi) g_st.rssi = rssi;
			if (s != HAL_NET_CONNECTED) g_st.rssi = 0;
			if (s == HAL_NET_CONNECTED && !g_st.ssid[0]) hal_net_ssid(g_st.ssid, sizeof(g_st.ssid));
			if (when && !g_st.time) diff = true;
			if (when) {
				g_st.time = when;
				g_st.time_ms = t;
			}
			if (diff || done_ok || done_bad) changed();
		}
		bool connected;
		{
			std::lock_guard<std::mutex> l(g_mu);
			connected = g_st.status == HAL_NET_CONNECTED;
		}
		bool busy = false;
		if (on && connected && !joining) {
			rm_web_poll(want_web);
			busy = rm_scrape_step();  // one download or so, then round again
		}
		sleep_ms(busy ? 1 : joining ? 50 : 100);
	}
}

void rm_net_enable(bool on) {
	std::lock_guard<std::mutex> l(g_mu);
	if (g_want_on == on) return;
	g_want_on = on;
	g_st.enabled = on;
	changed();
}

void rm_net_web(bool on) {
	std::lock_guard<std::mutex> l(g_mu);
	g_want_web = on;
}

void rm_net_scan(void) {
	std::lock_guard<std::mutex> l(g_mu);
	g_want_scan = true;
	g_st.scanning = g_st.module;  // shows at once; the worker confirms
	changed();
}

int rm_net_scan_results(hal_net_ap_t* out, int max) {
	std::lock_guard<std::mutex> l(g_mu);
	int n = g_nap < max ? g_nap : max;
	memcpy(out, g_aps, sizeof(hal_net_ap_t) * (size_t)n);
	return n;
}

void rm_net_join(const char* ssid, const char* password, hal_net_auth_t auth) {
	std::lock_guard<std::mutex> l(g_mu);
	g_join_ssid = ssid ? ssid : "";
	g_join_pass = password ? password : "";
	g_join_auth = auth;
	g_want_join = true;
	g_st.joining = true;
	snprintf(g_st.ssid, sizeof(g_st.ssid), "%s", g_join_ssid.c_str());
	g_st.message[0] = 0;
	changed();
}

void rm_net_get(rm_net_state_t* out) {
	std::lock_guard<std::mutex> l(g_mu);
	*out = g_st;
}

bool rm_net_saved_ssid(char* out, size_t cap) {
	std::string s, p;
	if (!read_saved(&s, &p, nullptr)) return false;
	snprintf(out, cap, "%s", s.c_str());
	return true;
}

int64_t rm_net_now(void) {
	std::lock_guard<std::mutex> l(g_mu);
	if (!g_st.time) return 0;
	return g_st.time + (int64_t)((now_ms() - g_st.time_ms) / 1000);
}
