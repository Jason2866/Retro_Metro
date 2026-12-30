// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// See rm_web.h.

#include "net/rm_web.h"

#include "hal/rm_hal_net.h"

#include <ctype.h>
#include <stdarg.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace {

const uint16_t PORT = 80;
const size_t IO = 4000;              // a socket read or write (the AirLift's chunk)
const size_t CARD_IO = 8192;         // the SD card is quicker in bigger pieces
const size_t HEADER_MAX = 2048;
const uint32_t IDLE_MS = 15000;      // a stalled transfer gives up

std::string g_root;
bool (*g_space)(uint64_t*, uint64_t*) = nullptr;
int g_server = -1;
void (*g_log)(const char*) = nullptr;
std::atomic<bool> g_roms_dirty{false};
std::atomic<bool> g_paused{false};  // a game is running
std::atomic<bool> g_busy{false};    // rm_web_poll() is at work, perhaps on the card
const char PLAYING[] = "A game is running on the console. Quit it to use the web file manager.";
std::atomic<uint32_t> g_roms_at{0};
uint32_t g_retry_at = 0;

uint64_t now_us() {
	using namespace std::chrono;
	return (uint64_t)duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void logf(const char* fmt, ...) {
	if (!g_log) return;
	char line[200];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	g_log(line);
}

uint32_t now_ms() {
	using namespace std::chrono;
	return (uint32_t)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
void sleep_ms(uint32_t ms) {
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// ---- The page ----
const char PAGE[] = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Retro Metro files</title>
<style>
:root{--bg:#0d1117;--card:#161b22;--line:#30363d;--text:#e6edf3;--dim:#8b949e;--accent:#e5533d;--bad:#f85149}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--text);font:15px/1.4 system-ui,-apple-system,Segoe UI,sans-serif}
header{display:flex;align-items:center;gap:16px;padding:14px 20px;border-bottom:1px solid var(--line);flex-wrap:wrap}
h1{font-size:16px;letter-spacing:4px;font-weight:600;margin:0}
#space{color:var(--dim);font-size:13px;margin-left:auto}
main{max-width:960px;margin:0 auto;padding:16px}
#crumbs{display:flex;flex-wrap:wrap;gap:4px;align-items:center;margin-bottom:12px;font-size:15px}
#crumbs a{color:var(--text);text-decoration:none;padding:2px 6px;border-radius:6px}
#crumbs a:hover{background:var(--card)}
#crumbs span{color:var(--dim)}
.bar{display:flex;gap:8px;flex-wrap:wrap;margin-bottom:12px}
button,.btn{background:var(--card);color:var(--text);border:1px solid var(--line);border-radius:8px;padding:7px 12px;font:inherit;cursor:pointer}
button:hover,.btn:hover{border-color:var(--dim)}
.primary{background:var(--accent);border-color:var(--accent);color:#fff}
#drop{border:2px dashed var(--line);border-radius:12px;padding:6px}
#drop.over{border-color:var(--accent);background:#e5533d14}
table{width:100%;border-collapse:collapse}
td{padding:8px 10px;border-bottom:1px solid var(--line);vertical-align:middle}
tr:last-child td{border-bottom:0}
td.name{word-break:break-all}
td.name a{color:var(--text);text-decoration:none}
td.name a:hover{text-decoration:underline}
td.size,td.when{color:var(--dim);white-space:nowrap;font-size:13px;text-align:right}
td.act{white-space:nowrap;text-align:right}
td.act button{padding:3px 8px;font-size:13px}
.icon{display:inline-block;width:22px;color:var(--dim)}
#empty{color:var(--dim);padding:24px;text-align:center}
#jobs{margin-bottom:12px}
.job{background:var(--card);border:1px solid var(--line);border-radius:8px;padding:8px 12px;margin-bottom:6px;font-size:13px}
.job .track{height:4px;background:var(--line);border-radius:2px;margin-top:6px;overflow:hidden}
.job .fill{height:100%;background:var(--accent);width:0}
.job.bad{border-color:var(--bad);color:var(--bad)}
.note{color:var(--dim);font-size:13px;margin-top:12px}
@media (max-width:600px){td.when{display:none}}
</style></head><body>
<header><h1>RETRO METRO</h1><div id="space"></div></header>
<main>
<div id="crumbs"></div>
<div class="bar">
<label class="btn primary">Upload files<input id="pick" type="file" multiple hidden></label>
<button id="mkdir">New folder</button>
<button id="reload">Refresh</button>
</div>
<div id="jobs"></div>
<div id="drop"><table id="list"></table><div id="empty" hidden>This folder is empty. Drop files here to upload them.</div></div>
<p class="note">ROMs go in <b>/roms/&lt;system&gt;</b> (nes, snes, gb, gbc, gba, megadrive, mastersystem, pce, atari2600, zxspectrum, arcade...).
The console finds new games by itself a few seconds after an upload.</p>
</main>
<script>
let cwd = new URLSearchParams(location.hash.slice(1)).get('p') || '/';
const $ = s => document.querySelector(s);
const q = p => encodeURIComponent(p);
const join = (a, b) => (a.endsWith('/') ? a : a + '/') + b;
function size(n) {
  if (n < 1024) return n + ' B';
  const u = ['KB', 'MB', 'GB']; let i = -1;
  do { n /= 1024; i++; } while (n >= 1024 && i < 2);
  return n.toFixed(n < 10 ? 1 : 0) + ' ' + u[i];
}
function when(t) { return t ? new Date(t * 1000).toLocaleString([], {dateStyle: 'medium', timeStyle: 'short'}) : ''; }
async function call(method, url, body) {
  const r = await fetch(url, {method, body});
  if (!r.ok) throw new Error((await r.text()) || r.statusText);
  return r;
}
async function space() {
  try {
    const s = await (await call('GET', '/api/info')).json();
    if (s.total) $('#space').textContent = size(s.free) + ' free of ' + size(s.total);
  } catch (e) {}
}
function crumbs() {
  const c = $('#crumbs'); c.innerHTML = '';
  const parts = cwd.split('/').filter(Boolean);
  const add = (label, path) => {
    const a = document.createElement('a'); a.textContent = label; a.href = '#p=' + q(path); c.appendChild(a);
  };
  add('SD card', '/');
  let p = '';
  for (const part of parts) {
    const s = document.createElement('span'); s.textContent = '/'; c.appendChild(s);
    p += '/' + part; add(part, p);
  }
}
async function load() {
  crumbs();
  const t = $('#list'); t.innerHTML = '';
  let items;
  try { items = await (await call('GET', '/api/list?path=' + q(cwd))).json(); }
  catch (e) { t.innerHTML = '<tr><td>' + e.message + '</td></tr>'; return; }
  items.sort((a, b) => (b.dir - a.dir) || a.name.localeCompare(b.name, undefined, {numeric: true, sensitivity: 'base'}));
  $('#empty').hidden = items.length > 0;
  if (cwd !== '/') items.unshift({name: '..', dir: true, up: true});
  for (const it of items) {
    const tr = document.createElement('tr');
    const path = it.up ? cwd.replace(/\/[^/]+\/?$/, '') || '/' : join(cwd, it.name);
    const name = document.createElement('td'); name.className = 'name';
    const a = document.createElement('a');
    a.innerHTML = '<span class="icon">' + (it.dir ? '&#128193;' : '&#128196;') + '</span>';
    a.appendChild(document.createTextNode(it.up ? 'Up' : it.name));
    if (it.dir) a.href = '#p=' + q(path);
    else { a.href = '/api/file?path=' + q(path); a.download = it.name; }
    name.appendChild(a); tr.appendChild(name);
    const sz = document.createElement('td'); sz.className = 'size'; sz.textContent = it.dir ? '' : size(it.size); tr.appendChild(sz);
    const w = document.createElement('td'); w.className = 'when'; w.textContent = when(it.mtime); tr.appendChild(w);
    const act = document.createElement('td'); act.className = 'act';
    if (!it.up) {
      const rn = document.createElement('button'); rn.textContent = 'Rename';
      rn.onclick = async () => {
        const to = prompt('New name', it.name);
        if (!to || to === it.name) return;
        try { await call('POST', '/api/rename?path=' + q(path) + '&to=' + q(to)); } catch (e) { alert(e.message); }
        load();
      };
      const del = document.createElement('button'); del.textContent = 'Delete';
      del.onclick = async () => {
        if (!confirm('Delete ' + it.name + (it.dir ? ' (it must be empty)' : '') + '?')) return;
        try { await call('DELETE', '/api/file?path=' + q(path)); } catch (e) { alert(e.message); }
        load(); space();
      };
      act.append(rn, ' ', del);
    }
    tr.appendChild(act);
    t.appendChild(tr);
  }
}
function upload(files) {
  const list = [...files];
  const run = async () => {
    for (const f of list) {
      const job = document.createElement('div'); job.className = 'job';
      job.innerHTML = '<div></div><div class="track"><div class="fill"></div></div>';
      job.firstChild.textContent = f.name;
      $('#jobs').appendChild(job);
      const dest = join(cwd, f.name);
      const ok = await new Promise(res => {
        const x = new XMLHttpRequest();
        x.open('PUT', '/api/file?path=' + q(dest));
        const t0 = Date.now();
        x.upload.onprogress = e => {
          if (!e.lengthComputable) return;
          job.querySelector('.fill').style.width = (100 * e.loaded / e.total) + '%';
          const s = (Date.now() - t0) / 1000;
          job.firstChild.textContent = f.name + ' - ' + size(e.loaded) + ' of ' + size(e.total) + (s > 1 ? ', ' + size(e.loaded / s) + '/s' : '');
        };
        x.onload = () => res(x.status < 300 ? '' : (x.responseText || x.statusText));
        x.onerror = () => res('the connection dropped');
        x.send(f);
      });
      if (ok) { job.classList.add('bad'); job.firstChild.textContent = f.name + ': ' + ok; }
      else setTimeout(() => job.remove(), 1500);
    }
    load(); space();
  };
  run();
}
$('#pick').onchange = e => { upload(e.target.files); e.target.value = ''; };
$('#mkdir').onclick = async () => {
  const n = prompt('Folder name');
  if (!n) return;
  try { await call('POST', '/api/mkdir?path=' + q(join(cwd, n))); } catch (e) { alert(e.message); }
  load();
};
$('#reload').onclick = () => { load(); space(); };
const drop = $('#drop');
drop.ondragover = e => { e.preventDefault(); drop.classList.add('over'); };
drop.ondragleave = () => drop.classList.remove('over');
drop.ondrop = e => { e.preventDefault(); drop.classList.remove('over'); upload(e.dataTransfer.files); };
window.onhashchange = () => { cwd = new URLSearchParams(location.hash.slice(1)).get('p') || '/'; load(); };
load(); space();
</script></body></html>
)HTML";

// ---- Socket helpers ----

bool send_all(int sock, const void* data, size_t n) {
	return hal_net_write(sock, data, n) == (int)n;
}
bool send_str(int sock, const std::string& s) {
	return send_all(sock, s.data(), s.size());
}

const char* reason(int code) {
	switch (code) {
		case 200: return "OK";
		case 400: return "Bad Request";
		case 403: return "Forbidden";
		case 404: return "Not Found";
		case 405: return "Method Not Allowed";
		case 409: return "Conflict";
		case 411: return "Length Required";
		case 500: return "Internal Server Error";
		case 503: return "Service Unavailable";
	}
	return "Error";
}

bool send_head(int sock, int code, const char* type, uint64_t len, const std::string& extra = "") {
	char h[384];
	snprintf(h, sizeof(h),
	         "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %llu\r\nConnection: close\r\n"
	         "Cache-Control: no-store\r\n%s\r\n",
	         code, reason(code), type, (unsigned long long)len, extra.c_str());
	return send_str(sock, h);
}

void reply(int sock, int code, const std::string& body, const char* type = "text/plain; charset=utf-8") {
	if (send_head(sock, code, type, body.size())) send_str(sock, body);
}

// ---- Requests ----

struct Request {
	std::string method, path;
	std::vector<std::pair<std::string, std::string>> query;
	long long length = -1;
	std::string body;  // what came with the headers
};

std::string url_decode(const std::string& s) {
	std::string out;
	for (size_t i = 0; i < s.size(); i++) {
		char c = s[i];
		if (c == '+') out += ' ';
		else if (c == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) &&
		         isxdigit((unsigned char)s[i + 2])) {
			out += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
			i += 2;
		} else out += c;
	}
	return out;
}

std::string arg(const Request& r, const char* name) {
	for (auto& kv : r.query)
		if (kv.first == name) return kv.second;
	return "";
}

// Reads the request line and headers. False if it never came or is malformed.
bool read_request(int sock, Request* r) {
	std::string buf;
	char chunk[512];
	uint32_t last = now_ms();
	size_t end;
	while ((end = buf.find("\r\n\r\n")) == std::string::npos) {
		if (buf.size() > HEADER_MAX) return false;
		int n = hal_net_read(sock, chunk, sizeof(chunk));
		if (n < 0) return false;
		if (n == 0) {
			if (g_paused || now_ms() - last > 5000) return false;
			sleep_ms(2);
			continue;
		}
		buf.append(chunk, (size_t)n);
		last = now_ms();
	}
	r->body = buf.substr(end + 4);
	buf.resize(end);
	size_t eol = buf.find("\r\n");
	std::string line = buf.substr(0, eol);
	size_t a = line.find(' '), b = line.rfind(' ');
	if (a == std::string::npos || b <= a) return false;
	r->method = line.substr(0, a);
	std::string target = line.substr(a + 1, b - a - 1);
	size_t qm = target.find('?');
	r->path = target.substr(0, qm);
	if (qm != std::string::npos) {
		std::string qs = target.substr(qm + 1);
		size_t pos = 0;
		while (pos <= qs.size()) {
			size_t amp = qs.find('&', pos);
			std::string kv = qs.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
			size_t eq = kv.find('=');
			if (!kv.empty())
				r->query.push_back(
					{url_decode(kv.substr(0, eq)), eq == std::string::npos ? "" : url_decode(kv.substr(eq + 1))});
			if (amp == std::string::npos) break;
			pos = amp + 1;
		}
	}
	for (size_t p = eol; p != std::string::npos && p < buf.size();) {
		size_t s = p + 2, e = buf.find("\r\n", s);
		std::string h = buf.substr(s, e == std::string::npos ? std::string::npos : e - s);
		size_t colon = h.find(':');
		if (colon != std::string::npos) {
			std::string name = h.substr(0, colon);
			std::transform(name.begin(), name.end(), name.begin(), ::tolower);
			if (name == "content-length") r->length = atoll(h.c_str() + colon + 1);
		}
		p = e;
	}
	return true;
}

// ---- Paths ----

// Whether a folder or file name is one the Wi-Fi password is kept under. FAT
// ignores case and dots or spaces at the end, and also finds long names by their
// short form (WIFITX~1.PAR).
bool is_wifi_file(std::string name) {
	while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
	std::transform(name.begin(), name.end(), name.begin(), ::tolower);
	return name == "wifi.tmp" || name.compare(0, 8, "wifi.txt") == 0 || name.compare(0, 7, "wifitx~") == 0;
}

// A path from the browser, checked: absolute, no "..", no backslashes. The
// card's file for it in *full. False if it's not allowed.
bool card_path(const std::string& p, std::string* full) {
	if (p.empty() || p[0] != '/' || p.size() > 255 || p.find('\\') != std::string::npos) return false;
	for (unsigned char c : p)
		if (c < 0x20) return false;  // a NUL would end the name early
	size_t pos = 0;
	while (pos < p.size()) {
		size_t next = p.find('/', pos + 1);
		std::string part = p.substr(pos + 1, next == std::string::npos ? std::string::npos : next - pos - 1);
		if (part == "..") return false;
		// The Wi-Fi password stays on the card, whatever folder it is in.
		if (is_wifi_file(part)) return false;
		if (next == std::string::npos) break;
		pos = next;
	}
	std::string clean = p;
	while (clean.size() > 1 && clean.back() == '/') clean.pop_back();
	*full = g_root + (clean == "/" ? "" : clean);
	return true;
}

std::string json_escape(const std::string& s) {
	std::string o;
	for (unsigned char c : s) {
		if (c == '"' || c == '\\') {
			o += '\\';
			o += (char)c;
		} else if (c < 0x20) {
			char b[8];
			snprintf(b, sizeof(b), "\\u%04x", c);
			o += b;
		} else o += (char)c;
	}
	return o;
}

const char* mime(const std::string& name) {
	size_t dot = name.rfind('.');
	std::string ext = dot == std::string::npos ? "" : name.substr(dot + 1);
	std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
	if (ext == "png") return "image/png";
	if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
	if (ext == "txt" || ext == "cfg" || ext == "ini") return "text/plain; charset=utf-8";
	if (ext == "json") return "application/json";
	if (ext == "xml") return "text/xml";
	return "application/octet-stream";
}

// ---- Handlers ----

void list(int sock, const std::string& full) {
	DIR* d = opendir(full.empty() ? "/" : full.c_str());
	if (!d) return reply(sock, 404, "No such folder");
	std::string out = "[";
	bool first = true, cut = false;  // cut: a game started meanwhile, even if it has ended by now
	while (struct dirent* e = (cut = g_paused) ? nullptr : readdir(d)) {
		std::string name = e->d_name;
		if (name == "." || name == "..") continue;
		std::string p = full + "/" + name;
		struct stat st;
		bool dir = false;
		long long size = 0, mtime = 0;
		if (stat(p.c_str(), &st) == 0) {
			dir = S_ISDIR(st.st_mode);
			size = (long long)st.st_size;
			mtime = (long long)st.st_mtime;
		}
		char tail[96];
		snprintf(tail, sizeof(tail), "\",\"dir\":%s,\"size\":%lld,\"mtime\":%lld}", dir ? "true" : "false",
		         dir ? 0LL : size, mtime);
		out += first ? "{\"name\":\"" : ",{\"name\":\"";
		out += json_escape(name);
		out += tail;
		first = false;
	}
	closedir(d);
	if (cut) return reply(sock, 503, PLAYING);
	out += "]";
	reply(sock, 200, out, "application/json");
}

void download(int sock, const std::string& full) {
	struct stat st;
	if (stat(full.c_str(), &st) != 0 || S_ISDIR(st.st_mode)) return reply(sock, 404, "No such file");
	FILE* f = fopen(full.c_str(), "rb");
	if (!f) return reply(sock, 500, "Couldn't open it");
	std::string name = full.substr(full.rfind('/') + 1);
	std::string safe;
	for (char c : name) safe += (c == '"' || (unsigned char)c < 0x20) ? '_' : c;
	if (!send_head(sock, 200, mime(name), (uint64_t)st.st_size,
	               "Content-Disposition: attachment; filename=\"" + safe + "\"\r\n")) {
		fclose(f);
		return;
	}
	std::vector<char> buf(CARD_IO);
	size_t n;
	uint64_t t0 = now_us(), card = 0, net = 0, sent = 0;
	while (!g_paused) {
		uint64_t a = now_us();
		n = fread(buf.data(), 1, buf.size(), f);
		uint64_t b = now_us();
		card += b - a;
		if (!n) break;
		bool ok = send_all(sock, buf.data(), n);
		net += now_us() - b;
		if (!ok) break;
		sent += n;
	}
	fclose(f);
	uint64_t us = now_us() - t0;
	logf("web: sent %s, %llu bytes in %llu ms (%llu KB/s): network %llu ms, card %llu ms", name.c_str(),
	     (unsigned long long)sent, (unsigned long long)(us / 1000),
	     (unsigned long long)(us ? sent * 1000000 / us / 1024 : 0), (unsigned long long)(net / 1000),
	     (unsigned long long)(card / 1000));
}

void upload(int sock, const Request& r, const std::string& full) {
	if (r.length < 0) return reply(sock, 411, "Needs a Content-Length");
	struct stat st;
	if (stat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return reply(sock, 409, "A folder has that name");
	std::string part = full + ".part";
	FILE* f = fopen(part.c_str(), "wb");
	if (!f) return reply(sock, 500, "Couldn't create the file (does the folder exist?)");
	long long left = r.length;
	bool ok = true;
	if (!r.body.empty()) {
		size_t k = (size_t)std::min<long long>((long long)r.body.size(), left);
		ok = fwrite(r.body.data(), 1, k, f) == k;
		left -= (long long)k;
	}
	std::vector<char> buf(CARD_IO);
	size_t fill = 0;  // gathered for the card
	uint32_t last = now_ms();
	uint64_t t0 = now_us(), card = 0, net = 0, idle = 0;
	unsigned reads = 0, empty = 0;
	while (ok && left > 0) {
		if (g_paused) {
			ok = false;
			break;
		}
		uint64_t a = now_us();
		size_t room = std::min<size_t>(IO, buf.size() - fill);
		int n = hal_net_read(sock, buf.data() + fill, (size_t)std::min<long long>((long long)room, left));
		uint64_t b = now_us();
		net += b - a;
		if (n < 0) {
			ok = false;
			break;
		}
		if (n == 0) {
			empty++;
			if (now_ms() - last > IDLE_MS) {
				ok = false;
				break;
			}
			sleep_ms(1);
			idle += now_us() - b;
			continue;
		}
		reads++;
		last = now_ms();
		fill += (size_t)n;
		left -= n;
		if (fill == buf.size() || left == 0) {
			if (fwrite(buf.data(), 1, fill, f) != fill) {
				ok = false;
				break;
			}
			fill = 0;
		}
		card += now_us() - b;
	}
	{
		uint64_t us = now_us() - t0, got = (uint64_t)(r.length - left);
		logf(
			"web: got %s, %llu bytes in %llu ms (%llu KB/s): network %llu ms in %u reads (+%u empty, %llu ms waiting), "
			"card %llu ms",
			full.c_str() + g_root.size(), (unsigned long long)got, (unsigned long long)(us / 1000),
			(unsigned long long)(us ? got * 1000000 / us / 1024 : 0), (unsigned long long)(net / 1000), reads, empty,
			(unsigned long long)(idle / 1000), (unsigned long long)(card / 1000));
	}
	if (fclose(f) != 0 || g_paused) ok = false;
	if (!ok) {
		remove(part.c_str());
		if (g_paused) return reply(sock, 503, PLAYING);
		return reply(sock, 500,
		             left > 0 ? "The upload stopped part way" : "Couldn't write to the SD card (is it full?)");
	}
	remove(full.c_str());  // FAT won't rename over a file
	if (rename(part.c_str(), full.c_str()) != 0) {
		remove(part.c_str());
		return reply(sock, 500, "Couldn't finish the file");
	}
	reply(sock, 200, "ok");
}

// A change on the card: if it's under /roms, the game lists are out of date.
void touched(const std::string& path) {
	std::string lower = path;
	std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
	if (lower.compare(0, 6, "/roms/") != 0 && lower != "/roms") return;
	g_roms_at = now_ms();
	g_roms_dirty = true;
}

void handle(int sock, bool on) {
	Request r;
	if (!read_request(sock, &r)) return;
	if (g_paused) return reply(sock, 503, PLAYING);
	if (on && r.method != "GET" && r.path.compare(0, 5, "/api/") == 0) touched(arg(r, "path"));
	if (!on) return reply(sock, 503, "The web file manager is off. Turn it on in the console's Network settings.");
	if (r.path == "/" || r.path == "/index.html") {
		if (r.method != "GET") return reply(sock, 405, "GET only");
		if (send_head(sock, 200, "text/html; charset=utf-8", sizeof(PAGE) - 1)) send_all(sock, PAGE, sizeof(PAGE) - 1);
		return;
	}
	if (r.path == "/api/info") {
		uint64_t total = 0, free_bytes = 0;
		if (g_space) g_space(&total, &free_bytes);
		char j[96];
		snprintf(j, sizeof(j), "{\"total\":%llu,\"free\":%llu}", (unsigned long long)total,
		         (unsigned long long)free_bytes);
		return reply(sock, 200, j, "application/json");
	}
	std::string full;
	if (r.path.compare(0, 5, "/api/") == 0 && !card_path(arg(r, "path"), &full)) return reply(sock, 403, "Not allowed");
	if (r.path == "/api/list" && r.method == "GET") return list(sock, full);
	if (r.path == "/api/file") {
		if (r.method == "GET") return download(sock, full);
		if (r.method == "PUT") return upload(sock, r, full);
		if (r.method == "DELETE") {
			if (full == g_root) return reply(sock, 403, "Not allowed");
			struct stat st;
			if (stat(full.c_str(), &st) != 0) return reply(sock, 404, "No such file");
			int rc = S_ISDIR(st.st_mode) ? rmdir(full.c_str()) : remove(full.c_str());
			return rc == 0 ? reply(sock, 200, "ok")
			               : reply(sock, 409, S_ISDIR(st.st_mode) ? "The folder isn't empty" : "Couldn't delete it");
		}
		return reply(sock, 405, "Not allowed");
	}
	if (r.path == "/api/mkdir" && r.method == "POST")
		return mkdir(full.c_str(), 0775) == 0 ? reply(sock, 200, "ok")
		                                      : reply(sock, 409, "Couldn't make the folder (is the name taken?)");
	if (r.path == "/api/rename" && r.method == "POST") {
		std::string to = arg(r, "to");
		if (to.empty() || to.find('/') != std::string::npos || to == "." || to == ".." || full == g_root)
			return reply(sock, 400, "Not a name");
		std::string dir = arg(r, "path");
		while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
		dir = dir.substr(0, dir.rfind('/') + 1);
		std::string dest;
		if (!card_path(dir + to, &dest)) return reply(sock, 403, "Not allowed");
		struct stat st;
		if (stat(dest.c_str(), &st) == 0) return reply(sock, 409, "Something already has that name");
		return rename(full.c_str(), dest.c_str()) == 0 ? reply(sock, 200, "ok")
		                                               : reply(sock, 500, "Couldn't rename it");
	}
	reply(sock, 404, "Not found");
}

}  // namespace

void rm_web_begin(const char* root, bool (*card_space)(uint64_t*, uint64_t*)) {
	g_root = root ? root : "";
	while (!g_root.empty() && g_root.back() == '/') g_root.pop_back();
	g_space = card_space;
}

void rm_web_reset(void) {
	g_server = -1;
}
void rm_web_set_log(void (*log)(const char* line)) {
	g_log = log;
}

bool rm_web_roms_changed(uint32_t quiet_ms) {
	if (!g_roms_dirty || now_ms() - g_roms_at < quiet_ms) return false;
	g_roms_dirty = false;
	return true;
}

void rm_web_pause(bool paused) {
	g_paused = paused;
	// What has begun, such as deleting a file, ends before the game is loaded.
	// All that takes long looks at g_paused, so this is short.
	for (uint32_t since = now_ms(); paused && g_busy && now_ms() - since < 2000;) sleep_ms(2);
}

void rm_web_poll(bool on) {
	struct Busy {
		Busy() { g_busy = true; }
		~Busy() { g_busy = false; }
	} busy;  // before g_paused is looked at: rm_web_pause() sets that first
	if (g_paused) {
		if (g_server >= 0 && hal_net_unlisten(g_server)) g_server = -1;
		return;
	}
	if (g_server < 0) {
		if (!on || (int32_t)(now_ms() - g_retry_at) < 0) return;
		g_server = hal_net_listen(PORT);
		if (g_server < 0) {
			g_retry_at = now_ms() + 5000;
			return;
		}
	}
	int c = hal_net_accept(g_server);
	if (c < 0) return;
	handle(c, on);
	hal_net_close(c);
}
