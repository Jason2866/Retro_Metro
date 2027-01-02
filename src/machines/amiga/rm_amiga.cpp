// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

#include "machines/amiga/rm_amiga.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

#include "catalog/rm_systems.h"
#include "input/rm_keyboard.h"
#include "machines/amiga/am.h"
#include "machines/amiga/am_hard.h"
#include "machines/rm_state_file.h"
#include "rom/rm_rom_loader.h"
#include "settings/rm_settings.h"

namespace {

const size_t KICKSTART_SIZE = 256 * 1024;  // since version 2 twice that
const uint32_t KICKSTART_13 = 34 << 16 | 5;  // version 1.3
const size_t MAX_DISKS = 12;  // Monkey Island 2 has 11
const char CONTROLLER_SETTING[] = "game.amiga_controller";
const char SAVE_DISK_SETTING[] = "game.amiga_save_disk";
const char KICKSTART_SETTING[] = "game.amiga_kickstart";
const char SECOND_SETTING[] = "game.amiga_drive_2";
const char HARD_SETTING[] = "game.amiga_hard_disk";
const char FAST_SETTING[] = "game.amiga_fast_ram";
const int CHANGE_TIME = 75;  // frames that the drive is empty

bool g_running, g_draw = true;
bool g_mouse_mode;         // the controller is the mouse, not the joystick
bool g_f11, g_print;       // held
bool g_pinball;            // the controller is keys that pinball games use: CONTROLLER_SETTING
// Select and Start together open the in-game menu, and one is always first: its key
// would end the game in Pinball Dreams. So they press theirs when they are let go.
struct Late {
	int held = 0;    // 1, and 2 once another button was pressed with it: then it has no key
	int frames = 0;  // that the key is still held
	bool key(bool pressed, bool other) {
		if (pressed) held = other ? 2 : std::max(held, 1);
		else if (held == 1) frames = 6;
		if (!pressed) held = 0;
		return frames && frames--;
	}
} g_select, g_start;
bool g_computer;            // without a game: Workbench
std::string g_choice_file;  // there if the player has chosen something for this game only
uint32_t g_buttons, g_before;
int g_speed;
struct Disk {
	rm_rom_t file;
	uint8_t* original;             // as it is on the card; NULL: nothing was written to it
	uint8_t written[AM_TRACKS / 8];  // a bit for each track
};
std::vector<Disk> g_disks;
size_t g_save_disk;     // its place in them, always the last, or 0: there is none
size_t g_empty_disk = (size_t)-1;  // its place, if the Amiga is a computer: see add_empty_disk()
bool g_offer_save_disk;  // L1 puts it in as well: SAVE_DISK_SETTING
std::string g_disks_file;  // for what is written to them; empty: it isn't kept
bool g_unsaved;            // something was written since
int g_disk_rest;           // frames since the drive last read or wrote
const size_t NO_DISK = (size_t)-1;
size_t g_in;    // the one in the drive
bool g_empty;   // not yet: the Amiga starts from the hard disk
size_t g_in_2 = NO_DISK;  // the one in the second drive
int g_changing;  // frames until it is there: some programs must see the drive empty first
bool g_changing_2;  // the second drive's as well
struct Kickstart {
	std::string path, name;
	uint32_t version;  // and the revision in the lower half
};
std::vector<Kickstart> g_kickstarts;  // on the card, by version
std::vector<const char*> g_kickstart_names;  // for the menu: KICKSTART_SETTING
size_t g_kickstart, g_kickstart_default;
enum { HARD_OFF, HARD_ON, HARD_START };  // START: the floppy drive is empty at first
int g_hard, g_hard_default;
bool g_hard_used;  // in the last frame
uint16_t* g_frame;      // the picture, here or in a buffer from draw_to()
uint16_t* g_frame_own;
rm_video_format_t g_format = {AM_WIDTH, AM_LINES, 4, 3, 0, 0, 0, 0};
std::atomic<uint64_t> g_kbd;  // usages 0-5 and the modifiers, a byte each: one whole report
int g_layout;                 // the USB keyboard's ("input.keyboard")
uint8_t g_keys[16];           // held, a bit for each of the Amiga's keys
struct Key {
	uint8_t usage, key;
	int8_t shift, alt;  // 1: with it, -1: without it, 0: as on the keyboard
	bool umlaut;        // after the key for two dots
} g_held[6];            // what each key of the USB keyboard stands for until it is let go
std::atomic<int> g_usb_dx, g_usb_dy;
std::atomic<uint8_t> g_usb_held, g_usb_pressed;  // pressed: since the last frame
int g_usb_x, g_usb_y;  // moved and not yet told to the Amiga, in 1/8 of its steps
int g_usb_speed = 2;
char g_notice_text[32];

// A program that wants another disk can't tell the emulator, and changing it too
// early crashes some. A picture that stands still says little: titles do that too,
// and one button without effect may be the wrong one. But when neither the fire
// button nor the mouse's helps, or the program looks at the disk and then shows the
// same picture again, the player gets to see how to change the disk. The picture is
// compared in strips, one in each frame, which costs little.
enum { STRIPS = 10, STRIP_LINES = (AM_LINES + STRIPS - 1) / STRIPS };
uint32_t g_strip[STRIPS], g_strip_then[STRIPS];  // then: when the player pressed something
int g_strip_same[STRIPS];  // how often in a row
int g_strip_next;
int g_heard;      // frames in which the program has looked at the buttons just now
int g_rest;       // frames since the drive ran or the player pressed something
int g_in_vain;    // frames for the picture to come back after that, or 0
bool g_was_held;  // any button or key
unsigned g_tried;  // with this picture: 1 fire, 2 the left mouse button
bool g_looked;     // the drive ran since

void forget_picture() {
	memset(g_strip_same, 0, sizeof(g_strip_same));
	g_strip_next = g_rest = g_heard = 0;
	g_in_vain = 0;
	g_tried = 0;
}

int g_notice;  // frames that it stays on the screen

void notice(const char* text) {
	snprintf(g_notice_text, sizeof(g_notice_text), "%s", text);
	g_notice = 100;
}

// ---- Files ----------------------------------------------------------------------------

const size_t MAX_FILE = 2 * AM_DISK_SIZE;

const char* add_disk(rm_rom_t* f) {
	const rm_rom_status_t st = rm_rom_gunzip(f, MAX_FILE);  // .adz
	// The size is at the file's end: one that was cut off has any
	if (st == RM_ROM_TOO_BIG) return "Not an Amiga disk of 880 KB, or damaged";
	if (st != RM_ROM_OK) return rm_rom_status_str(st);
	if (f->size != AM_DISK_SIZE) {
		rm_rom_free(f);
		return "Not an Amiga disk of 880 KB";
	}
	g_disks.push_back({*f, nullptr, {}});
	return nullptr;
}

// "Disk 10" comes after "Disk 2"
bool disk_before(const std::string& a, const std::string& b) {
	size_t i = 0, j = 0;
	const auto digit = [](char c) { return c >= '0' && c <= '9'; };
	while (i < a.size() && j < b.size()) {
		if (!digit(a[i]) || !digit(b[j])) {
			if (a[i] != b[j]) return (uint8_t)a[i] < (uint8_t)b[j];
			i++, j++;
			continue;
		}
		size_t m = i, n = j;
		while (m < a.size() && a[m] == '0') m++;
		while (n < b.size() && b[n] == '0') n++;
		size_t k = m, l = n;
		while (k < a.size() && digit(a[k])) k++;
		while (l < b.size() && digit(b[l])) l++;
		if (k - m != l - n) return k - m < l - n;
		if (const int order = a.compare(m, k - m, b, n, l - n)) return order < 0;
		i = k, j = l;
	}
	return a.size() - i != b.size() - j ? a.size() - i < b.size() - j : a < b;
}

const char* load_disks(const char* path) {
	std::vector<std::string> names;
	const char* dot = strrchr(path, '.');
	if (dot && !strcasecmp(dot, ".zip"))
		rm_rom_list_zip_paths(path, [](const char* m, void* v) {
			const char* e = strrchr(m, '.');
			if (e && (!strcasecmp(e, ".adf") || !strcasecmp(e, ".adz"))) ((std::vector<std::string>*)v)->push_back(m);
		}, &names);
	std::sort(names.begin(), names.end(), disk_before);
	rm_rom_t f;
	if (names.empty()) {
		const rm_rom_status_t st = rm_rom_load(path, rm_system_by_id("amiga"), MAX_FILE, &f);
		return st == RM_ROM_OK ? add_disk(&f) : rm_rom_status_str(st);
	}
	for (const std::string& n : names) {
		if (g_disks.size() >= MAX_DISKS) break;
		const rm_rom_status_t st = rm_rom_load_member(path, n.c_str(), MAX_FILE, &f);
		const char* wrong = st == RM_ROM_OK ? add_disk(&f) : rm_rom_status_str(st);
		if (wrong) return wrong;
	}
	return nullptr;
}

// Every Kickstart for a 68000, under any name
bool look_for_kickstarts(const std::string& bios) {
	g_kickstarts.clear();
	g_kickstart_names.clear();
	if (DIR* d = opendir(bios.c_str())) {
		std::vector<std::string> files;
		while (const dirent* e = readdir(d))
			if (e->d_name[0] != '.') files.push_back(bios + e->d_name);
		closedir(d);
		for (const std::string& path : files) {
			unsigned version, revision;
			if (!rm_kickstart_version(path.c_str(), &version, &revision)) continue;
			const char* const known = version == 33 ? "1.2" : version == 34 ? "1.3" : version == 36 ? "2.0" :
			                          version == 37 ? revision < 299 ? "2.04" : "2.05" : version == 40 ? "3.1" : "";
			char name[32];
			snprintf(name, sizeof(name), *known ? "%s (%u.%u)" : "%s%u.%u", known, version, revision);
			const uint32_t v = version << 16 | revision;
			if (std::none_of(g_kickstarts.begin(), g_kickstarts.end(), [v](const Kickstart& k) { return k.version == v; }))
				g_kickstarts.push_back({path, name, v});
		}
	}
	std::sort(g_kickstarts.begin(), g_kickstarts.end(), [](const Kickstart& a, const Kickstart& b) { return a.version < b.version; });
	g_kickstart_default = 0;
	for (size_t i = 0; i < g_kickstarts.size(); i++) {
		g_kickstart_names.push_back(g_kickstarts[i].name.c_str());
		if (g_kickstarts[i].version == KICKSTART_13) g_kickstart_default = i;
	}
	if (g_kickstarts.empty()) g_kickstart_names.push_back("None");  // the settings have this list, not a copy
	g_kickstart_names.push_back(nullptr);
	rm_settings_set_choices(KICKSTART_SETTING, g_kickstart_names.data());
	return !g_kickstarts.empty();
}

// Puts it in; the Amiga has to start anew then. False: the old one stays.
bool use_kickstart(size_t i) {
	FILE* in = fopen(g_kickstarts[i].path.c_str(), "rb");
	uint8_t* const data = (uint8_t*)malloc(2 * KICKSTART_SIZE);
	const size_t size = in && data ? fread(data, 1, 2 * KICKSTART_SIZE, in) : 0;
	if (in) fclose(in);
	const bool ok = am_kickstart(data, size);
	free(data);
	if (ok) g_kickstart = i;
	else printf("amiga: couldn't read %s\n", g_kickstarts[i].path.c_str());
	rm_settings_set(KICKSTART_SETTING, (int)g_kickstart);
	return ok;
}

// ---- What is written to the disks --------------------------------------------------------
//
// The images on the card stay as they are. The tracks that the Amiga has changed
// are kept in the game's .sav file and put in again at the next start:
//   "RMAMDSK1", the file's size, and for each disk its original's CRC-32, the
//   number of tracks, and for each track its number and its bytes. All numbers
//   have 32 bits. A state has the same in it.

const char DISKS_MAGIC[8] = {'R', 'M', 'A', 'M', 'D', 'S', 'K', '1'};

bool is_written(const Disk& d, int track) {
	return d.written[track / 8] >> track % 8 & 1;
}

bool about_to_write(Disk* d, int track) {
	if (!d->original) {
		d->original = (uint8_t*)malloc(AM_DISK_SIZE);
		if (!d->original) return false;
		memcpy(d->original, d->file.data, AM_DISK_SIZE);
	}
	d->written[track / 8] |= 1 << track % 8;
	return true;
}

struct disk_head_t {
	uint32_t crc, tracks;
};

// Some games save only to a disk of the player's own. This one is empty and formatted as
// by the Amiga (the "old" file system, which every version reads). Don't change what is on
// it: kept files have only the tracks that were written since.
const uint32_t SAVE_DISK_ID = 0x45564153;  // "SAVE", in place of a CRC-32

const uint32_t EMPTY_DISK_ID = 0x454d5054;  // "EMPT"

bool add_formatted_disk(const char* name, uint32_t id) {
	uint8_t* const d = (uint8_t*)calloc(1, AM_DISK_SIZE);
	if (!d) return false;
	const auto put32 = [](uint8_t* p, uint32_t v) {
		for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i));
	};
	const auto sum = [](const uint8_t* p) {  // that all of a block's numbers add up to 0
		uint32_t s = 0;
		for (int i = 0; i < 512; i += 4) s -= (uint32_t)p[i] << 24 | p[i + 1] << 16 | p[i + 2] << 8 | p[i + 3];
		return s;
	};
	memcpy(d, "DOS", 3);
	const uint32_t ROOT = 880, BLOCKS = 1760;
	uint8_t *const root = d + ROOT * 512, *const map = root + 512;
	put32(root, 2);
	put32(root + 12, 72);  // entries for files
	put32(root + 312, 0xffffffff);  // the map of free blocks is valid
	put32(root + 316, ROOT + 1);
	root[432] = (uint8_t)strlen(name);
	memcpy(root + 433, name, strlen(name));
	put32(root + 508, 1);
	put32(root + 20, sum(root));
	for (uint32_t b = 2; b < BLOCKS; b++) {
		const uint32_t bit = b - 2;  // in big-endian numbers of 32 bits, the lowest first
		if (b != ROOT && b != ROOT + 1) map[4 + (bit / 32) * 4 + 3 - bit % 32 / 8] |= 1 << bit % 8;
	}
	put32(map, sum(map));
	rm_rom_t f = {};
	f.data = d;
	f.size = AM_DISK_SIZE;
	f.crc32 = id;
	g_disks.push_back({f, nullptr, {}});
	return true;
}

bool add_save_disk() {
	if (g_save_disk) return true;
	if (!add_formatted_disk("Save", SAVE_DISK_ID)) return false;
	g_save_disk = g_disks.size() - 1;
	return true;
}

// For the computer, so that there is always one to put in
bool add_empty_disk() {
	if (!add_formatted_disk("Empty", EMPTY_DISK_ID)) return false;
	g_empty_disk = g_disks.size() - 1;
	return true;
}

size_t disks_offered() {
	return g_disks.size() - (g_save_disk && !g_offer_save_disk);
}

uint32_t disks_size() {
	size_t size = 0;
	for (const Disk& d : g_disks) {
		size += sizeof(disk_head_t);
		for (int t = 0; t < AM_TRACKS; t++) size += is_written(d, t) ? 4 + AM_TRACK_SIZE : 0;
	}
	return (uint32_t)size;
}

bool put_disks(StateFile* f) {
	bool ok = true;
	for (const Disk& d : g_disks) {
		disk_head_t head = {d.file.crc32, 0};
		for (int t = 0; t < AM_TRACKS; t++) head.tracks += is_written(d, t);
		ok = ok && f->put(&head, sizeof(head));
		for (uint32_t t = 0; t < AM_TRACKS; t++)
			if (is_written(d, t)) ok = ok && f->put(&t, 4) && f->put(d.file.data + t * AM_TRACK_SIZE, AM_TRACK_SIZE);
	}
	return ok;
}

// Up to the place end in the file. Only looks whether all of it is there and fits,
// or takes the tracks over: nothing may change before the first is done. `places`: where
// each of the file's disks is now, or NO_DISK.
bool get_disks(StateFile* f, size_t end, bool take, std::vector<size_t>* places = nullptr) {
	std::vector<uint32_t> seen;
	for (size_t i = 0; f->tell() < end; i++) {
		disk_head_t head;
		if (f->get(&head, sizeof(head)) != sizeof(head) || head.tracks > AM_TRACKS) return false;
		// The save disk, also if the player doesn't want it any more or the game has more or
		// fewer disks now: what is on it must not get lost
		const bool own = head.crc == SAVE_DISK_ID;
		if (own && !add_save_disk()) return false;
		// The computer's disks may have moved. Of copies, such as empty disks, the first is
		// still the first: two must not get to the same one.
		size_t at = own ? g_save_disk : NO_DISK, copies = (size_t)std::count(seen.begin(), seen.end(), head.crc);
		seen.push_back(head.crc);
		for (size_t k = 0; at == NO_DISK && k < g_disks.size(); k++)
			if (g_disks[k].file.crc32 == head.crc && !copies--) at = k;
		Disk* const d = at < g_disks.size() && g_disks[at].file.crc32 == head.crc ? &g_disks[at] : nullptr;
		if (places) places->push_back(d ? at : NO_DISK);
		if (!d && head.tracks && take) printf("amiga: disk %u has changed on the card, what was written to it isn't used\n", (unsigned)i + 1);
		for (; head.tracks; head.tracks--) {
			uint32_t t;
			if (f->get(&t, 4) != 4 || t >= AM_TRACKS) return false;
			if (!take || !d) {
				f->seek(f->tell() + AM_TRACK_SIZE);
			} else if (!about_to_write(d, (int)t) ||
			           f->get(d->file.data + t * AM_TRACK_SIZE, AM_TRACK_SIZE) != AM_TRACK_SIZE) {
				return false;
			}
		}
	}
	return f->tell() == end;
}

bool save_disks() {
	if (!g_unsaved || g_disks_file.empty()) return false;
	const auto from = std::chrono::steady_clock::now();
	const std::string tmp = g_disks_file + ".tmp";
	struct stat s;
	// Left from a save that didn't get to its end, it may be all there is
	if (stat(g_disks_file.c_str(), &s) && !stat(tmp.c_str(), &s) && rename(tmp.c_str(), g_disks_file.c_str())) return false;
	for (size_t i = 1; (i = tmp.find('/', i)) != std::string::npos; i++) mkdir(tmp.substr(0, i).c_str(), 0755);
	uint32_t size = sizeof(DISKS_MAGIC) + 4 + disks_size();
	StateFile out(tmp.c_str(), true);
	bool ok = out.is_open() && out.put(DISKS_MAGIC, 8) && out.put(&size, 4) && put_disks(&out);
	ok = out.close() && ok;
	if (ok) {
		remove(g_disks_file.c_str());  // FAT's rename won't overwrite
		ok = rename(tmp.c_str(), g_disks_file.c_str()) == 0;
	} else {
		remove(tmp.c_str());
	}
	if (!ok) {
		printf("amiga: couldn't write %s\n", g_disks_file.c_str());
		return false;  // again next time
	}
	g_unsaved = false;
	printf("amiga: kept %u KB of the game's disks in %d ms\n", (unsigned)(size / 1024), ms_since(from));
	return true;
}

// False: it is there and can't be read. The game must not start then: its next
// save would replace the file.
bool load_disks_file() {
	if (g_disks_file.empty()) return true;
	for (const std::string& name : {g_disks_file, g_disks_file + ".tmp"}) {
		struct stat s;
		if (stat(name.c_str(), &s)) {
			if (errno == ENOENT) continue;
			return false;
		}
		StateFile in(name.c_str(), false);
		if (!in.is_open()) return false;
		char magic[8];
		uint32_t size = 0;
		const size_t start = sizeof(magic) + 4;
		if (in.get(magic, 8) == 8 && !memcmp(magic, DISKS_MAGIC, 8) && in.get(&size, 4) == 4 &&
		    size == (size_t)s.st_size && get_disks(&in, size, false)) {
			in.seek(start);
			return get_disks(&in, size, true);
		}
		if (in.failed()) {
			printf("amiga: couldn't read %s\n", name.c_str());
			return false;
		}
		printf("amiga: %s is damaged\n", name.c_str());
	}
	return true;
}

// ---- Drives ---------------------------------------------------------------------------

// What a write that is still going on has put on a track belongs to the disks that
// are in: this comes before any change
void take_disks_out() {
	am_insert(0, nullptr);
	if (am_has_second_drive()) am_insert(1, nullptr);
}

void put_disks_in() {
	am_insert(0, g_changing || g_empty ? nullptr : g_disks[g_in].file.data);
	if (am_has_second_drive())
		am_insert(1, (g_changing && g_changing_2) || g_in_2 == NO_DISK ? nullptr : g_disks[g_in_2].file.data);
}

// For the second drive, while this one is in the first: the next one, or none
size_t other_disk(size_t in) {
	return disks_offered() > 1 ? (in + 1) % disks_offered() : NO_DISK;
}

// Puts the next disk into the first drive. If that is in the second, they change places.
void next_disk() {
	am_insert(0, nullptr);
	const size_t before = g_in;
	if (!g_empty) g_in = g_in + 1 < disks_offered() ? g_in + 1 : 0;
	g_empty = false;
	if (am_has_second_drive()) {
		size_t second = g_in_2;
		if (second == g_in) second = before;
		if (second >= disks_offered() || second == g_in) second = other_disk(g_in);  // the save disk was switched off
		if (second != g_in_2) {
			am_insert(1, nullptr);
			g_in_2 = second;
			g_changing_2 = true;
		}
	}
	g_changing = CHANGE_TIME;
}

// Beside the saves, for all games
std::string hard_disk_path() {
	const size_t at = g_disks_file.rfind('/');
	return at == std::string::npos ? "" : g_disks_file.substr(0, at) + "/Hard disk.hdf";
}

bool open_hard_disk() {
	const std::string path = hard_disk_path();
	if (am_hard_on() || path.empty()) return am_hard_on();
	const char* const wrong = am_hard_open(path.c_str());
	if (wrong) printf("amiga: %s: %s\n", path.c_str(), wrong);
	return !wrong;
}

void set_hard_disk(int mode) {
	g_hard = mode && open_hard_disk() ? mode : (int)HARD_OFF;
	if (!g_hard) am_hard_close();
	rm_settings_set(HARD_SETTING, g_hard);
}

void set_second_drive(bool there) {
	if (!there && am_has_second_drive()) am_insert(1, nullptr);
	am_second_drive(there);
	rm_settings_set(SECOND_SETTING, there);
}

bool set_fast_ram(bool there) {
	const bool ok = am_fast_ram(there);
	if (!ok) printf("amiga: no memory for the fast RAM\n");
	rm_settings_set(FAST_SETTING, am_fast != nullptr);
	return ok;
}

// As if the Amiga were switched off and on with the first disk in it
void switch_on() {
	take_disks_out();
	g_in = 0;
	g_in_2 = am_has_second_drive() ? other_disk(0) : NO_DISK;
	g_empty = g_hard == HARD_START;
	g_changing = 0;
	g_changing_2 = false;
	put_disks_in();
	am_switch_on();
	forget_picture();
	memset(g_keys, 0, sizeof(g_keys));
}

void stop() {
	if (g_running) {
		take_disks_out();
		save_disks();
		am_free();
	}
	am_hard_close();
	g_hard = HARD_OFF;
	g_running = false;
	for (Disk& d : g_disks) {
		rm_rom_free(&d.file);
		free(d.original);
	}
	g_disks.clear();
	g_save_disk = 0;
	g_empty_disk = NO_DISK;
	g_unsaved = false;
	free(g_frame_own);
	g_frame = g_frame_own = nullptr;
}

void keep_choice() {
	if (g_choice_file.empty()) return;
	if (!g_pinball && !g_offer_save_disk && g_hard == g_hard_default && !am_fast == !g_computer && !am_has_second_drive() &&
	    g_kickstart == g_kickstart_default) {
		remove(g_choice_file.c_str());
		return;
	}
	for (size_t i = 1; (i = g_choice_file.find('/', i)) != std::string::npos; i++)
		mkdir(g_choice_file.substr(0, i).c_str(), 0755);
	if (FILE* f = fopen(g_choice_file.c_str(), "w")) {
		if (g_pinball) fprintf(f, "pinball keys\n");
		if (g_offer_save_disk) fprintf(f, "save disk\n");
		if (am_has_second_drive()) fprintf(f, "second drive\n");
		// Only what isn't so anyway: the computer starts from the hard disk by itself once
		// there is a system on it
		if (g_hard != g_hard_default)
			fputs(g_hard == HARD_START ? "start from hard disk\n" : g_hard ? "hard disk\n" : "no hard disk\n", f);
		if (!am_fast != !g_computer) fputs(am_fast ? "fast ram\n" : "no fast ram\n", f);
		const uint32_t v = g_kickstarts[g_kickstart].version;
		if (g_kickstart != g_kickstart_default) fprintf(f, "kickstart %u.%u\n", (unsigned)(v >> 16), (unsigned)(v & 0xffff));
		fclose(f);
	}
}

void read_choice(const char* save_path) {
	g_choice_file = save_path ? save_path : "";
	if (save_path) g_choice_file = g_choice_file.substr(0, g_choice_file.rfind('.')) + ".cfg";
	g_pinball = g_offer_save_disk = false;
	bool second = false, fast = g_computer;
	struct stat there;
	g_hard_default = HARD_OFF;
	// The computer has the hard disk at once, if the player has one
	if (g_computer && !stat(hard_disk_path().c_str(), &there) && open_hard_disk())
		g_hard_default = am_hard_has_system() || g_disks.size() < 2 ? HARD_START : HARD_ON;
	int hard = g_hard_default;
	g_kickstart = g_kickstart_default;
	char line[32];
	if (FILE* f = g_choice_file.empty() ? nullptr : fopen(g_choice_file.c_str(), "r")) {
		while (fgets(line, sizeof(line), f)) {
			g_pinball |= !strncmp(line, "pinball keys", 12);
			g_offer_save_disk |= !strncmp(line, "save disk", 9);
			second |= !strncmp(line, "second drive", 12);
			fast |= !strncmp(line, "fast ram", 8);
			if (!strncmp(line, "no fast ram", 11)) fast = false;
			if (!strncmp(line, "no hard disk", 12)) hard = HARD_OFF;
			if (!strncmp(line, "hard disk", 9)) hard = HARD_ON;
			if (!strncmp(line, "start from hard disk", 20)) hard = HARD_START;
			unsigned v = 0, n = 0;
			if (sscanf(line, "kickstart %u.%u", &v, &n) == 2)
				for (size_t i = 0; i < g_kickstarts.size(); i++)
					if (g_kickstarts[i].version == (v << 16 | n)) g_kickstart = i;
		}
		fclose(f);
	}
	g_offer_save_disk = g_offer_save_disk && add_save_disk();
	rm_settings_set(CONTROLLER_SETTING, g_pinball);
	rm_settings_set(SAVE_DISK_SETTING, g_offer_save_disk);
	set_second_drive(second);
	set_hard_disk(hard);
	set_fast_ram(fast);
}

void configure(const char*) {
	static const int SPEEDS[] = {1, 2, 4};
	g_usb_speed = SPEEDS[std::clamp(rm_settings_get("input.mouse"), 0, 2)];
	g_layout = rm_settings_get("input.keyboard");
	if (!g_running) return;  // the setting is still the last game's
	g_select = g_start = {};  // they opened the menu that was just closed
	const bool pinball = rm_settings_get(CONTROLLER_SETTING) != 0;
	const bool save_disk = rm_settings_get(SAVE_DISK_SETTING) != 0 && add_save_disk();
	const bool second = rm_settings_get(SECOND_SETTING) != 0;
	const int hard = rm_settings_get(HARD_SETTING);
	const bool fast = rm_settings_get(FAST_SETTING) != 0;
	const size_t kickstart = std::min((size_t)rm_settings_get(KICKSTART_SETTING), g_kickstarts.size() - 1);
	bool start = false;
	if (pinball == g_pinball && save_disk == g_offer_save_disk && second == am_has_second_drive() && hard == g_hard &&
	    fast == (am_fast != nullptr) && kickstart == g_kickstart)
		return;
	g_pinball = pinball;
	g_offer_save_disk = save_disk;
	if (kickstart != g_kickstart) start = use_kickstart(kickstart);
	if (second != am_has_second_drive()) set_second_drive(second), start = true;
	if (hard != g_hard) {
		const int before = g_hard;
		set_hard_disk(hard);
		if (g_hard != before) start = true;
		else notice("NO HARD DISK");
	}
	if (fast != (am_fast != nullptr)) {
		if (set_fast_ram(fast)) start = true;
		else notice("NO FAST RAM");
	}
	if (start) switch_on();
	else if (am_has_second_drive() && g_in_2 == NO_DISK && !g_changing && (g_in_2 = other_disk(g_in)) != NO_DISK)
		am_insert(1, g_disks[g_in_2].file.data);  // the save disk is there now
	keep_choice();
}

// The computer's: the player's Workbench and other disks in /bios. Workbench is the first.
const char* load_workbench(const std::string& bios) {
	const size_t MOST = 7;  // with more there would be no room for the fast RAM
	const auto is_workbench = [](const std::string& name) { return strcasestr(name.c_str(), "workbench") != nullptr; };
	std::vector<std::string> files;
	if (DIR* d = opendir(bios.c_str())) {
		while (const dirent* e = readdir(d)) {
			const char* const dot = strrchr(e->d_name, '.');
			if (e->d_name[0] == '.' || !dot) continue;
			if (!strcasecmp(dot, ".adf") || !strcasecmp(dot, ".adz") || (!strcasecmp(dot, ".zip") && is_workbench(e->d_name)))
				files.push_back(e->d_name);
		}
		closedir(d);
	}
	std::sort(files.begin(), files.end(), [&](const std::string& a, const std::string& b) {
		return is_workbench(a) != is_workbench(b) ? is_workbench(a) : disk_before(a, b);
	});
	for (const std::string& name : files) {
		if (g_disks.size() >= MOST) break;
		// One that can't be used must not keep the others from it
		if (const char* const wrong = load_disks((bios + name).c_str())) printf("amiga: %s: %s\n", name.c_str(), wrong);
	}
	for (; g_disks.size() > MOST; g_disks.pop_back()) rm_rom_free(&g_disks.back().file);
	return add_empty_disk() ? nullptr : "Out of memory";
}

bool start_file(const char* path, uint32_t rate, const char* save_path, char* err, size_t cap) {
	stop();
	const std::string p = path;
	const size_t at = p.rfind("/roms/");
	const std::string bios = (at == std::string::npos ? std::string("/sdcard") : p.substr(0, at)) + "/bios/";
	g_computer = rm_is_basic(path);
	if (const char* wrong = g_computer ? load_workbench(bios) : load_disks(path)) {
		snprintf(err, cap, "%s", wrong);
		stop();
		return false;
	}
	g_disks_file = save_path ? save_path : "";
	if (!load_disks_file()) {
		snprintf(err, cap, "Can't read the game's saved disks");
		stop();
		return false;
	}
	if (!look_for_kickstarts(bios)) {
		snprintf(err, cap, "Needs the Amiga's Kickstart 1.3 on the card, in /bios");
		stop();
		return false;
	}
	if (g_computer) g_kickstart_default = g_kickstarts.size() - 1;  // the newest, which WHDLoad needs
	// Aligned to the board's cache lines, as the scaling hardware reads it from here
	const size_t size = (2 * AM_WIDTH * AM_LINES * 2 + 127) & ~127u;
	g_frame = g_frame_own = (uint16_t*)aligned_alloc(128, size);
	if (g_frame) memset(g_frame, 0, size);
	g_running = rate == AM_RATE && g_frame && am_init();
	if (!g_running) {
		snprintf(err, cap, "Out of memory");
		stop();
		return false;
	}
	read_choice(save_path);
	if (!use_kickstart(g_kickstart)) {
		snprintf(err, cap, "Can't read the Kickstart");
		stop();
		return false;
	}
	switch_on();
	g_format.w = AM_WIDTH;
	g_buttons = g_before = 0;
	g_mouse_mode = g_computer;
	g_f11 = g_print = false;
	g_speed = g_notice = g_usb_x = g_usb_y = 0;
	g_select = g_start = {};
	g_hard_used = false;
	memset(g_held, 0, sizeof(g_held));
	g_draw = true;
	return true;
}

// ---- Keys, joystick and mouse -------------------------------------------------------------

// The Amiga's key for each USB usage from 0x04, by its place on the keyboard; 0xff: none
const uint8_t KEYS[] = {
	0x20, 0x35, 0x33, 0x22, 0x12, 0x23, 0x24, 0x25, 0x17, 0x26, 0x27, 0x28, 0x37, 0x36, 0x18, 0x19,  // A to P
	0x10, 0x13, 0x21, 0x14, 0x16, 0x34, 0x11, 0x32, 0x15, 0x31,                                      // Q to Z
	0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a,                                      // 1 to 0
	0x44, 0x45, 0x41, 0x42, 0x40, 0x0b, 0x0c, 0x1a, 0x1b, 0x0d, 0x2b, 0x29, 0x2a, 0x00, 0x38, 0x39, 0x3a, 0x62,
	0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0xff, 0xff,  // F1 to F12
	0xff, 0xff, 0xff, 0x5f, 0xff, 0xff, 0x46, 0xff, 0xff,                    // Insert: Help
	0x4e, 0x4f, 0x4d, 0x4c,                                                  // right, left, down, up
	0xff, 0x5c, 0x5d, 0x4a, 0x5e, 0x43, 0x1d, 0x1e, 0x1f, 0x2d, 0x2e, 0x2f, 0x3d, 0x3e, 0x3f, 0x0f, 0x3c,
	0x30,  // beside the left Shift key
};
static_assert(sizeof(KEYS) == 0x64 - 0x04 + 1);
const uint8_t MODIFIERS[8] = {0x63, 0x60, 0x64, 0x66, 0x63, 0x61, 0x65, 0x67};

void hold(uint8_t* want, uint8_t key) {
	if (key < 128) want[key / 8] |= 1 << key % 8;
}

// With a German layout a key types what is printed on it, and programs take the Amiga's
// keyboard for an American one, as Kickstart 1.3 does. So '/' is Shift and 7 on the
// keyboard, but the key '/' without Shift on the Amiga. A key without a character, and
// every key of an American keyboard, is the one in the same place.
Key find_key(uint8_t u, uint8_t modifiers) {
	Key k = {u, (uint8_t)(u >= 4 && u - 4u < sizeof(KEYS) ? KEYS[u - 4] : 0xff), 0, 0, false};
	const bool main = (u >= 0x04 && u <= 0x27) || (u >= 0x2d && u <= 0x38) || u == 0x64;
	if (!g_layout || !main) return k;
	const bool shift = modifiers & 0x22, option = modifiers & (g_layout == 2 ? 0x44 : 0x40);
	if (!option) {  // what ASCII doesn't have
		switch (u) {
			case 0x34: k.key = 0x20, k.umlaut = true; return k;  // A, O and U umlaut
			case 0x33: k.key = 0x18, k.umlaut = true; return k;
			case 0x2f: k.key = 0x16, k.umlaut = true; return k;
			case 0x2d: if (!shift) { k.key = 0x21, k.alt = 1; return k; } break;  // sharp s: Alt and S
			case 0x2e: if (!shift) { k.key = 0x23, k.alt = 1; return k; } break;  // acute, for the next letter: Alt and F
			case 0x20: if (shift) { k.key = 0x21, k.alt = 1; return k; } break;   // paragraph: Shift, Alt and S
			case 0x35: if (shift) { k.key = 0x11, k.alt = 1; return k; } break;   // degree: Alt and W
		}
	}
	char c = rm_keyboard_char(u, modifiers, g_layout);
	if (c && option) k.alt = -1;  // it was only for the character
	const char plain = rm_keyboard_char(u, 0, g_layout);
	const bool letter = plain >= 'a' && plain <= 'z' && (!c || !option);  // also with Alt
	if (letter) c = plain;
	if (!c) return k;
	for (int s = 0; s < 2; s++)
		for (uint8_t a = 0x04; a <= 0x38; a++) {
			if (rm_keyboard_char(a, s ? 0x02 : 0, 0) != c) continue;
			k.key = KEYS[a - 4];
			if (!letter && shift != (s == 1)) k.shift = s ? 1 : -1;
			return k;
		}
	return k;
}

// The USB keyboard
void hold_keyboard(uint8_t* want, uint64_t kbd) {
	uint8_t mods = kbd >> 48;
	const uint8_t held = mods;
	if (g_layout == 1) mods &= ~0x40;  // Alt Gr is only for its characters
	Key now[6] = {};
	for (int i = 0; i < 6; i++) {
		const uint8_t u = kbd >> 8 * i;
		if (!u) continue;
		// A key that is down stays the same one when Shift is let go first
		const Key* const was = std::find_if(g_held, g_held + 6, [u](const Key& h) { return h.usage == u; });
		const bool pressed = was == g_held + 6;
		const Key k = now[i] = pressed ? find_key(u, held) : *was;
		if (pressed && k.umlaut && !(held & 0x44)) {  // two dots for the next letter: Alt and K
			am_key(0x64, true), am_key(0x27, true);
			am_key(0x27, false), am_key(0x64, false);
		}
		hold(want, k.key);
		if (k.shift < 0) mods &= ~0x22;
		if (k.shift > 0 && !(mods & 0x22)) mods |= 0x02;
		if (k.alt < 0) mods &= ~0x44;
		if (k.alt > 0 && !(mods & 0x44)) mods |= 0x04;
	}
	memcpy(g_held, now, sizeof(g_held));
	for (int i = 0; i < 8; i++)
		if (mods >> i & 1) hold(want, MODIFIERS[i]);
}

void press_keys(const uint8_t* want) {
	// Shift, Alt and the like (0x60 to 0x67) first: with them, a key pressed in the same
	// frame is another character
	for (int n = 0; n < 128; n++) {
		const int k = (n + 0x60) % 128;
		const uint8_t bit = 1 << k % 8;
		if ((want[k / 8] ^ g_keys[k / 8]) & bit) am_key(k, want[k / 8] & bit);
	}
	memcpy(g_keys, want, sizeof(g_keys));
}

bool picture_stands() {
	int still = 0;
	for (int n : g_strip_same) still += n >= 2;
	return still >= STRIPS - 1;  // one may blink
}

bool same_picture() {  // as when the player pressed something
	int same = 0;
	for (int n = 0; n < STRIPS; n++) same += g_strip[n] == g_strip_then[n];
	return same >= STRIPS - 1;
}

void look_for_disk_change(int width) {
	if ((disks_offered() < 2 && !g_in && !g_empty) || g_computer) return;
	const int i = g_strip_next;
	g_strip_next = (i + 1) % STRIPS;
	const uint32_t* p = (const uint32_t*)(g_frame + i * STRIP_LINES * width);
	const int lines = std::min<int>(STRIP_LINES, AM_LINES - i * STRIP_LINES);
	uint32_t sum = 1;
	for (int n = lines * width / 2; n > 0; n--) sum = (sum << 5 | sum >> 27) + *p++;
	g_strip_same[i] = sum == g_strip[i] ? g_strip_same[i] + 1 : 0;
	g_strip[i] = sum;

	g_heard = am_input_read() ? 100 : std::max(g_heard - 1, 0);
	g_rest = am_disk_reading() || am_disk_motor() || g_hard_used ? 0 : g_rest + 1;
	if (g_in_vain) g_in_vain--;
	if (g_changing) g_in_vain = 0;
	if (g_in_vain && !g_rest) g_looked = true;
	if (!g_in_vain || !g_heard || g_rest < 150 || g_notice > 2 || !picture_stands()) return;
	if ((g_tried != 3 && !g_looked) || !same_picture()) return;
	g_in_vain = 50;  // as long as it stays
	// Not "insert disk 2": the program may still need the one that is in.
	char disk[16] = "SAVE DISK";
	const unsigned games = (unsigned)(g_save_disk ? g_save_disk : g_disks.size());
	if (g_empty) snprintf(disk, sizeof(disk), "NO DISK");
	else if (!g_save_disk || g_in != g_save_disk) snprintf(disk, sizeof(disk), "DISK %u/%u", (unsigned)g_in + 1, games);
	snprintf(g_notice_text, sizeof(g_notice_text), "%s  %sL1: NEXT", disk, g_pinball ? "SELECT+" : "");
	g_notice = 2;
}

// The controller in a pinball game, which often listens only to the keyboard. Holds the
// keys and returns the buttons that stay what they are. With Select held, L and R do
// what they do in other games, since without it they are the flippers.
uint32_t pinball_keys(uint8_t* want, uint32_t b) {
	static const struct {
		uint32_t button;
		uint8_t alone, with_select;
	} PINBALL[] = {{RM_BTN_UP, 0x4c, 0x50},    {RM_BTN_RIGHT, 0x4e, 0x51}, {RM_BTN_DOWN, 0x4d, 0x52},
	               {RM_BTN_LEFT, 0x4f, 0x53},  {RM_BTN_A, 0x40, 0x54},     {RM_BTN_B, 0xff, 0x55},
	               {RM_BTN_X, 0xff, 0x56},     {RM_BTN_Y, 0xff, 0x57},     {RM_BTN_L, 0x60, 0xff},
	               {RM_BTN_R, 0x61, 0xff}};
	const bool select = b & RM_BTN_SELECT;
	// As the mouse, only the flippers are left
	const uint32_t mouse = g_mouse_mode ? RM_BTN_UP | RM_BTN_DOWN | RM_BTN_LEFT | RM_BTN_RIGHT | RM_BTN_A | RM_BTN_B : 0;
	for (const auto& k : PINBALL)
		if (b & k.button && (select || !(mouse & k.button))) hold(want, select ? k.with_select : k.alone);
	if (select) return b & (RM_BTN_L | RM_BTN_R);
	return b & (mouse | RM_BTN_B | RM_BTN_X | RM_BTN_Y);
}

// The same in other games: with Select held, the buttons are the digits, in the order of
// the Atari ST's, and with Start held F1 to F10. Games ask for a number from their manual,
// and for a saved game's name, and some open their menu with a function key.
uint32_t number_keys(uint8_t* want, uint32_t b) {
	static const uint32_t ORDER[] = {RM_BTN_UP, RM_BTN_RIGHT, RM_BTN_DOWN, RM_BTN_LEFT, RM_BTN_A,
	                                 RM_BTN_B,  RM_BTN_X,     RM_BTN_Y,    RM_BTN_L,    RM_BTN_R};
	if (!(b & (RM_BTN_SELECT | RM_BTN_START))) return b;
	for (int i = 0; i < 10; i++)
		if (b & ORDER[i]) hold(want, (uint8_t)((b & RM_BTN_SELECT ? 0x01 : 0x50) + i));
	return 0;
}

void controls() {
	uint8_t want[16] = {};
	const uint32_t b = g_pinball ? pinball_keys(want, g_buttons) : number_keys(want, g_buttons), pressed = b & ~g_before;
	g_before = b;
	bool f11 = false, print = false;
	const uint64_t kbd = g_kbd;
	for (int i = 0; i < 6; i++) {
		const uint8_t u = kbd >> 8 * i;
		f11 |= u == 0x44;
		print |= u == 0x46 || u == 0x4e;  // or Page Down: Apple keyboards have no Print Screen
	}
	hold_keyboard(want, kbd);
	if (pressed & RM_BTN_R || (f11 && !g_f11)) {
		g_mouse_mode = !g_mouse_mode;
		notice(g_mouse_mode ? "MOUSE" : "JOY");
	}
	if ((pressed & RM_BTN_L || (print && !g_print)) && (disks_offered() > 1 || g_in || g_empty)) {
		next_disk();
		char text[12];
		snprintf(text, sizeof(text), "DISK %u", (unsigned)g_in + 1);
		notice(g_save_disk && g_in == g_save_disk ? "SAVE DISK" : g_in == g_empty_disk ? "EMPTY DISK" : text);
	}
	if (g_changing && !--g_changing) {
		am_insert(0, g_disks[g_in].file.data);
		if (g_changing_2 && g_in_2 != NO_DISK) am_insert(1, g_disks[g_in_2].file.data);
		g_changing_2 = false;
	}
	g_f11 = f11;
	g_print = print;

	// The joystick and the mouse are in ports of their own, and many games want a
	// click before they start: as a joystick, B is the mouse's left button as well.
	int dx = 0, dy = 0;
	unsigned joystick = 0;
	bool left = false, right = false;
	if (g_mouse_mode) {
		const int x = !!(b & RM_BTN_RIGHT) - !!(b & RM_BTN_LEFT), y = !!(b & RM_BTN_DOWN) - !!(b & RM_BTN_UP);
		g_speed = x || y ? g_speed + 1 : 0;  // faster the longer it is held
		const int step = g_speed < 8 ? 1 : g_speed < 20 ? 2 : 4;
		dx = x * step;
		dy = y * step;
		left = b & RM_BTN_A;
		right = b & RM_BTN_B;
	} else {
		if (b & RM_BTN_UP) joystick |= AM_UP;
		if (b & RM_BTN_DOWN) joystick |= AM_DOWN;
		if (b & RM_BTN_LEFT) joystick |= AM_LEFT;
		if (b & RM_BTN_RIGHT) joystick |= AM_RIGHT;
		if (b & (RM_BTN_A | RM_BTN_B)) joystick |= AM_FIRE;
		left = b & RM_BTN_B;
	}
	am_joystick(joystick);
	const int most = 2 * 100 * 8;  // no more, or it would lag behind
	g_usb_x = std::clamp(g_usb_x + g_usb_dx.exchange(0) * g_usb_speed * 2, -most, most);
	g_usb_y = std::clamp(g_usb_y + g_usb_dy.exchange(0) * g_usb_speed * 2, -most, most);
	const int x = std::clamp(g_usb_x / 8, -100, 100), y = std::clamp(g_usb_y / 8, -100, 100);
	g_usb_x -= x * 8;
	g_usb_y -= y * 8;
	const uint8_t usb = g_usb_pressed.exchange(0) | g_usb_held;
	am_mouse(dx + x, dy + y, left || usb & 1, right || usb & 2);

	if (b & RM_BTN_X) hold(want, 0x40);       // space
	if (b & RM_BTN_Y) hold(want, 0x44);       // Return
	const uint32_t others = g_pinball ? RM_BTN_SELECT : ~(uint32_t)RM_BTN_START;
	if (g_start.key(g_buttons & RM_BTN_START, g_buttons & others)) hold(want, 0x50);  // F1
	if (g_select.key(g_buttons & RM_BTN_SELECT, g_buttons & ~(uint32_t)RM_BTN_SELECT)) hold(want, 0x45);  // Esc
	press_keys(want);

	bool held = joystick || dx || dy || left || right || usb;
	for (uint8_t w : want) held |= w != 0;
	if (held && !g_was_held && g_heard && picture_stands()) {
		if (!same_picture()) g_tried = 0;
		memcpy(g_strip_then, g_strip, sizeof(g_strip));
		g_tried |= (joystick & AM_FIRE ? 1 : 0) | (left || usb & 1 ? 2 : 0);
		g_in_vain = 600;
		g_rest = 1;
		g_looked = false;
	}
	g_was_held = held;
}

// What nothing else on the screen shows, for two seconds
void draw_notice() {
	static const struct {
		char c;
		uint8_t rows[7];  // 5 pixels each, the leftmost in bit 4
	} FONT[] = {
		{'1', {0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e}}, {'2', {0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f}},
		{'3', {0x1f, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0e}}, {'4', {0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02}},
		{'5', {0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e}}, {'6', {0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e}},
		{'7', {0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}}, {'8', {0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e}},
		{'9', {0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c}}, {'0', {0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e}},
		{'F', {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10}}, {'P', {0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10}},
		{'C', {0x0e, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0e}}, {'+', {0x00, 0x04, 0x04, 0x1f, 0x04, 0x04, 0x00}},
		{'A', {0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}}, {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0a, 0x04}},
		{'D', {0x1c, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1c}}, {'E', {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f}},
		{'I', {0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e}}, {'J', {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0c}},
		{'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}}, {'M', {0x11, 0x1b, 0x15, 0x15, 0x11, 0x11, 0x11}},
		{'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f}}, {':', {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00}},
		{'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}}, {'X', {0x11, 0x0a, 0x04, 0x04, 0x04, 0x0a, 0x11}},
		{'T', {0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}}, {'/', {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}},
		{'O', {0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}}, {'S', {0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e}},
		{'H', {0x11, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}}, {'R', {0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11}},
		{'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}}, {'Y', {0x11, 0x11, 0x0a, 0x04, 0x04, 0x04, 0x04}},
	};
	const int length = (int)strlen(g_notice_text), width = length * 6 + 5, wide = g_format.w / AM_WIDTH;
	for (int y = 0; y < 13; y++) {
		uint16_t* out = g_frame + (16 + y) * g_format.w + (AM_WIDTH - width) / 2 * wide;
		for (int x = 0; x < width; x++) {
			const int at = x - 3, row = y - 3;
			bool ink = false;
			if (at >= 0 && at / 6 < length && at % 6 < 5 && row >= 0 && row < 7)
				for (const auto& f : FONT)
					if (f.c == g_notice_text[at / 6]) ink = f.rows[row] >> (4 - at % 6) & 1;
			for (int i = 0; i < wide; i++) *out++ = ink ? 0xffff : 0x0000;
		}
	}
}

// ---- States ---------------------------------------------------------------------------

typedef struct {
	char magic[8];  // another one if the contents change
	uint32_t in, changing, mouse_mode;
	uint8_t keys[16];
} state_head_t;
// Behind it: the size of what follows about the disks, that (see put_disks), the
// machine, a write that was going on, the second drive, state_more_t, and the fast RAM.
// The first version has only the machine, the second ends with the write, the third with
// state_more_t.
const char MAGIC[8] = {'R', 'M', 'A', 'M', '0', '0', '0', '4'};
typedef struct {
	am_hard_t hard;
	int32_t in_2;  // -1: none
	uint32_t empty, changing_2, kickstart;
} state_more_t;
const size_t SECOND_SIZE = 6 * 4;  // am_state_second()

bool put(void* f, void* data, size_t n) {
	return ((StateFile*)f)->put(data, n);
}
bool get(void* f, void* data, size_t n) {
	return ((StateFile*)f)->get(data, n) == n;
}

size_t machine_size() {
	size_t size = 0;
	am_state([](void* n, void*, size_t k) { return *(size_t*)n += k, true; }, &size, false);
	return size;
}

bool state_save(const char* path) {
	if (!g_running || !path) return false;
	const std::string file = path, tmp = file + ".tmp";
	for (size_t i = 1; (i = file.find('/', i)) != std::string::npos; i++) mkdir(file.substr(0, i).c_str(), 0755);
	const auto from = std::chrono::steady_clock::now();
	StateFile out(tmp.c_str(), true);
	if (!out.is_open()) return false;
	state_head_t head = {};
	memcpy(head.magic, MAGIC, sizeof(MAGIC));
	head.in = (uint32_t)g_in;
	head.changing = (uint32_t)g_changing;
	head.mouse_mode = g_mouse_mode;
	memcpy(head.keys, g_keys, sizeof(g_keys));
	state_more_t more = {};
	more.in_2 = g_in_2 == NO_DISK ? -1 : (int32_t)g_in_2;
	more.empty = g_empty;
	more.changing_2 = g_changing_2;
	more.kickstart = g_kickstarts[g_kickstart].version;
	uint32_t disks = disks_size();
	bool ok = am_hard_state(&more.hard) && put(&out, &head, sizeof(head)) && put(&out, &disks, 4) && put_disks(&out) && am_state(put, &out, false) &&
	          am_state_writing(put, &out, false) && am_state_second(put, &out, false) && put(&out, &more, sizeof(more)) &&
	          am_state_fast(put, &out, false);
	const size_t size = out.tell();
	ok = out.close() && ok;
	if (!ok) return remove(tmp.c_str()), false;
	remove(path);  // FAT's rename won't overwrite
	ok = rename(tmp.c_str(), path) == 0;
	if (ok) printf("amiga: state of %u KB saved in %d ms\n", (unsigned)(size / 1024), ms_since(from));
	return ok;
}

bool state_load(const char* path) {
	struct stat s;
	if (!g_running || !path || stat(path, &s)) return false;
	const auto from = std::chrono::steady_clock::now();
	StateFile in(path, false);
	state_head_t head;
	// What isn't a whole state leaves the game as it is
	if (!in.is_open() || !get(&in, &head, sizeof(head)) || head.changing > (uint32_t)CHANGE_TIME)
		return false;
	const int version = head.magic[7] - '0';
	if (memcmp(head.magic, MAGIC, 7) || version < 1 || version > 4) return false;
	const bool first = version == 1;
	uint32_t disks = 0;
	if (!first && !get(&in, &disks, 4)) return false;
	const size_t at = in.tell(), rest = machine_size();
	std::vector<size_t> places;
	if (disks > (size_t)s.st_size || (size_t)s.st_size < at + disks + rest || !get_disks(&in, at + disks, false, &places)) return false;
	size_t writing = 0;
	if (!first) {  // it says itself how long it is
		int32_t v[3];
		in.seek(at + disks + rest);
		if (!get(&in, v, sizeof(v))) return false;
		writing = sizeof(v) + (v[1] ? AM_TRACK_WORDS * 2 : 0);
	}
	int32_t second[SECOND_SIZE / 4] = {};
	state_more_t more = {};
	more.in_2 = -1;
	size_t end = at + disks + rest + writing;
	if (version >= 3) {
		in.seek(end);
		if (!get(&in, second, sizeof(second)) || !get(&in, &more, sizeof(more))) return false;
		end += sizeof(second) + sizeof(more);
	}
	am_fast_t fast = {};
	if (version >= 4) {
		if (!get(&in, &fast, sizeof(fast))) return false;
		end += sizeof(fast);
		for (const uint8_t b : fast.pages) end += (size_t)__builtin_popcount(b) * AM_FAST_PAGE;
	}
	// The disks in /bios may be others by now, and what AmigaDOS has in memory of one must
	// not get to another. A game's disk is the one in the same place, also if it has changed.
	const auto place = [&places](size_t i) { return i < places.size() && (g_computer || places[i] != NO_DISK) ? places[i] : i; };
	const size_t first_disk = place(head.in), second_disk = more.in_2 < 0 ? NO_DISK : place((size_t)more.in_2);
	if ((size_t)s.st_size != end || more.in_2 < -1 || first_disk >= g_disks.size() || second_disk == first_disk ||
	    (more.in_2 >= 0 && second_disk >= g_disks.size()))
		return false;
	// AmigaDOS in the state knows the hard disk, so it has to be there
	if (more.hard.on && !open_hard_disk()) return false;
	if (!set_fast_ram(fast.on)) {
		if (!g_hard) am_hard_close();
		return false;
	}
	take_disks_out();
	set_hard_disk(!more.hard.on ? HARD_OFF : g_hard ? g_hard : HARD_ON);
	set_second_drive(second[0]);
	// Before the third version 1.3 was always used if it was there
	const uint32_t kickstart = version < 3 ? KICKSTART_13 : more.kickstart;
	for (size_t i = 0; i < g_kickstarts.size(); i++)
		if (g_kickstarts[i].version == kickstart && i != g_kickstart) use_kickstart(i);
	for (Disk& d : g_disks) {
		if (d.original) memcpy(d.file.data, d.original, AM_DISK_SIZE);
		memset(d.written, 0, sizeof(d.written));
	}
	g_unsaved = false;  // the .sav file stays until the program writes again
	in.seek(at);
	bool ok = get_disks(&in, at + disks, true);
	g_in = first_disk;
	g_in_2 = second_disk;
	g_empty = more.empty;
	g_changing = (int)head.changing;
	g_changing_2 = more.changing_2;
	put_disks_in();
	ok = ok && am_state(get, &in, true) && (first || am_state_writing(get, &in, true)) &&
	     (version < 3 || am_state_second(get, &in, true));
	if (ok && version >= 4) ok = get(&in, &more, sizeof(more)) && am_state_fast(get, &in, true);
	if (!ok) am_reset();  // half of a state is none
	forget_picture();
	g_mouse_mode = head.mouse_mode & 1;
	if (ok) memcpy(g_keys, head.keys, sizeof(g_keys));  // the ones let go since are released
	else memset(g_keys, 0, sizeof(g_keys));
	g_speed = g_notice = g_usb_x = g_usb_y = 0;
	if (ok && am_hard_set_state(&more.hard)) notice("HARD DISK IS READ ONLY");
	if (ok) printf("amiga: state loaded in %d ms\n", ms_since(from));
	return ok;
}

const char* info() {
	static char text[48];
	if (g_empty) return "Amiga 500, hard disk";
	if (g_save_disk && g_in == g_save_disk) return "Amiga 500, save disk";
	snprintf(text, sizeof(text), "Amiga 500, disk %u of %u", (unsigned)g_in + 1,
	         (unsigned)(g_save_disk ? g_save_disk : g_disks.size()));
	return text;
}

const rm_machine_t g_machine = {
	"Amiga",
	AM_WIDTH,
	AM_LINES,
	3546895.0 / (227 * 313),  // color clocks in a PAL picture without interlace
	nullptr,                  // start: start_file instead
	stop,
	[](uint32_t b) { g_buttons = b; },
	[]() {
		if (!g_running) return;
		controls();
		const int w = am_frame(g_draw ? g_frame : nullptr);
		g_hard_used = am_hard_used();
		g_disk_rest = am_disk_reading() || g_hard_used ? 0 : g_disk_rest + 1;
		if (g_draw) {  // else the last picture is still there
			g_format.w = (uint16_t)w;
			look_for_disk_change(w);
		}
		if (g_notice) {
			g_notice--;
			if (g_draw) draw_notice();
		}
	},
	[]() -> const uint16_t* { return g_frame; },
	[](int16_t* out, uint32_t cap) -> uint32_t { return g_running ? (uint32_t)am_sound(out, (int)cap) : 0; },
	[]() { return true; },              // has_battery: the disks
	[]() {
		if (!g_running) return false;
		const bool hard = am_hard_sync();
		return save_disks() || hard;
	},
	state_save,
	state_load,
	[]() {
		if (!g_running) return;
		if (g_hard == HARD_START) {  // it is to start from it again
			am_insert(0, nullptr);
			g_empty = true;
			if (g_changing && g_changing_2 && g_in_2 != NO_DISK) am_insert(1, g_disks[g_in_2].file.data);
			g_changing = 0;
			g_changing_2 = false;
		}
		am_reset();
	},
	info,
	configure,
	[]() -> const rm_video_format_t* { return &g_format; },
	start_file,
	[](bool skip) { g_draw = !skip; },
	nullptr,  // state_load_error
	nullptr,  // program_save
	nullptr,  // program_ext
	nullptr,  // frame_1bit
	// Not while it loads or writes. Some games never stop the motor.
	[]() { return !g_running || (g_disk_rest > 50 && !am_disk_motor()) || g_disk_rest > 250; },
	[](uint16_t* buffer) { g_frame = buffer; },
};

}  // namespace

const rm_machine_t* rm_amiga_machine(void) {
	return &g_machine;
}

bool am_disk_write(int drive, int track) {
	if (!about_to_write(&g_disks[drive ? g_in_2 : g_in], track)) return false;
	g_unsaved = true;
	return true;
}

void rm_amiga_keyboard(uint8_t modifiers, const uint8_t u[6]) {
	uint64_t k = (uint64_t)modifiers << 48;
	for (int i = 0; i < 6; i++) k |= (uint64_t)u[i] << (8 * i);
	g_kbd = k;
}

void rm_amiga_mouse(int dx, int dy, uint8_t buttons) {
	g_usb_dx += dx;
	g_usb_dy += dy;
	g_usb_held = buttons;
	g_usb_pressed |= buttons;
}

void rm_amiga_mouse_forget(void) {
	g_usb_dx = g_usb_dy = 0;
	g_usb_held = g_usb_pressed = 0;
}
