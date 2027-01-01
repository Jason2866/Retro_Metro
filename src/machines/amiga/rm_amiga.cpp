// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

#include "machines/amiga/rm_amiga.h"

#include <dirent.h>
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
#include "machines/amiga/am.h"
#include "machines/rm_state_file.h"
#include "rom/rm_rom_loader.h"
#include "settings/rm_settings.h"

namespace {

const size_t KICKSTART_SIZE = 256 * 1024;
const uint32_t KICKSTART_13 = 0xc4f0f55f;  // CRC-32 of 1.3, revision 34.5
const size_t MAX_DISKS = 6;
const int CHANGE_TIME = 75;  // frames that the drive is empty

bool g_running, g_draw = true;
bool g_mouse_mode;         // the controller is the mouse, not the joystick
bool g_f11, g_print;       // held
uint32_t g_buttons, g_before;
int g_speed;
std::vector<rm_rom_t> g_disks;
size_t g_in;    // the one in the drive
int g_changing;  // frames until it is there: some programs must see the drive empty first
uint16_t* g_frame;
rm_video_format_t g_format = {AM_WIDTH, AM_LINES, 4, 3, 0, 0, 0, 0};
std::atomic<uint64_t> g_kbd;  // usages 0-5 and the modifiers, a byte each: one whole report
uint8_t g_keys[16];           // held, a bit for each of the Amiga's keys
std::atomic<int> g_usb_dx, g_usb_dy;
std::atomic<uint8_t> g_usb_held, g_usb_pressed;  // pressed: since the last frame
int g_usb_x, g_usb_y;  // moved and not yet told to the Amiga, in 1/8 of its steps
int g_usb_speed = 2;
char g_notice_text[20];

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

// ---- Files ----------------------------------------------------------------------------

const char* add_disk(rm_rom_t* f) {
	if (f->size != AM_DISK_SIZE) {
		rm_rom_free(f);
		return "Not an Amiga disk of 880 KB";
	}
	g_disks.push_back(*f);
	return nullptr;
}

const char* load_disks(const char* path) {
	std::vector<std::string> names;
	const char* dot = strrchr(path, '.');
	if (dot && !strcasecmp(dot, ".zip"))
		rm_rom_list_zip_paths(path, [](const char* m, void* v) {
			const char* e = strrchr(m, '.');
			if (e && !strcasecmp(e, ".adf")) ((std::vector<std::string>*)v)->push_back(m);
		}, &names);
	std::sort(names.begin(), names.end());
	const size_t max = 2 * AM_DISK_SIZE;
	rm_rom_t f;
	if (names.empty()) {
		const rm_rom_status_t st = rm_rom_load(path, rm_system_by_id("amiga"), max, &f);
		return st == RM_ROM_OK ? add_disk(&f) : rm_rom_status_str(st);
	}
	for (const std::string& n : names) {
		if (g_disks.size() >= MAX_DISKS) break;
		const rm_rom_status_t st = rm_rom_load_member(path, n.c_str(), max, &f);
		const char* wrong = st == RM_ROM_OK ? add_disk(&f) : rm_rom_status_str(st);
		if (wrong) return wrong;
	}
	return nullptr;
}

// Kickstart 1.3 under any name; without it, another one of its size.
bool load_kickstart(const std::string& bios, rm_rom_t* rom) {
	*rom = {};
	DIR* d = opendir(bios.c_str());
	if (!d) return false;
	std::vector<std::string> files;
	while (const dirent* e = readdir(d))
		if (e->d_name[0] != '.') files.push_back(bios + e->d_name);
	closedir(d);
	for (const std::string& path : files) {
		struct stat s;
		if (stat(path.c_str(), &s) || (size_t)s.st_size != KICKSTART_SIZE) continue;
		rm_rom_t f = {};
		FILE* in = fopen(path.c_str(), "rb");
		if (!in) continue;
		f.data = (uint8_t*)malloc(KICKSTART_SIZE);
		const bool ok = f.data && fread(f.data, 1, KICKSTART_SIZE, in) == KICKSTART_SIZE;
		fclose(in);
		// All of them begin so; a TOS for the STE has the same size
		if (!ok || f.data[0] != 0x11 || f.data[1] != 0x11 || f.data[2] != 0x4e || f.data[3] != 0xf9) {
			free(f.data);
			continue;
		}
		f.size = KICKSTART_SIZE;
		f.crc32 = 0xffffffff;
		for (size_t i = 0; i < KICKSTART_SIZE; i++) {
			f.crc32 ^= f.data[i];
			for (int b = 0; b < 8; b++) f.crc32 = f.crc32 >> 1 ^ (f.crc32 & 1 ? 0xedb88320 : 0);
		}
		f.crc32 = ~f.crc32;
		free(rom->data);
		*rom = f;
		if (f.crc32 == KICKSTART_13) break;
	}
	return rom->data;
}

void stop() {
	if (g_running) am_free();
	g_running = false;
	for (rm_rom_t& d : g_disks) rm_rom_free(&d);
	g_disks.clear();
	free(g_frame);
	g_frame = nullptr;
}

void configure(const char*) {
	static const int SPEEDS[] = {1, 2, 4};
	g_usb_speed = SPEEDS[std::clamp(rm_settings_get("input.mouse"), 0, 2)];
}

bool start_file(const char* path, uint32_t rate, const char*, char* err, size_t cap) {
	stop();
	if (const char* wrong = load_disks(path)) {
		snprintf(err, cap, "%s", wrong);
		stop();
		return false;
	}
	const std::string p = path;
	const size_t at = p.rfind("/roms/");
	rm_rom_t kickstart;
	if (!load_kickstart((at == std::string::npos ? std::string("/sdcard") : p.substr(0, at)) + "/bios/", &kickstart)) {
		snprintf(err, cap, "Needs the Amiga's Kickstart 1.3 (256 KB) on the card, in /bios");
		stop();
		return false;
	}
	g_frame = (uint16_t*)calloc(2 * AM_WIDTH * AM_LINES, 2);
	g_running = rate == AM_RATE && g_frame && am_init(kickstart.data, kickstart.size);
	free(kickstart.data);
	if (!g_running) {
		snprintf(err, cap, "Out of memory");
		stop();
		return false;
	}
	am_insert(g_disks[g_in = 0].data);
	forget_picture();
	g_format.w = AM_WIDTH;
	g_buttons = g_before = 0;
	g_mouse_mode = g_f11 = g_print = false;
	g_speed = g_notice = g_changing = g_usb_x = g_usb_y = 0;
	memset(g_keys, 0, sizeof(g_keys));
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

void press_keys(const uint8_t* want) {
	for (int k = 0; k < 128; k++) {
		const uint8_t bit = 1 << k % 8;
		if ((want[k / 8] ^ g_keys[k / 8]) & bit) am_key(k, want[k / 8] & bit);
	}
	memcpy(g_keys, want, sizeof(g_keys));
}

void notice(const char* text) {
	snprintf(g_notice_text, sizeof(g_notice_text), "%s", text);
	g_notice = 100;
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
	if (g_disks.size() < 2) return;
	const int i = g_strip_next;
	g_strip_next = (i + 1) % STRIPS;
	const uint32_t* p = (const uint32_t*)(g_frame + i * STRIP_LINES * width);
	const int lines = std::min<int>(STRIP_LINES, AM_LINES - i * STRIP_LINES);
	uint32_t sum = 1;
	for (int n = lines * width / 2; n > 0; n--) sum = (sum << 5 | sum >> 27) + *p++;
	g_strip_same[i] = sum == g_strip[i] ? g_strip_same[i] + 1 : 0;
	g_strip[i] = sum;

	g_heard = am_input_read() ? 100 : std::max(g_heard - 1, 0);
	g_rest = am_disk_reading() || am_disk_motor() ? 0 : g_rest + 1;
	if (g_in_vain) g_in_vain--;
	if (g_changing) g_in_vain = 0;
	if (g_in_vain && !g_rest) g_looked = true;
	if (!g_in_vain || !g_heard || g_rest < 150 || g_notice > 2 || !picture_stands()) return;
	if ((g_tried != 3 && !g_looked) || !same_picture()) return;
	g_in_vain = 50;  // as long as it stays
	// Not "insert disk 2": the program may still need the one that is in.
	snprintf(g_notice_text, sizeof(g_notice_text), "DISK %u/%u  L1: NEXT", (unsigned)g_in + 1, (unsigned)g_disks.size());
	g_notice = 2;
}

void controls() {
	const uint32_t b = g_buttons, pressed = b & ~g_before;
	g_before = b;
	uint8_t want[16] = {};
	bool f11 = false, print = false;
	const uint64_t kbd = g_kbd;
	for (int i = 0; i < 6; i++) {
		const uint8_t u = kbd >> 8 * i;
		f11 |= u == 0x44;
		print |= u == 0x46;
		if (u >= 4 && u - 4u < sizeof(KEYS)) hold(want, KEYS[u - 4]);
	}
	for (int i = 0; i < 8; i++)
		if (kbd >> (48 + i) & 1) hold(want, MODIFIERS[i]);
	if (pressed & RM_BTN_R || (f11 && !g_f11)) {
		g_mouse_mode = !g_mouse_mode;
		notice(g_mouse_mode ? "MOUSE" : "JOY");
	}
	if ((pressed & RM_BTN_L || (print && !g_print)) && g_disks.size() > 1) {
		g_in = (g_in + 1) % g_disks.size();
		am_insert(nullptr);
		g_changing = CHANGE_TIME;
		const char text[] = {'D', 'I', 'S', 'K', ' ', (char)('1' + g_in), 0};
		notice(text);
	}
	if (g_changing && !--g_changing) am_insert(g_disks[g_in].data);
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
	if (b & RM_BTN_START) hold(want, 0x50);   // F1
	if (b & RM_BTN_SELECT) hold(want, 0x45);  // Esc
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
		{'D', {0x1c, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1c}}, {'E', {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f}},
		{'I', {0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e}}, {'J', {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0c}},
		{'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}}, {'M', {0x11, 0x1b, 0x15, 0x15, 0x11, 0x11, 0x11}},
		{'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f}}, {':', {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00}},
		{'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}}, {'X', {0x11, 0x0a, 0x04, 0x04, 0x04, 0x0a, 0x11}},
		{'T', {0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}}, {'/', {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}},
		{'O', {0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}}, {'S', {0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e}},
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
const char MAGIC[8] = {'R', 'M', 'A', 'M', '0', '0', '0', '1'};

bool put(void* f, void* data, size_t n) {
	return ((StateFile*)f)->put(data, n);
}
bool get(void* f, void* data, size_t n) {
	return ((StateFile*)f)->get(data, n) == n;
}

size_t state_size() {
	size_t size = sizeof(state_head_t);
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
	bool ok = put(&out, &head, sizeof(head)) && am_state(put, &out, false);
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
	// What isn't a whole state leaves the game as it is
	if (!g_running || !path || stat(path, &s) || (size_t)s.st_size != state_size()) return false;
	const auto from = std::chrono::steady_clock::now();
	StateFile in(path, false);
	state_head_t head;
	if (!in.is_open() || !get(&in, &head, sizeof(head)) || memcmp(head.magic, MAGIC, sizeof(MAGIC)) ||
	    head.in >= g_disks.size() || head.changing > (uint32_t)CHANGE_TIME)
		return false;
	g_in = head.in;
	g_changing = (int)head.changing;
	am_insert(g_changing ? nullptr : g_disks[g_in].data);
	const bool ok = am_state(get, &in, true);
	if (!ok) am_reset();  // half of a state is none
	forget_picture();
	g_mouse_mode = head.mouse_mode & 1;
	if (ok) memcpy(g_keys, head.keys, sizeof(g_keys));  // the ones let go since are released
	else memset(g_keys, 0, sizeof(g_keys));
	g_speed = g_notice = g_usb_x = g_usb_y = 0;
	if (ok) printf("amiga: state loaded in %d ms\n", ms_since(from));
	return ok;
}

const char* info() {
	static char text[48];
	snprintf(text, sizeof(text), "Amiga 500, disk %u of %u", (unsigned)g_in + 1, (unsigned)g_disks.size());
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
	[]() { return false; },             // has_battery
	[]() { return false; },             // save
	state_save,
	state_load,
	[]() {
		if (g_running) am_reset();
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
	nullptr,  // may_save
};

}  // namespace

const rm_machine_t* rm_amiga_machine(void) {
	return &g_machine;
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
