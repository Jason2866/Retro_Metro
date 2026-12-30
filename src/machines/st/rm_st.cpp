// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

#include "machines/st/rm_st.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>
#include <vector>

#include "catalog/rm_systems.h"
#include "input/rm_keyboard.h"
#include "machines/st/st.h"
#include "machines/st/st_hard.h"
#include "rom/rm_rom_loader.h"
#include "settings/rm_settings.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

namespace {

const char TOS_SETTING[] = "game.st_tos", MODEL_SETTING[] = "game.st_model", MONITOR_SETTING[] = "game.st_monitor", DRIVE_B_SETTING[] = "game.st_drive_b",
           HARD_SETTING[] = "game.st_hard_disk", CONTROLLER_SETTING[] = "game.st_controller";
const size_t MAX_DISK = 4 * 1024 * 1024;
const size_t MAX_DISKS = 6;
const uint32_t RAM = 2048 * 1024;  // Oxyd is content with 2 MB, but not with 1

bool g_running, g_joystick, g_draw = true;
bool g_pinball;        // the controller is keys that pinball games use: "game.st_controller"
bool g_by_hand;        // the player has chosen: no more switching by itself
uint8_t g_disagree;    // frames that the program has wanted the other one
int g_notice;          // frames that the notice stays on the screen
char g_notice_text[12];
bool g_f11, g_print;   // held
uint32_t g_buttons, g_before;
int g_speed;
struct Disk {
	rm_rom_t file;
	st_disk_t disk;
	uint32_t crc;  // of the file as it is on the card: the game's disks only
};
std::vector<Disk> g_disks;
uint32_t g_in, g_in_b;  // the ones in drives A and B; g_in_b is NO_DISK if there is only one
const uint32_t NO_DISK = 0xffffffff;
Disk g_own;     // the player's disk, in drive B instead of the game's
int g_own_no;   // 1-9: "My disk 1.st" and so on; 0: none
// The USB mouse's: moved and not yet taken over, held, and pressed since then
std::atomic<int> g_usb_dx, g_usb_dy;
std::atomic<uint8_t> g_usb_held, g_usb_pressed;
std::atomic<bool> g_usb_forget;  // also what is in these two:
int g_usb_x, g_usb_y;  // moved and not yet told to the ST, in 1/8 of its pixels
int g_usb_speed = 2;   // 1/8 of its pixels for each step of the mouse ("input.mouse")
std::atomic<uint64_t> g_kbd;  // usages 0-5 and the modifiers, a byte each: one whole report
int g_layout;                 // the USB keyboard's ("input.keyboard")
uint8_t g_keys[16];           // held, a bit for each scancode
uint8_t g_tos_keys[2][128];   // the character of each scancode in this TOS, plain and with Shift; all 0: not known
bool g_tos_german;
struct Key {
	uint8_t usage, scancode;
	int8_t shift, alt;  // 1: with it, -1: without it, 0: as on the keyboard
} g_held[6];            // what each key of the USB keyboard stands for until it is let go
uint8_t g_select, g_escape;   // Select: 1 held, 2 used for a digit; frames that Escape stays down
// The TOS versions in <card>/bios, the preferred one first
struct Tos {
	std::string file, name;  // "tos104uk.img", "TOS 1.04 UK"
	int rank;
	bool st;  // whether it runs on an ST
	int ste;  // and on an STE: 0 no, else the lower, the better
};
std::vector<Tos> g_toses;
std::vector<const char*> g_tos_names;  // for the menu: "game.st_tos"
size_t g_tos;                          // the one that runs
bool g_mono;                           // the monitor: "game.st_monitor"
bool g_is_ste;                         // the computer: "game.st_model"
std::string g_disks_file;              // what is written to the disks ("" if nowhere)
bool g_only_tmp;                       // all that is left of it is the .tmp
std::string g_bios, g_choice_file;     // the folder; where the game's choice is kept ("" if nowhere)
uint16_t g_spt, g_sides;
rm_video_format_t g_format = {320, 200, 4, 3, 0, 0, 0, 0};

int be16(const uint8_t* p) {
	return p[0] << 8 | p[1];
}

// Unpacks an .msa image in place of the file: tracks, packed one by one if
// that makes them smaller (0xE5, the byte, how often). False: it isn't one, or
// `damaged`.
bool unpack_msa(rm_rom_t* d, bool* damaged) {
	*damaged = false;
	const uint8_t* p = d->data;
	if (d->size < 10 || be16(p) != 0x0e0f) return false;
	const int spt = be16(p + 2), sides = be16(p + 4) + 1, first = be16(p + 6), last = be16(p + 8);
	if (spt < 1 || spt > 40 || sides > 2 || last > 90 || first > last) return false;
	const size_t track = (size_t)spt * 512, size = track * sides * (last + 1);
	uint8_t* out = (uint8_t*)calloc(1, size);
	if (!out) return false;
	size_t at = 10;
	bool whole = true;
	for (size_t to = track * sides * first; to < size; to += track) {
		whole = at + 2 <= d->size;
		if (!whole) break;
		const size_t n = be16(p + at);
		at += 2;
		whole = at + n <= d->size;
		if (!whole) break;
		if (n == track) {
			memcpy(out + to, p + at, n);
		} else {
			size_t o = 0;
			for (size_t i = at; i < at + n && o < track;) {
				if (p[i] == 0xe5 && i + 4 <= at + n) {
					for (int k = be16(p + i + 2); k > 0 && o < track; k--) out[to + o++] = p[i + 1];
					i += 4;
				} else {
					out[to + o++] = p[i++];
				}
			}
			whole = o == track;
			if (!whole) break;
		}
		at += n;
	}
	if (!whole) {
		free(out);
		*damaged = true;
		return false;
	}
	rm_rom_t unpacked = *d;
	unpacked.data = out;
	unpacked.size = size;
	rm_rom_free(d);
	*d = unpacked;
	g_spt = (uint16_t)spt;
	g_sides = (uint16_t)sides;
	return true;
}

// Some images lack the end of the last sector: fills it up.
bool whole_sectors(rm_rom_t* d) {
	const size_t size = (d->size + 511) / 512 * 512;
	if (size == d->size) return true;
	uint8_t* p = (uint8_t*)malloc(size);
	if (!p) return false;
	memcpy(p, d->data, d->size);
	memset(p + d->size, 0, size - d->size);
	rm_rom_t whole = *d;
	whole.data = p;
	whole.size = size;
	rm_rom_free(d);
	*d = whole;
	return true;
}

// Sectors and sides of an .st image: from its boot sector, if that fits the
// size of the file, else from the size.
bool geometry(const rm_rom_t& d) {
	if (d.size < 512) return false;
	const uint8_t* p = d.data;
	const size_t sectors = d.size / 512;
	g_spt = p[0x18] | p[0x19] << 8;
	g_sides = p[0x1a] | p[0x1b] << 8;
	if (g_spt >= 8 && g_spt <= 36 && (g_sides == 1 || g_sides == 2) && sectors % (g_spt * g_sides) == 0) return true;
	if (g_spt >= 9 && g_spt <= 12 && (g_sides == 1 || g_sides == 2)) {  // the last sectors are missing
		const size_t tracks = (sectors + g_spt * g_sides - 1) / (g_spt * g_sides);
		if (tracks >= 78 && tracks <= 86) return true;
	}
	for (int sides = sectors > 1000 ? 2 : 1; sides > 0; sides--)
		for (int spt : {9, 10, 11, 12, 18}) {
			if (sectors % (spt * sides)) continue;
			const size_t tracks = sectors / (spt * sides);
			if (tracks < 78 || tracks > 86) continue;
			g_spt = (uint16_t)spt;
			g_sides = (uint16_t)sides;
			return true;
		}
	return false;
}

// Takes over the file. NULL, or what is wrong with it
const char* open_disk(rm_rom_t* file, Disk* into) {
	Disk d = {};
	const char* ext = strrchr(file->name, '.');
	g_spt = g_sides = 0;
	const bool stx = ext && !strcasecmp(ext, ".stx");
	const char* wrong = nullptr;
	bool damaged = false;
	if (!stx && !unpack_msa(file, &damaged) && (damaged || !whole_sectors(file) || !geometry(*file))) {
		wrong = damaged ? "Damaged disk image" : "Not a disk image this can read";
	} else {
		d.disk.data = file->data;
		d.disk.size = file->size;
		d.disk.spt = g_spt;
		d.disk.sides = g_sides;
		if (!st_disk_open(&d.disk)) wrong = "Damaged disk image, or out of memory";
	}
	if (wrong) {
		rm_rom_free(file);
		return wrong;
	}
	d.file = *file;
	*into = d;
	return nullptr;
}

const char* add_disk(rm_rom_t* file) {
	Disk d;
	const char* wrong = open_disk(file, &d);
	if (!wrong) g_disks.push_back(d);
	return wrong;
}

void close_disk(Disk* d) {
	st_disk_close(&d->disk);
	rm_rom_free(&d->file);
}

const size_t EMPTY_DISK = 80 * 2 * 9 * 512;

// An empty disk as TOS formats them, 720 KB, that PCs can read as well.
// TOS takes disks with the same serial number for the same disk.
uint8_t* empty_disk(uint32_t serial) {
	uint8_t* p = (uint8_t*)calloc(1, EMPTY_DISK);
	if (!p) return nullptr;
	static const uint8_t BOOT[] = {0xeb, 0x3c, 0x90, 'R', 'e', 't', 'r', 'o', 0, 0, 0,  // three bytes of serial number
	                               0, 2, 2, 1, 0, 2, 112, 0, 0xa0, 5, 0xf9, 3, 0, 9, 0, 2, 0};
	memcpy(p, BOOT, sizeof(BOOT));
	for (int i = 0; i < 3; i++) p[8 + i] = (uint8_t)(serial >> (8 * i));
	for (int fat = 0; fat < 2; fat++) {
		uint8_t* const f = p + (1 + fat * 3) * 512;
		f[0] = 0xf9;
		f[1] = f[2] = 0xff;
	}
	return p;
}

// All disks of a game: the ones in its zip, in the order of their names
const char* load_disks(const char* path) {
	if (rm_is_basic(path)) {  // no game: TOS looks for a disk for long if there is none
		rm_rom_t f = {};
		f.data = empty_disk(1);  // always the same one, as what is written to it is kept like a game's
		f.size = EMPTY_DISK;
		snprintf(f.name, sizeof(f.name), "Empty disk.st");
		return f.data ? add_disk(&f) : "Out of memory";
	}
	const rm_system_info_t* sys = rm_system_by_id("atarist");
	std::vector<std::string> names;
	const char* dot = strrchr(path, '.');
	if (dot && !strcasecmp(dot, ".zip"))
		rm_rom_list_zip_paths(path, [](const char* m, void* v) {
			const char* e = strrchr(m, '.');
			if (e && (!strcasecmp(e, ".st") || !strcasecmp(e, ".msa") || !strcasecmp(e, ".stx")))
				((std::vector<std::string>*)v)->push_back(m);
		}, &names);
	std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
		const int c = strcmp(strrchr(a.c_str(), '/'), strrchr(b.c_str(), '/'));
		return c ? c < 0 : a < b;  // the same name in several folders: in the order of those
	});
	rm_rom_t f;
	if (names.empty()) {
		const rm_rom_status_t st = rm_rom_load(path, sys, MAX_DISK, &f);
		return st == RM_ROM_OK ? add_disk(&f) : rm_rom_status_str(st);
	}
	for (const std::string& n : names) {
		if (g_disks.size() >= MAX_DISKS) break;
		const rm_rom_status_t st = rm_rom_load_member(path, n.c_str(), MAX_DISK, &f);
		const char* wrong = st == RM_ROM_OK ? add_disk(&f) : rm_rom_status_str(st);
		if (wrong) return wrong;
	}
	return nullptr;
}

bool save_disks();
bool save_own();

void stop() {
	if (g_running) save_disks();
	save_own();
	if (g_own_no) close_disk(&g_own);
	g_own_no = 0;
	st_hard_close();
	st_stop();
	for (Disk& d : g_disks) close_disk(&d);
	g_disks.clear();
	g_running = false;
}

// Something that nothing else on the screen shows, for two seconds: draw_notice()
void notice(const char* text) {
	snprintf(g_notice_text, sizeof(g_notice_text), "%s", text);
	g_notice = g_mono ? 142 : 100;
}

// ---- What is written to the disks --------------------------------------------------------
//
// The images on the card stay as they are. The parts of them that the ST has
// changed are kept in the game's .sav file and put in again at the next start:
//   "RMSTDSK1", the number of disks, and for each of them which one it is, its
//   size, the original's CRC-32 and the number of parts; for each part its
//   number and its bytes. All numbers have 32 bits.

const char DISKS_MAGIC[8] = {'R', 'M', 'S', 'T', 'D', 'S', 'K', '1'};
const size_t PART = ST_DISK_PART;

bool part_changed(const st_disk_t& d, uint32_t i) {
	return d.parts[i / 8] >> i % 8 & 1;
}

size_t part_size(size_t size, uint32_t i) {
	return std::min<size_t>(PART, size - i * PART);
}

// It takes the game's time, so it is logged how much
struct Timer {
	std::chrono::steady_clock::time_point from = std::chrono::steady_clock::now();
	void log(const char* what, unsigned parts) const {
		const auto t = std::chrono::steady_clock::now() - from;
		printf("st: kept %u KB of %s in %d ms\n", (unsigned)(parts * PART / 1024), what,
		       (int)std::chrono::duration_cast<std::chrono::milliseconds>(t).count());
	}
};

bool use_tmp() {
	remove(g_disks_file.c_str());  // FAT's rename won't overwrite
	g_only_tmp = rename((g_disks_file + ".tmp").c_str(), g_disks_file.c_str()) != 0;
	return !g_only_tmp;
}

// Only what the ST writes counts as a change. Loading a state also changes the
// disks, but as long as nothing is written after that, the file stays.
bool save_disks() {
	bool changed = false;
	uint32_t count = 0;
	for (const Disk& d : g_disks) {
		changed |= d.disk.changed;
		count += d.disk.written;
	}
	if (!changed || g_disks_file.empty()) return false;
	const Timer timer;
	unsigned kept = 0;
	const std::string tmp = g_disks_file + ".tmp";
	if (g_only_tmp && !use_tmp()) return false;  // it would be overwritten
	for (size_t i = 1; (i = tmp.find('/', i)) != std::string::npos; i++) mkdir(tmp.substr(0, i).c_str(), 0755);
	FILE* f = fopen(tmp.c_str(), "wb");
	if (!f) return false;
	bool ok = fwrite(DISKS_MAGIC, 1, 8, f) == 8 && fwrite(&count, 4, 1, f) == 1;
	for (uint32_t i = 0; ok && i < g_disks.size(); i++) {
		const st_disk_t& d = g_disks[i].disk;
		if (!d.written) continue;
		std::vector<uint32_t> parts;
		for (uint32_t k = 0; k * PART < d.size; k++)
			if (part_changed(d, k)) parts.push_back(k);
		kept += parts.size();
		const uint32_t head[4] = {i, (uint32_t)d.size, g_disks[i].crc, (uint32_t)parts.size()};
		ok = fwrite(head, sizeof(head), 1, f) == 1;
		for (uint32_t k : parts) {
			const size_t n = part_size(d.size, k);
			ok = ok && fwrite(&k, 4, 1, f) == 1 && fwrite(d.data + k * PART, 1, n, f) == n;
		}
	}
	ok = fclose(f) == 0 && ok;
	if (ok) {
		ok = use_tmp();
	} else {
		remove(tmp.c_str());
	}
	if (!ok) {
		printf("st: couldn't write %s\n", g_disks_file.c_str());
		return false;  // again next time
	}
	for (Disk& d : g_disks) d.disk.changed = false;
	timer.log("the game's disks", kept);
	return true;
}

// Reads the file, or only looks whether it is whole. A disk whose image isn't
// the one that was written to any more is left alone.
bool read_disks_file(FILE* f, bool apply) {
	char magic[8];
	uint32_t count = 0, head[4], k;
	uint8_t part[PART];
	rewind(f);
	if (fread(magic, 1, 8, f) != 8 || memcmp(magic, DISKS_MAGIC, 8) || fread(&count, 4, 1, f) != 1) return false;
	for (; count; count--) {
		if (fread(head, sizeof(head), 1, f) != 1) return false;
		const size_t size = head[1];
		st_disk_t* d = head[0] < g_disks.size() ? &g_disks[head[0]].disk : nullptr;
		if (d && (d->size != size || (apply && g_disks[head[0]].crc != head[2]))) d = nullptr;
		if (apply && d) st_disk_write(d);
		if (apply && !d) printf("st: disk %u has changed on the card, what was written to it isn't used\n", (unsigned)head[0] + 1);
		for (uint32_t i = 0; i < head[3]; i++) {
			if (fread(&k, 4, 1, f) != 1 || k >= (size + PART - 1) / PART) return false;
			const size_t n = part_size(size, k);
			if (fread(part, 1, n, f) != n) return false;
			if (apply && d) {
				memcpy(d->data + k * PART, part, n);
				d->parts[k / 8] |= 1 << k % 8;
			}
		}
	}
	return fgetc(f) == EOF;
}

// False: the card can't be read. The game must not start then: its next save
// would replace the file by what little was read.
bool load_disks_file() {
	for (Disk& d : g_disks) d.crc = rm_crc32(0, d.disk.data, d.disk.size);  // now: it takes too long in a game
	g_only_tmp = false;
	// The .tmp is left if the power went off between the two steps of saving
	for (const std::string& name : {g_disks_file, g_disks_file + ".tmp"}) {
		if (g_disks_file.empty()) continue;
		FILE* f = fopen(name.c_str(), "rb");
		if (!f && errno == ENOENT) continue;
		if (!f) {  // it may well be there
			printf("st: couldn't open %s\n", name.c_str());
			return false;
		}
		const bool whole = read_disks_file(f, false), ok = whole && read_disks_file(f, true);
		const bool unread = ferror(f) || (whole && !ok);
		fclose(f);
		if (unread) {
			printf("st: couldn't read %s\n", name.c_str());
			return false;
		}
		if (ok) {
			if (name != g_disks_file) use_tmp();
			return true;
		}
		printf("st: %s is damaged\n", name.c_str());
	}
	return true;
}

// ---- The player's disks -----------------------------------------------------------------
//
// Plain images in the folder of the ST's saves, the same ones for every game
// and program. What the ST writes goes into the file itself. Save states leave
// them out: loading one must not take back what was saved to such a disk.

std::string own_path(int no) {
	const size_t at = g_disks_file.rfind('/');
	if (at == std::string::npos) return "";
	return g_disks_file.substr(0, at + 1) + "My disk " + std::to_string(no) + ".st";
}

bool save_own() {
	if (!g_own_no || !g_own.disk.changed) return false;
	st_disk_t& d = g_own.disk;
	FILE* f = fopen(own_path(g_own_no).c_str(), "r+b");
	if (!f) return false;
	const Timer timer;
	unsigned kept = 0;
	bool ok = true;
	for (uint32_t k = 0; ok && k * PART < d.size; k++) {
		if (!part_changed(d, k)) continue;
		const size_t at = k * PART, n = part_size(d.size, k);
		ok = !fseek(f, (long)at, SEEK_SET) && fwrite(d.data + at, 1, n, f) == n;
		kept++;
	}
	ok = fclose(f) == 0 && ok;
	if (!ok) return printf("st: couldn't write My disk %d\n", g_own_no), false;  // again next time
	memset(d.parts, 0, d.size / PART / 8 + 1);
	d.changed = false;
	timer.log("the player's disk", kept);
	return true;
}

bool create_own(int no) {
	uint8_t* p = empty_disk((uint32_t)time(nullptr) * 10 + (uint32_t)no);
	if (!p) return false;
	const std::string path = own_path(no);
	for (size_t i = 1; (i = path.find('/', i)) != std::string::npos; i++) mkdir(path.substr(0, i).c_str(), 0755);
	FILE* f = fopen(path.c_str(), "wb");
	bool ok = f && fwrite(p, 1, EMPTY_DISK, f) == EMPTY_DISK;
	if (f) ok = fclose(f) == 0 && ok;
	if (f && !ok) remove(path.c_str());
	free(p);
	return ok;
}

// Takes the player's disk out of drive B and puts another one in. 0: none.
// The caller tells the ST.
void own_disk(int no) {
	save_own();
	if (g_own_no && g_own.disk.changed) {  // that didn't work: what was written is only here
		rm_settings_set(DRIVE_B_SETTING, g_own_no);
		notice("SAVE FAILED");
		return;
	}
	if (g_own_no) close_disk(&g_own);
	g_own_no = 0;
	struct stat st;
	if (no && !own_path(no).empty()) {
		const std::string path = own_path(no);
		rm_rom_t f = {};
		const char* wrong = "no room for it on the card";
		// Only one that surely isn't there is made: it would replace the old one
		if (!stat(path.c_str(), &st) || (errno == ENOENT && create_own(no) && !stat(path.c_str(), &st))) {
			const rm_rom_status_t s = rm_rom_load(path.c_str(), nullptr, MAX_DISK, &f);
			wrong = s == RM_ROM_OK ? open_disk(&f, &g_own) : rm_rom_status_str(s);
			if (!wrong && g_own.file.size != (size_t)st.st_size) {  // was unpacked: it can't be written in place
				close_disk(&g_own);
				wrong = "not a plain image";
			}
		}
		if (wrong) printf("st: %s: %s\n", path.c_str(), wrong);
		else g_own_no = no;
		if (!wrong) g_own.disk.written = true;  // no copy of how it was: states don't have it
	}
	rm_settings_set(DRIVE_B_SETTING, g_own_no);
}

// ---- The hard disk ---------------------------------------------------------------------
//
// One file beside the player's disks, for every program that has it switched
// on. The ST has to start again to see it.

// Its file, beside this one
std::string hard_path(const std::string& save) {
	return save.substr(0, save.rfind('/') + 1) + "Hard disk.img";
}

void hard_disk(bool on) {
	const size_t at = g_disks_file.rfind('/');
	if (!on) {
		st_hard_close();
	} else if (!st_hard_on() && at != std::string::npos) {
		const std::string path = hard_path(g_disks_file);
		for (size_t i = 1; (i = path.find('/', i)) != std::string::npos; i++) mkdir(path.substr(0, i).c_str(), 0755);
		if (const char* wrong = st_hard_open(path.c_str())) printf("st: %s: %s\n", path.c_str(), wrong);
	}
	rm_settings_set(HARD_SETTING, st_hard_on());
}

// ---- Drives ----------------------------------------------------------------------------

// The disk for drive B while a disk is in A: the next one, or none
uint32_t other_disk(uint32_t in) {
	return g_disks.size() > 1 ? (in + 1) % (uint32_t)g_disks.size() : NO_DISK;
}

st_disk_t* disk_b() {
	if (g_own_no) return &g_own.disk;
	return g_in_b == NO_DISK ? nullptr : &g_disks[g_in_b].disk;
}

// Puts the next disk into drive A. If that is in B, they change places.
void next_disk() {
	const uint32_t before = g_in;
	g_in = (g_in + 1) % (uint32_t)g_disks.size();
	st_insert(0, &g_disks[g_in].disk);
	if (g_in == g_in_b) {
		g_in_b = before;
		if (!g_own_no) st_insert(1, disk_b());
	}
	char text[12];
	snprintf(text, sizeof(text), "DISK %u", (unsigned)(g_in + 1) % 10);
	notice(text);
	printf("st: disk %u of %u, %s\n", (unsigned)g_in + 1, (unsigned)g_disks.size(), g_disks[g_in].file.name);
}

// ---- TOS versions ----------------------------------------------------------------------

const char* const COUNTRIES[] = {"US",      "German",  "French", "UK",     "Spanish", "Italian",      "Swedish",     "Swiss French",
                                 "Swiss German", "Turkish", "Finnish", "Norwegian", "Danish", "Saudi", "Dutch", "Czech", "Hungarian"};

// Names a file from its header. False: it isn't a TOS for this computer.
bool identify(const std::string& path, Tos* t) {
	uint8_t h[RM_TOS_HEADER];
	if (!rm_read_tos_header(path.c_str(), h)) return false;
	const int version = be16(h + 2);
	const size_t country = be16(h + 0x1c) >> 1;
	const bool emutos = !memcmp(h + 0x2c, "ETOS", 4);
	// These look for hardware that an ST doesn't have, and stop.
	const char* other = emutos ? "" : version == 0x106 || version == 0x162 ? " (STE only)" : version >= 0x300 ? " (not for the ST)" : "";
	char name[80];
	int n = emutos ? snprintf(name, sizeof(name), "EmuTOS")
	               : snprintf(name, sizeof(name), "TOS %x.%02x", version >> 8, version & 0xff);
	snprintf(name + n, sizeof(name) - n, " %s%s",
	         country < sizeof(COUNTRIES) / sizeof(COUNTRIES[0]) ? COUNTRIES[country] : "international", other);
	t->name = name;
	// 2.06 tests the memory for more than a minute, unless a key is pressed
	t->ste = !rm_tos_for_ste(h) ? 0 : emutos ? 4 : version == 0x162 ? 1 : version == 0x106 ? 3 : 2;
	t->st = !*other;
	t->rank = *other ? 900 : emutos ? 600 : version == 0x104 ? 0 : version == 0x102 ? 100 : version < 0x200 ? 200 : 300;
	t->rank += country == 3 ? 0 : country == 0 ? 1 : 2 + (int)country;  // UK, US, the others
	return true;
}

void find_toses() {
	g_toses.clear();
	if (DIR* d = opendir(g_bios.c_str())) {
		while (const dirent* e = readdir(d)) {
			Tos t;
			if (e->d_name[0] == '.' || !identify(g_bios + e->d_name, &t)) continue;
			t.file = e->d_name;
			g_toses.push_back(t);
		}
		closedir(d);
	}
	std::sort(g_toses.begin(), g_toses.end(),
	          [](const Tos& a, const Tos& b) { return a.rank != b.rank ? a.rank < b.rank : a.file < b.file; });
	for (size_t i = 1; i < g_toses.size(); i++) {  // the same one twice: tell them apart
		size_t first = i;
		while (first && g_toses[first - 1].rank == g_toses[i].rank) first--;
		for (size_t k = first; k < i; k++)
			if (g_toses[k].name == g_toses[i].name) {
				g_toses[i].name += ", " + g_toses[i].file;
				break;
			}
	}
	g_tos_names.clear();
	for (const Tos& t : g_toses) g_tos_names.push_back(t.name.c_str());
	if (g_toses.empty()) g_tos_names.push_back("None");
	g_tos_names.push_back(nullptr);
	rm_settings_set_choices(TOS_SETTING, g_tos_names.data());
}

extern rm_machine_t g_machine;

void monitor_is(bool mono) {
	g_mono = mono;
	g_machine.fps = mono ? MONO_FPS : ST_FPS;  // the game loop reads it after a start and after the menu
	rm_settings_set(MONITOR_SETTING, mono);
}

void model_is(bool ste) {
	g_is_ste = ste;
	rm_settings_set(MODEL_SETTING, ste);
}

// The TOS for the ST or the STE when the one that runs isn't made for it. It is
// only a proposal: the player can choose any other one after that.
size_t tos_for(bool ste) {
	if (ste ? g_toses[g_tos].ste : g_toses[g_tos].st) return g_tos;
	size_t best = g_toses.size();
	for (size_t i = 0; i < g_toses.size(); i++) {  // the best ones for the ST come first
		if (!(ste ? g_toses[i].ste != 0 : g_toses[i].st)) continue;
		if (best == g_toses.size() || (ste && g_toses[i].ste < g_toses[best].ste)) best = i;
	}
	return best < g_toses.size() ? best : g_tos;
}

std::string read_line(FILE* f) {
	std::string s;
	for (int c; (c = fgetc(f)) != EOF && c != '\n';)
		if (c != '\r') s += (char)c;
	return s;
}

// The player's choices for this game: the TOS by name, since a file may be
// renamed, else the first; then the monitor, the player's disk in drive B,
// the hard disk, the STE and the pinball keys, a line each.
size_t read_choices(int* own, bool* hard) {
	std::string name;
	bool mono = false, ste = false;
	g_pinball = false;
	if (FILE* f = g_choice_file.empty() ? nullptr : fopen(g_choice_file.c_str(), "r")) {
		name = read_line(f);
		mono = read_line(f) == "monochrome";
		for (std::string s; !(s = read_line(f)).empty();) {
			if (s == "hard disk") *hard = true;
			else if (s == "STE") ste = true;
			else if (s == "pinball keys") g_pinball = true;
			else sscanf(s.c_str(), "My disk %d", own);
		}
		fclose(f);
	}
	monitor_is(mono);
	model_is(ste);
	rm_settings_set(CONTROLLER_SETTING, g_pinball);
	for (size_t i = 0; i < g_toses.size(); i++)
		if (g_toses[i].name == name) return i;
	return 0;
}

void keep_choices() {
	if (g_choice_file.empty()) return;
	for (size_t i = 1; (i = g_choice_file.find('/', i)) != std::string::npos; i++)
		mkdir(g_choice_file.substr(0, i).c_str(), 0755);
	if (FILE* f = fopen(g_choice_file.c_str(), "w")) {
		fprintf(f, "%s\n%s\n", g_toses[g_tos].name.c_str(), g_mono ? "monochrome" : "color");
		if (g_own_no) fprintf(f, "My disk %d\n", g_own_no);
		if (st_hard_on()) fprintf(f, "hard disk\n");
		if (g_is_ste) fprintf(f, "STE\n");
		if (g_pinball) fprintf(f, "pinball keys\n");
		fclose(f);
	}
}

// Which key types what depends on the TOS's country. Its tables are in the ROM:
// 128 characters each for plain keys, with Shift and with Caps Lock.
void read_key_tables(const rm_rom_t& tos) {
	memset(g_tos_keys, 0, sizeof(g_tos_keys));
	g_tos_german = tos.size > 0x1e && be16(tos.data + 0x1c) >> 1 == 1;
	const auto table = [](const uint8_t* t) {
		return !t[0] && t[0x01] == 0x1b && t[0x0e] == '\b' && t[0x0f] == '\t' && t[0x1c] == '\r' && t[0x39] == ' ';
	};
	for (size_t i = 0; i + 3 * 128 <= tos.size; i++) {
		const uint8_t* const t = tos.data + i;
		if (!table(t) || !table(t + 128) || !table(t + 256)) continue;
		memcpy(g_tos_keys, t, sizeof(g_tos_keys));
		return;
	}
}

bool read_tos(size_t i, rm_rom_t* tos) {
	return i < g_toses.size() && rm_rom_load((g_bios + g_toses[i].file).c_str(), nullptr, 1024 * 1024, tos) == RM_ROM_OK;
}

void restart_controls() {
	g_joystick = g_by_hand = false;
	g_usb_x = g_usb_y = g_usb_dx = g_usb_dy = 0;
	g_usb_held = g_usb_pressed = 0;
	g_disagree = 0;
	g_notice = 0;
	memset(g_keys, 0, sizeof(g_keys));  // the computer has forgotten them, too
}

// After the menu: starts the computer again if another TOS, computer or monitor was chosen
// there, or the hard disk switched.
void configure(const char*) {
	g_layout = rm_settings_get("input.keyboard");
	memset(g_held, 0, sizeof(g_held));
	static const int SPEEDS[] = {1, 2, 4};
	g_usb_speed = SPEEDS[rm_settings_get("input.mouse")];
	if (!g_running) return;
	g_select = g_escape = 0;  // Select opened the menu that was just closed: not Escape
	size_t want = (size_t)rm_settings_get(TOS_SETTING);
	const bool ste = rm_settings_get(MODEL_SETTING) != 0;
	const bool mono = rm_settings_get(MONITOR_SETTING) != 0;
	const int own = rm_settings_get(DRIVE_B_SETTING);
	bool changed = false;
	if (own != g_own_no) {
		own_disk(own);
		st_insert(1, disk_b());
		keep_choices();
	}
	const bool pinball = rm_settings_get(CONTROLLER_SETTING) != 0;
	if (pinball != g_pinball) {
		g_pinball = pinball;
		keep_choices();
	}
	const bool hard = rm_settings_get(HARD_SETTING) != 0;
	if (hard != st_hard_on()) {
		hard_disk(hard);
		if (hard == st_hard_on()) {
			st_reset();
			changed = true;
		}
	}
	if (ste != g_is_ste) {
		if (want == g_tos) want = tos_for(ste);
		st_set_model(ste);
		model_is(ste);
		changed = true;
	}
	if (want != g_tos) {
		rm_rom_t tos = {};
		if (read_tos(want, &tos) && st_change_tos(tos.data, tos.size)) {
			read_key_tables(tos);
			g_tos = want;
			changed = true;
		}
		rm_rom_free(&tos);
		rm_settings_set(TOS_SETTING, (int)g_tos);
	}
	if (mono != g_mono) {
		st_set_monitor(mono);
		monitor_is(mono);
		changed = true;
	}
	if (!changed) return;
	restart_controls();
	keep_choices();
}

bool start_file(const char* path, uint32_t rate, const char* save, char* err, size_t cap) {
	if (g_running) stop();
	if (const char* wrong = load_disks(path)) {
		snprintf(err, cap, "%s", wrong);
		stop();
		return false;
	}

	const std::string p = path;
	const size_t at = p.rfind("/roms/");
	g_bios = (at == std::string::npos ? std::string("/sdcard") : p.substr(0, at)) + "/bios/";
	g_choice_file = save ? save : "";
	if (save) g_choice_file = g_choice_file.substr(0, g_choice_file.rfind('.')) + ".tos";
	find_toses();
	rm_rom_t tos = {};
	int own = 0;
	bool hard = false;
	struct stat there;
	// The computer by itself has the hard disk at once, if the player has one
	if (rm_is_basic(path) && save && stat(g_choice_file.c_str(), &there)) hard = !stat(hard_path(save).c_str(), &there);
	g_tos = read_choices(&own, &hard);
	if (rm_is_basic(path)) {
		const char* const entry = path + p.rfind('/') + 1;
		if (strcmp(entry, RM_ST_STE)) {
			monitor_is(!strcmp(entry, RM_ST_MONO));
		} else {
			model_is(true);
			if (!g_toses.empty()) g_tos = tos_for(true);
		}
	}
	if (!read_tos(g_tos, &tos)) read_tos(g_tos = 0, &tos);
	if (!tos.data) {
		snprintf(err, cap, "Needs the Atari's TOS on the card, in /bios: TOS 1.04 UK, or EmuTOS (etos192uk.img)");
		stop();
		return false;
	}
	rm_settings_set(TOS_SETTING, (int)g_tos);
	const st_config_t c = {tos.data, tos.size, RAM, rate, g_mono, g_is_ste};
	const bool ok = st_start(&c);
	read_key_tables(tos);
	rm_rom_free(&tos);
	if (!ok) {
		snprintf(err, cap, "/bios/%s is not a TOS for the ST, or out of memory", g_toses[g_tos].file.c_str());
		stop();
		return false;
	}
	g_disks_file = save ? save : "";
	if (!load_disks_file()) {
		snprintf(err, cap, "What was saved to this game's disks can't be read from the card");
		stop();
		return false;
	}
	hard_disk(hard);  // before the ST has run
	own_disk(own > 0 && own < 10 ? own : 0);
	st_insert(0, &g_disks[g_in = 0].disk);
	g_in_b = other_disk(g_in);
	st_insert(1, disk_b());
	g_buttons = g_before = 0;
	g_select = g_escape = 0;
	g_speed = 0;
	g_f11 = g_print = false;
	restart_controls();
	g_draw = true;
	g_running = true;
	return true;
}

// ---- Keys -----------------------------------------------------------------------------

void hold(uint8_t* want, uint8_t scancode) {
	want[scancode >> 3] |= 1 << (scancode & 7);
}

// What is printed on a key, in the ST's character set: 0 if nothing is, or
// for keys that aren't in the main block
uint8_t printed(uint8_t u, uint8_t modifiers) {
	if (g_layout && !(modifiers & (g_layout == 2 ? 0x44 : 0x40))) {  // German: what ASCII doesn't have
		const bool shift = modifiers & 0x22;
		switch (u) {
			case 0x2f: return shift ? 0x9a : 0x81;  // U umlaut
			case 0x33: return shift ? 0x99 : 0x94;  // O umlaut
			case 0x34: return shift ? 0x8e : 0x84;  // A umlaut
			case 0x2d: if (!shift) return 0x9e; break;  // sharp s
			case 0x20: if (shift) return 0xdd; break;   // paragraph
			case 0x35: if (shift) return 0xf8; break;   // degree
		}
	}
	const bool main = (u >= 0x04 && u <= 0x27) || (u >= 0x2d && u <= 0x38) || u == 0x64;
	return main ? (uint8_t)rm_keyboard_char(u, modifiers, g_layout) : 0;
}

// The ST's key for a character in this TOS. False: there is none.
bool find_key(uint8_t c, Key* k) {
	if (!c) return false;
	const bool letter = (c | 0x20) >= 'a' && (c | 0x20) <= 'z';
	for (int shift = 0; shift < 2; shift++)
		for (int i = 2; i < 0x61; i++) {
			if (i == 0x4a || i == 0x4e) continue;  // the number pad's - and +
			if (g_tos_keys[shift][i] != (letter && !shift ? c | 0x20 : c)) continue;
			k->scancode = (uint8_t)i;
			k->shift = letter ? 0 : shift ? 1 : -1;
			return true;
		}
	// The German TOS has these on the umlauts, with Alternate
	static const struct {
		char plain, shifted;
		uint8_t scancode;
	} GERMAN[] = {{'@', '\\', 0x1a}, {'[', '{', 0x27}, {']', '}', 0x28}};
	for (const auto& g : GERMAN)
		if (g_tos_german && (c == g.plain || c == g.shifted)) {
			*k = {k->usage, g.scancode, (int8_t)(c == g.shifted ? 1 : -1), 1};
			return true;
		}
	return false;
}

// A key types what is printed on it, whatever the TOS's country. If that TOS
// lacks the character, and for all other keys, it is the ST's key in the same place.
Key find_key(uint8_t u, uint8_t modifiers) {
	static const uint8_t LETTERS[26] = {0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
	                                    0x31, 0x18, 0x19, 0x10, 0x13, 0x1f, 0x14, 0x16, 0x2f, 0x11, 0x2d, 0x15, 0x2c};
	// From usage 0x1e: 1-0, Return, Esc, Backspace, Tab, Space, - = [ ] \ (twice) ; ' ` , . / Caps Lock,
	// F1-F10, -, -, -, -, -, Insert, Home, Page Up (Help), Delete, End (Undo), -, the cursor keys,
	// and the number pad: Num Lock, / * - + Enter 1-9 0 . and the key next to the left Shift
	static const uint8_t OTHERS[] = {0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x1c, 0x01, 0x0e, 0x0f,
	                                 0x39, 0x0c, 0x0d, 0x1a, 0x1b, 0x2b, 0x2b, 0x27, 0x28, 0x29, 0x33, 0x34, 0x35, 0x3a,
	                                 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x42, 0x43, 0x44, 0,    0,    0,    0,
	                                 0,    0x52, 0,    0x62, 0x53, 0x61, 0,    0x4d, 0x4b, 0x50, 0x48, 0,    0x65, 0x66,
	                                 0x4a, 0x4e, 0x72, 0x6d, 0x6e, 0x6f, 0x6a, 0x6b, 0x6c, 0x67, 0x68, 0x69, 0x70, 0x71,
	                                 0x60};
	Key k = {u, 0, 0, 0};
	if (find_key(printed(u, modifiers), &k)) {
		if (g_layout == 2 && !k.alt && (modifiers & 0x44)) k.alt = -1;  // Option was only for the character
		return k;
	}
	const char c = rm_keyboard_char(u, 0, g_layout);
	if (c >= 'a' && c <= 'z') k.scancode = LETTERS[c - 'a'];
	else if (u >= 0x1e && u < 0x1e + sizeof(OTHERS)) k.scancode = OTHERS[u - 0x1e];
	return k;
}

void hold_keyboard(uint8_t* want) {
	const uint64_t kbd = g_kbd.load();
	const uint8_t mods = (uint8_t)(kbd >> 48);
	bool left = mods & 0x02, right = mods & 0x20;
	// Alt Gr is only for its characters. An Apple keyboard's Option is Alternate as
	// well, where it has none, and Command always is.
	bool alt = mods & (g_layout == 2 ? 0xcc : g_layout ? 0x04 : 0x44);
	Key now[6] = {};
	for (int i = 0; i < 6; i++) {
		const uint8_t u = (uint8_t)(kbd >> (8 * i));
		if (!u) continue;
		// A key that is down stays the same one when Shift is let go first
		const Key* const was = std::find_if(g_held, g_held + 6, [u](const Key& h) { return h.usage == u; });
		const Key k = now[i] = was < g_held + 6 ? *was : find_key(u, mods);
		if (k.scancode) hold(want, k.scancode);
		if (k.shift < 0) left = right = false;
		if (k.shift > 0 && !right) left = true;
		if (k.alt) alt = k.alt > 0;
	}
	memcpy(g_held, now, sizeof(g_held));
	if (mods & 0x11) hold(want, 0x1d);  // Control
	if (left) hold(want, 0x2a);         // Shift
	if (right) hold(want, 0x36);
	if (alt) hold(want, 0x38);  // Alternate
}

void press_keys(const uint8_t* want) {
	// Control, both Shifts and Alternate first: with them, a key pressed in the
	// same frame is another character
	static const uint8_t FIRST[] = {0x1d, 0x2a, 0x36, 0x38};
	for (int n = -(int)sizeof(FIRST); n < 128; n++) {
		const int i = n < 0 ? FIRST[n + sizeof(FIRST)] : n;
		const bool down = want[i >> 3] >> (i & 7) & 1, was = g_keys[i >> 3] >> (i & 7) & 1;
		// Without room it stays as it was, for the next frame: a key must not
		// stay down because the ST didn't hear that it was let go.
		if (down != was && st_key((uint8_t)i, down)) g_keys[i >> 3] ^= 1 << (i & 7);
	}
}

void use_joystick(bool on) {
	g_joystick = on;
	g_disagree = 0;
	notice(on ? "JOYSTICK" : "MOUSE");
	st_joystick(0);  // move_mouse() lets go of the controller's buttons, but not of a USB mouse's
}

bool key_held(uint8_t usage) {
	const uint64_t k = g_kbd.load();
	for (int i = 0; i < 6; i++)
		if ((uint8_t)(k >> (8 * i)) == usage) return true;
	return false;
}

// What the controller is now, or the disk in drive A, on the picture
void draw_notice() {
	static const struct {
		char c;
		uint8_t rows[7];  // 5 pixels each, the leftmost in bit 4
	} FONT[] = {
		{'1', {0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e}}, {'2', {0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f}},
		{'3', {0x1f, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0e}}, {'4', {0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02}},
		{'5', {0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e}}, {'6', {0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e}},
		{'A', {0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}}, {'F', {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10}},
		{'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f}}, {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0a, 0x04}},
		{'D', {0x1c, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1c}},
		{'C', {0x0e, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0e}}, {'E', {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f}},
		{'I', {0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e}}, {'J', {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0c}},
		{'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}}, {'M', {0x11, 0x1b, 0x15, 0x15, 0x11, 0x11, 0x11}},
		{'O', {0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}}, {'S', {0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e}},
		{'T', {0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}}, {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}},
		{'Y', {0x11, 0x11, 0x0a, 0x04, 0x04, 0x04, 0x04}},
	};
	const char* const text = g_notice_text;
	uint16_t w, h;
	st_frame_size(&w, &h);
	uint16_t* const bits = st_frame_1bit();  // drawn anew each time, like the other one
	uint16_t* const frame = bits ? nullptr : const_cast<uint16_t*>(st_frame(&w, &h));
	const int wide = w / 320, tall = h / 200, width = (int)strlen(text) * 6 + 5, height = 13, left = (320 - width) / 2, top = 6;
	for (int line = 0; line < height * tall; line++) {
		const int y = line / tall;
		uint32_t out = (uint32_t)((top * tall + line) * w + left * wide);
		for (int x = 0; x < width; x++) {
			const int at = x - 3, row = y - 3;
			bool ink = false;
			if (at >= 0 && at / 6 < (int)strlen(text) && at % 6 < 5 && row >= 0 && row < 7)
				for (const auto& f : FONT)
					if (f.c == text[at / 6]) ink = f.rows[row] >> (4 - at % 6) & 1;
			for (int i = 0; i < wide; i++, out++) {
				if (!bits) frame[out] = ink ? 0xffff : 0x0000;
				else if (ink) bits[out / 16] |= 0x8000 >> out % 16;
				else bits[out / 16] &= ~(0x8000 >> out % 16);
			}
		}
	}
}

// The mouse, from the controller's step and buttons and from a USB mouse
void move_mouse(int dx, int dy, bool left, bool right) {
	if (g_usb_forget.exchange(false)) g_usb_x = g_usb_y = 0;
	const int speed = g_usb_speed * (g_mono ? 2 : 1), most = 2 * 127 * 8;  // no more, or it would lag behind
	g_usb_x = std::clamp(g_usb_x + g_usb_dx.exchange(0) * speed, -most, most);
	g_usb_y = std::clamp(g_usb_y + g_usb_dy.exchange(0) * speed, -most, most);
	const uint8_t pressed = g_usb_pressed.exchange(0), buttons = g_usb_held | pressed;
	const int x = std::clamp(g_usb_x / 8, -100, 100), y = std::clamp(g_usb_y / 8, -100, 100);
	if (st_mouse(x + dx, y + dy, left || buttons & 1, right || buttons & 2)) {
		g_usb_x -= x * 8;
		g_usb_y -= y * 8;
	} else {
		g_usb_pressed |= pressed;
	}
}

void controls() {
	uint32_t b = g_buttons;
	uint8_t want[16] = {};
	hold_keyboard(want);
	if (g_escape) g_escape--;
	if (b & RM_BTN_SELECT) {  // the digits, or F1 to F10 for pinball; alone, Escape when it is let go
		static const uint32_t ORDER[] = {RM_BTN_UP, RM_BTN_RIGHT, RM_BTN_DOWN, RM_BTN_LEFT, RM_BTN_A,
		                                 RM_BTN_B,  RM_BTN_X,     RM_BTN_Y,    RM_BTN_L,    RM_BTN_R};
		if (!g_select) g_select = 1;
		for (int i = 0; i < 10; i++)
			if (b & ORDER[i]) {
				hold(want, (uint8_t)((g_pinball ? 0x3b : 2) + i));
				g_select = 2;
			}
		b = 0;
	} else if (g_select) {
		if (g_select == 1) g_escape = 6;
		g_select = 0;
	}
	if (g_escape) hold(want, 0x01);
	const uint32_t changed = b ^ g_before;
	g_before = b;
	const bool f11 = key_held(0x44), pressed = f11 && !g_f11;
	g_f11 = f11;
	if (g_pinball) {  // the flippers and the plunger; none of the usual below
		static const struct {
			uint32_t button;
			uint8_t scancode;
		} PINBALL[] = {{RM_BTN_L, 0x2a},    {RM_BTN_R, 0x36},     {RM_BTN_UP, 0x48}, {RM_BTN_DOWN, 0x50},
		               {RM_BTN_LEFT, 0x4b}, {RM_BTN_RIGHT, 0x4d}, {RM_BTN_A, 0x39}};
		for (const auto& k : PINBALL)
			if (b & k.button) hold(want, k.scancode);
		b &= ~(uint32_t)(RM_BTN_L | RM_BTN_R | RM_BTN_UP | RM_BTN_DOWN | RM_BTN_LEFT | RM_BTN_RIGHT | RM_BTN_A | RM_BTN_B);
	} else if ((changed & b & RM_BTN_R) || pressed) {
		g_by_hand = true;
		use_joystick(!g_joystick);
	} else if (g_by_hand || st_wants_joystick() == g_joystick) {
		g_disagree = 0;
	} else if (++g_disagree >= 25) {  // programs also switch the mouse off for a moment
		use_joystick(!g_joystick);
	}
	const bool print = key_held(0x46), next = print && !g_print;
	g_print = print;
	if (((changed & b & RM_BTN_L) || next) && g_disks.size() > 1) {
		next_disk();
	}
	if (g_joystick) {
		uint8_t j = 0;
		if (b & RM_BTN_UP) j |= ST_JOY_UP;
		if (b & RM_BTN_DOWN) j |= ST_JOY_DOWN;
		if (b & RM_BTN_LEFT) j |= ST_JOY_LEFT;
		if (b & RM_BTN_RIGHT) j |= ST_JOY_RIGHT;
		if (b & RM_BTN_A) j |= ST_JOY_FIRE;
		st_joystick(j);
		move_mouse(0, 0, false, false);
	} else {
		const int x = !!(b & RM_BTN_RIGHT) - !!(b & RM_BTN_LEFT), y = !!(b & RM_BTN_DOWN) - !!(b & RM_BTN_UP);
		g_speed = x || y ? g_speed + 1 : 0;  // faster the longer it is held
		const int step = (g_speed < 8 ? 1 : g_speed < 20 ? 2 : 4) * (g_mono ? 2 : 1);  // the same way on the screen
		move_mouse(x * step, y * step, b & RM_BTN_A, b & RM_BTN_B);
	}
	static const struct {
		uint32_t button;
		uint8_t scancode;
	} KEYS[] = {{RM_BTN_X, 0x39}, {RM_BTN_Y, 0x1c}, {RM_BTN_START, 0x3b}};
	for (const auto& k : KEYS)
		if (b & k.button) hold(want, k.scancode);
	press_keys(want);
}

const char MAGIC[8] = {'R', 'M', 'S', 'T', '0', '0', '0', '4'};

// At the end, so that older states, which lack them, still load: the keys that
// are held, then drive B and the monitor, then the hard disk, then the STE
const char KEYS_HELD[4] = {'K', 'E', 'Y', 'S'}, MORE[4] = {'M', 'O', 'R', 'E'}, HARD[4] = {'H', 'A', 'R', 'D'},
           STE[4] = {'S', 'T', 'E', '1'};
const uint32_t OWN_IN_B = 0x100;  // in place of the disk in drive B: one of the player's, over the game's

// A state's file, read and written in large pieces. The card's driver takes
// memory as it is only from an aligned address; from anywhere else, and the
// ST's 2 MB are never aligned to the file, it copies 8 KB at a time or less.
class StateFile {
  public:
	StateFile(const char* path, bool write) : write_(write) {
#ifdef ESP_PLATFORM  // a line of the cache, so that the card reaches it in PSRAM
		buf_ = (uint8_t*)heap_caps_aligned_alloc(128, SIZE, MALLOC_CAP_SPIRAM);
#else
		buf_ = (uint8_t*)malloc(SIZE);
#endif
		if (buf_) fd_ = write ? open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644) : open(path, O_RDONLY);
	}
	~StateFile() {
		close();
		free(buf_);
	}
	StateFile(const StateFile&) = delete;
	StateFile& operator=(const StateFile&) = delete;

	bool is_open() const { return fd_ >= 0; }
	size_t tell() const { return base_ + at_; }
	// Whether a read found nothing more, and not because it failed
	bool at_end() const { return end_; }

	bool put(const void* data, size_t n) {
		for (const uint8_t* p = (const uint8_t*)data; n;) {
			const size_t k = std::min(n, SIZE - at_);
			memcpy(buf_ + at_, p, k);
			p += k, n -= k, at_ += k;
			if (at_ == SIZE && !flush()) return false;
		}
		return true;
	}

	// How much there was, up to n
	size_t get(void* data, size_t n) {
		size_t done = 0;
		while (done < n) {
			if (at_ >= have_ && !fill()) break;
			const size_t k = std::min(n - done, have_ - at_);
			memcpy((uint8_t*)data + done, buf_ + at_, k);
			done += k, at_ += k;
		}
		return done;
	}

	void seek(size_t to) {  // only to read
		if (to >= base_ && to <= base_ + have_) {
			at_ = to - base_;
		} else {
			base_ = to, at_ = have_ = 0;
		}
	}

	bool close() {
		if (fd_ < 0) return false;
		bool ok = !write_ || flush();
		ok = ::close(fd_) == 0 && ok;
		fd_ = -1;
		return ok;
	}

  private:
	static constexpr size_t SIZE = 64 * 1024, SECTOR = 4096;

	bool flush() {
		for (size_t done = 0; done < at_;) {
			const ssize_t k = ::write(fd_, buf_ + done, at_ - done);
			if (k <= 0) return false;
			done += (size_t)k;
		}
		base_ += at_;
		at_ = 0;
		return true;
	}

	bool fill() {  // from the start of a sector on
		const size_t to = tell(), from = to / SECTOR * SECTOR;
		base_ = to, at_ = have_ = 0;
		if (lseek(fd_, (off_t)from, SEEK_SET) < 0) return false;
		const ssize_t k = ::read(fd_, buf_, SIZE);
		if (k < 0) return false;
		end_ = from + (size_t)k <= to;
		if (end_) return false;
		base_ = from, at_ = to - from, have_ = (size_t)k;
		return true;
	}

	uint8_t* buf_ = nullptr;
	int fd_ = -1;
	bool write_, end_ = false;
	size_t base_ = 0, at_ = 0, have_ = 0;  // where in the file the buffer is, and where in the buffer we are
};

bool put(void* f, void* data, size_t n) {
	return ((StateFile*)f)->put(data, n);
}
bool get(void* f, void* data, size_t n) {
	return ((StateFile*)f)->get(data, n) == n;
}

int ms_since(std::chrono::steady_clock::time_point from) {
	return (int)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
}

bool state_save(const char* path) {
	if (!g_running || !path) return false;
	const std::string file = path, tmp = file + ".tmp";
	for (size_t i = 1; (i = file.find('/', i)) != std::string::npos; i++) mkdir(file.substr(0, i).c_str(), 0755);
	const auto from = std::chrono::steady_clock::now();
	StateFile out(tmp.c_str(), true), *f = &out;
	if (!out.is_open()) return false;
	char magic[8];
	memcpy(magic, MAGIC, 8);
	uint8_t stick = (uint8_t)(g_joystick | g_by_hand << 1 | g_disagree << 2 | 0x80);
	bool ok = put(f, magic, 8) && put(f, &stick, 1) && put(f, &g_in, sizeof(g_in)) && st_state(put, f, false);
	for (Disk& d : g_disks) {  // the disks that the game has written to
		ok = ok && put(f, &d.disk.written, 1);
		if (ok && d.disk.written) ok = put(f, d.file.data, d.file.size);
	}
	memcpy(magic, KEYS_HELD, 4);
	ok = ok && put(f, magic, 4) && put(f, g_keys, sizeof(g_keys));
	memcpy(magic, MORE, 4);
	st_more_t more = st_more();
	uint32_t in_b = g_own_no ? OWN_IN_B | (g_in_b & 0xff) : g_in_b;
	ok = ok && put(f, magic, 4) && put(f, &in_b, sizeof(in_b)) && put(f, &more, sizeof(more));
	memcpy(magic, HARD, 4);
	st_hard_t hard = st_hard_state();
	ok = ok && put(f, magic, 4) && put(f, &hard, sizeof(hard));
	st_ste_t ste = st_ste();
	if (ste.on) {
		memcpy(magic, STE, 4);
		ok = ok && put(f, magic, 4) && put(f, &ste, sizeof(ste));
	}
	const size_t size = out.tell();
	ok = out.close() && ok;
	if (!ok) return remove(tmp.c_str()), false;
	remove(path);  // FAT's rename won't overwrite
	ok = rename(tmp.c_str(), path) == 0;
	if (ok) printf("st: state of %u KB saved in %d ms\n", (unsigned)(size / 1024), ms_since(from));
	return ok;
}

// The disks as they were when a state was saved, read before anything is changed
struct SavedDisks {
	uint8_t* data[MAX_DISKS] = {};  // NULL: not written to by then
	~SavedDisks() {
		for (uint8_t* p : data) free(p);
	}
};

// From behind the machine in the file. False: the file ends too early, or the
// disk that it needs isn't known any more.
bool read_disks(StateFile* f, SavedDisks* saved) {
	size_t machine = 0;
	st_state([](void* n, void*, size_t size) { return *(size_t*)n += size, true; }, &machine, false);
	f->seek(f->tell() + machine);
	for (size_t i = 0; i < g_disks.size(); i++) {
		const Disk& d = g_disks[i];
		uint8_t written = 0;
		if (!get(f, &written, 1)) return false;
		if (!written) {
			if (d.disk.written && !d.disk.original) return false;
			continue;
		}
		saved->data[i] = (uint8_t*)malloc(d.file.size);
		if (!saved->data[i] || !get(f, saved->data[i], d.file.size)) return false;
	}
	return true;
}

void put_back(Disk* d, const uint8_t* saved) {
	d->disk.changed = false;  // what couldn't be saved so far is gone with this
	if (saved) {
		st_disk_write(&d->disk);
		memcpy(d->file.data, saved, d->file.size);
	} else if (d->disk.written) {
		memcpy(d->file.data, d->disk.original, d->file.size);
		d->disk.written = false;
		memset(d->disk.parts, 0, d->file.size / PART / 8 + 1);
	}
	if (!saved) return;
	for (uint32_t k = 0; k * PART < d->file.size; k++) {
		const size_t at = k * PART;
		// Without the original, any part may differ
		if (!d->disk.original || memcmp(saved + at, d->disk.original + at, part_size(d->file.size, k)))
			d->disk.parts[k / 8] |= 1 << k % 8;
		else
			d->disk.parts[k / 8] &= ~(1 << k % 8);
	}
}

// Whether the file goes on with this section. It may end here, as older states
// do. False: something else follows, or only a part.
bool find_section(StateFile* f, const char tag[4], bool* there) {
	char got[4];
	const size_t n = f->get(got, sizeof(got));
	*there = n == sizeof(got) && !memcmp(got, tag, sizeof(got));
	return *there || (!n && f->at_end());
}

bool state_load(const char* path) {
	if (!g_running || !path) return false;
	const auto from = std::chrono::steady_clock::now();
	StateFile file(path, false), *f = &file;
	if (!file.is_open()) return false;
	char magic[8];
	uint32_t in = 0;
	uint8_t stick = 0;
	SavedDisks saved;
	bool ok = get(f, magic, 8) && !memcmp(magic, MAGIC, 8) && get(f, &stick, 1) && get(f, &in, sizeof(in)) &&
	          in < g_disks.size();
	const size_t machine = f->tell();
	ok = ok && read_disks(f, &saved);
	uint8_t keys[sizeof(g_keys)];
	bool has_keys = false, has_more = false;
	ok = ok && find_section(f, KEYS_HELD, &has_keys) && (!has_keys || get(f, keys, sizeof(keys)));
	st_more_t more = {};  // an older state: a color monitor
	uint32_t in_b = 0;
	ok = ok && find_section(f, MORE, &has_more);
	bool own = g_own_no != 0;  // now or then: what the ST remembers of drive B's disk is wrong
	if (has_more) {
		ok = ok && get(f, &in_b, sizeof(in_b)) && get(f, &more, sizeof(more));
		if (in_b >> 8 == OWN_IN_B >> 8) {
			own = true;
			in_b = (in_b & 0xff) == 0xff ? NO_DISK : in_b & 0xff;
		}
		ok = ok && (in_b < g_disks.size() ? in_b != in : in_b == NO_DISK);
	} else {
		in_b = other_disk(in);
	}
	st_hard_t hard = {};
	bool has_hard = false;
	ok = ok && find_section(f, HARD, &has_hard) && (!has_hard || get(f, &hard, sizeof(hard)));
	st_ste_t ste = {};  // without it: an ST
	bool has_ste = false;
	ok = ok && find_section(f, STE, &has_ste) && (!has_ste || get(f, &ste, sizeof(ste)));
	const bool had_hard = st_hard_on();
	if (ok && hard.on && !had_hard) {  // the driver is in the state, so the disk has to be there
		hard_disk(true);
		ok = st_hard_on();
	}
	if (ok) {
		f->seek(machine);
		ok = st_state(get, f, true);
		if (!ok) {  // half of a state is none
			st_reset();
			restart_controls();
		}
	}
	f->close();
	if (!ok) {
		if (!had_hard) hard_disk(false);
		return false;
	}
	for (size_t i = 0; i < g_disks.size(); i++) put_back(&g_disks[i], saved.data[i]);
	st_change_disk(0, &g_disks[g_in = in].disk);
	g_in_b = in_b;
	st_change_disk(1, disk_b());
	st_set_more(&more);
	st_set_ste(&ste);
	model_is(ste.on);
	if (own) st_insert(1, disk_b());
	monitor_is(more.mono);
	hard_disk(hard.on != 0);  // TOS in the state knows the drive, or it doesn't
	st_hard_set_state(&hard);
	g_select = g_escape = 0;
	if (has_keys) memcpy(g_keys, keys, sizeof(g_keys));  // the ones let go since are released
	g_joystick = stick & 1;
	g_by_hand = stick >> 1 & 1;
	g_disagree = stick >> 2 & 31;
	if (!(stick & 0x80)) g_by_hand = g_joystick;  // from when only the player could switch
	g_notice = 0;
	printf("st: state loaded in %d ms\n", ms_since(from));
	return true;
}

const char* info() {
	static char s[80];
	snprintf(s, sizeof(s), "%s, %u KB, %s, %s, %u disk%s", g_is_ste ? "STE" : "ST", (unsigned)(RAM / 1024), g_toses[g_tos].name.c_str(),
	         g_mono ? "monochrome" : "color", (unsigned)g_disks.size(),
	         g_disks.size() == 1 ? "" : "s");
	return s;
}

rm_machine_t g_machine = {
	"Atari ST",
	320,
	200,
	ST_FPS,
	nullptr,  // start: start_file instead
	stop,
	[](uint32_t b) { g_buttons = b; },
	[]() {
		if (!g_running) return;
		controls();
		st_run_frame(g_draw);
		if (g_notice) {
			g_notice--;
			if (g_draw) draw_notice();
		}
	},
	[]() -> const uint16_t* {
		uint16_t w, h;
		return st_frame(&w, &h);
	},
	st_audio,
	[]() { return true; },  // has_battery: the disks
	[]() {
		if (!g_running) return false;
		const bool disks = save_disks(), own = save_own();
		return st_hard_sync() || own || disks;
	},
	state_save,
	state_load,
	[]() {
		if (!g_running) return;
		st_reset();
		restart_controls();
	},
	info,
	configure,
	[]() -> const rm_video_format_t* {
		st_frame_size(&g_format.w, &g_format.h);
		g_format.dar_num = g_mono ? 0 : 4;  // that monitor has square pixels
		g_format.dar_den = g_mono ? 0 : 3;
		return &g_format;
	},
	start_file,
	[](bool skip) { g_draw = !skip; },
	nullptr,  // state_load_error
	nullptr,  // program_save
	nullptr,  // program_ext
	[]() -> const uint16_t* { return st_frame_1bit(); },
	[]() { return !g_running || !st_drive_runs(); },  // not while it loads or writes
};

}  // namespace

const rm_machine_t* rm_st_machine(void) {
	return &g_machine;
}

void rm_st_keyboard(uint8_t modifiers, const uint8_t u[6]) {
	uint64_t k = (uint64_t)modifiers << 48;
	for (int i = 0; i < 6; i++) k |= (uint64_t)u[i] << (8 * i);
	g_kbd = k;
}

void rm_st_mouse(int dx, int dy, uint8_t buttons) {
	g_usb_dx += dx;
	g_usb_dy += dy;
	g_usb_held = buttons;
	g_usb_pressed |= buttons;
}

void rm_st_mouse_forget(void) {
	g_usb_dx = g_usb_dy = 0;
	g_usb_held = g_usb_pressed = 0;
	g_usb_forget = true;
}
