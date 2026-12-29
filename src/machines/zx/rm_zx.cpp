// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "machines/zx/rm_zx.h"

#include <ctype.h>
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
#include "machines/zx/core/zx_core.h"
#include "rom/rm_rom_loader.h"

extern rm_machine_t g_zx_machine;

namespace {

using namespace zx;

const size_t MAX_FILE = 8 * 1024 * 1024;
// Emulated frames a frame while a tape loads; all but the last are not drawn.
// More than the board can do in 20 ms, on purpose: it then loads as fast as it
// can, and the picture stutters until the game is in.
const int TURBO = 10;

bool g_running;
rm_rom_t g_file;  // the tape or snapshot; the core reads the tape in place
Snapshot::Kind g_snap;
uint32_t g_rate;
bool g_silent;  // this frame was a fast one
bool g_skip_video;  // the frame won't be shown: the game is catching up
uint32_t g_buttons;
std::atomic<uint32_t> g_kbd_lo, g_kbd_hi;  // usages 0-3; usages 4-5 and the modifiers
const char* g_state_error;

// ---- The keyboard ------------------------------------------------------------------

// A key: half row * 8 + bit. Rows as the Z80 sees them, A8 to A15.
enum : uint8_t {
	K_CAPS = 0 * 8, K_Z, K_X, K_C, K_V,
	K_A = 1 * 8, K_S, K_D, K_F, K_G,
	K_Q = 2 * 8, K_W, K_E, K_R, K_T,
	K_1 = 3 * 8, K_2, K_3, K_4, K_5,
	K_0 = 4 * 8, K_9, K_8, K_7, K_6,
	K_P = 5 * 8, K_O, K_I, K_U, K_Y,
	K_ENTER = 6 * 8, K_L, K_K, K_J, K_H,
	K_SPACE = 7 * 8, K_SYM, K_M, K_N, K_B,
	K_NONE = 0xff,
};

const uint8_t LETTERS[26] = {K_A, K_B, K_C, K_D, K_E, K_F, K_G, K_H, K_I, K_J, K_K, K_L, K_M,
                             K_N, K_O, K_P, K_Q, K_R, K_S, K_T, K_U, K_V, K_W, K_X, K_Y, K_Z};
const uint8_t DIGITS[10] = {K_1, K_2, K_3, K_4, K_5, K_6, K_7, K_8, K_9, K_0};

void press(uint8_t* rows, uint8_t key) {
	if (key != K_NONE) rows[key >> 3] &= (uint8_t) ~(1u << (key & 7));
}

// One USB HID keyboard usage: a Spectrum key, some with a shift.
void press_usage(uint8_t* rows, uint8_t u) {
	if (u >= 0x04 && u <= 0x1d) return press(rows, LETTERS[u - 0x04]);
	if (u >= 0x1e && u <= 0x27) return press(rows, DIGITS[u - 0x1e]);
	if (u >= 0x59 && u <= 0x62) return press(rows, DIGITS[u - 0x59]);  // keypad
	static const struct {
		uint8_t usage, shift, key;
	} OTHER[] = {
		{0x28, K_NONE, K_ENTER}, {0x58, K_NONE, K_ENTER}, {0x2c, K_NONE, K_SPACE},
		{0x29, K_CAPS, K_SPACE},  // Esc: BREAK
		{0x2a, K_CAPS, K_0},      // Backspace: DELETE
		{0x2b, K_CAPS, K_SYM},    // Tab: extended mode
		{0x39, K_CAPS, K_2},      // Caps Lock
		{0x2d, K_SYM, K_J},      {0x2e, K_SYM, K_L},      {0x33, K_SYM, K_O},      {0x34, K_SYM, K_7},   // - = ; '
		{0x36, K_SYM, K_N},      {0x37, K_SYM, K_M},      {0x38, K_SYM, K_V},                            // , . /
	};
	for (const auto& o : OTHER)
		if (o.usage == u) {
			press(rows, o.shift);
			press(rows, o.key);
		}
}

void press_buttons(uint8_t* rows, uint8_t* stick, uint32_t b) {
	static const uint32_t ORDER[] = {RM_BTN_UP, RM_BTN_RIGHT, RM_BTN_DOWN, RM_BTN_LEFT, RM_BTN_A,
	                                 RM_BTN_B,  RM_BTN_X,     RM_BTN_Y,    RM_BTN_L,    RM_BTN_R};
	*stick = 0;
	if (b & RM_BTN_SELECT) {  // the digits: 1 2 3 4 around the D-pad, A 5, B 6, X 7, Y 8, L 9, R 0
		for (int i = 0; i < 10; i++)
			if (b & ORDER[i]) press(rows, DIGITS[i]);
		return;
	}
	if ((b & RM_BTN_L) && (b & RM_BTN_R)) {  // the letters that menus ask for most, and Q A O P
		static const uint8_t LETTER[] = {K_Q, K_P, K_A, K_O, K_Y, K_N, K_J, K_K};  // in ORDER
		for (int i = 0; i < 8; i++)
			if (b & ORDER[i]) press(rows, LETTER[i]);
		if (b & RM_BTN_START) press(rows, K_S);
		return;
	}
	if (b & RM_BTN_RIGHT) *stick |= 0x01;
	if (b & RM_BTN_LEFT) *stick |= 0x02;
	if (b & RM_BTN_DOWN) *stick |= 0x04;
	if (b & RM_BTN_UP) *stick |= 0x08;
	if (b & RM_BTN_A) *stick |= 0x10;
	if (b & RM_BTN_B) press(rows, K_SPACE);
	if (b & RM_BTN_START) press(rows, K_ENTER);
	if (b & RM_BTN_X) press(rows, K_3);
	if (b & RM_BTN_Y) press(rows, K_0);
	if (b & RM_BTN_L) press(rows, K_1);
	if (b & RM_BTN_R) press(rows, K_2);
}

// ---- Typing LOAD "" after the start ---------------------------------------------------

struct Stroke {
	uint8_t shift, key;
};
const Stroke TYPE_48[] = {{K_NONE, K_J}, {K_SYM, K_P}, {K_SYM, K_P}, {K_NONE, K_ENTER}};
const Stroke TYPE_128[] = {{K_NONE, K_ENTER}};  // the menu's first line, Tape Loader
const int BOOT_48 = 100, BOOT_128 = 150;        // frames until the ROM listens
const int KEY_DOWN = 6, KEY_TIME = 14;

int32_t g_type = -1;  // frames since the start; -1: done

void type_keys(uint8_t* rows) {
	const int boot = Z80Ops::is128 ? BOOT_128 : BOOT_48;
	const Stroke* s = Z80Ops::is128 ? TYPE_128 : TYPE_48;
	const int n = Z80Ops::is128 ? 1 : 4;
	const int t = g_type++ - boot;
	if (t < 0) return;
	if (t >= n * KEY_TIME) {
		g_type = -1;
		return;
	}
	if (t % KEY_TIME < KEY_DOWN) {
		press(rows, s[t / KEY_TIME].shift);
		press(rows, s[t / KEY_TIME].key);
	}
}

// One emulated frame's keys
void set_keys() {
	uint8_t rows[8], stick;
	memset(rows, 0xff, sizeof(rows));
	if (g_type >= 0) {
		type_keys(rows);
		stick = 0;
	} else {
		press_buttons(rows, &stick, g_buttons);
		const uint32_t lo = g_kbd_lo.load(), hi = g_kbd_hi.load();
		for (int i = 0; i < 6; i++) {
			const uint8_t u = (uint8_t)(i < 4 ? lo >> (8 * i) : hi >> (8 * (i - 4)));
			if (u >= 0x4f && u <= 0x52) stick |= 1u << (u - 0x4f);  // arrows: right, left, down, up
			else press_usage(rows, u);
		}
		const uint8_t mod = (uint8_t)(hi >> 16);
		if (mod & 0x22) press(rows, K_CAPS);  // Shift
		if (mod & 0x11) press(rows, K_SYM);   // Ctrl
		if (mod & 0x44) stick |= 0x10;        // Alt: the joystick's button
	}
	memcpy(Ports::port, rows, sizeof(rows));
	Ports::kempston = stick;
}

// ---- Files ---------------------------------------------------------------------------

bool read_rom(const std::string& dir, const char* const* names, size_t size) {
	for (; *names; names++) {
		FILE* f = fopen((dir + *names).c_str(), "rb");
		if (!f) continue;
		bool ok = true;
		for (size_t i = 0; i * MEM_PG_SZ < size && ok; i++) ok = fread(MemESP::rom[i], 1, MEM_PG_SZ, f) == MEM_PG_SZ;
		ok = ok && fgetc(f) == EOF;
		fclose(f);
		if (ok) return true;
	}
	return false;
}

// How much of a tape's file name comes before "Side A", "Side 1", "Part 1"
// and the like; 0: it isn't one of several.
size_t side_prefix(const char* name) {
	for (const char* p = name; *p; p++) {
		if (p != name && isalnum((unsigned char)p[-1])) continue;
		for (const char* w : {"side", "part", "tape"})
			if (!strncasecmp(p, w, 4) && p[4] && !isalpha((unsigned char)p[4]) && isalnum((unsigned char)p[5]) &&
			    !isalpha((unsigned char)p[6]))
				return (size_t)(p - name) + 4;
	}
	return 0;
}

// A zip with a game's tape sides as separate files: joined into one tape, in
// the order of their names. Otherwise g_file stays as it is.
void join_sides(const char* zip) {
	const size_t n = side_prefix(g_file.name);
	const char* ext = strrchr(g_file.name, '.');
	if (!n || !ext) return;
	const bool tzx = !strcasecmp(ext, ".tzx");
	if (!tzx && strcasecmp(ext, ".tap")) return;

	std::vector<std::string> names;
	rm_rom_list_zip(zip, [](const char* m, void* v) { ((std::vector<std::string>*)v)->push_back(m); }, &names);
	std::sort(names.begin(), names.end());
	names.erase(std::unique(names.begin(), names.end()), names.end());

	uint8_t* all = nullptr;
	size_t size = 0;
	int sides = 0;
	for (const std::string& m : names) {
		const char* e = strrchr(m.c_str(), '.');
		if (!e || strcasecmp(e, ext) || side_prefix(m.c_str()) != n || strncasecmp(m.c_str(), g_file.name, n)) continue;
		rm_rom_t side;
		if (rm_rom_load_member(zip, m.c_str(), MAX_FILE, &side) != RM_ROM_OK) continue;
		const size_t skip = tzx && sides ? 10 : 0;  // the .tzx header, once
		uint8_t* p = side.size > skip && size + side.size <= MAX_FILE ? (uint8_t*)realloc(all, size + side.size - skip) : nullptr;
		if (p) {
			all = p;
			memcpy(all + size, side.data + skip, side.size - skip);
			size += side.size - skip;
			sides++;
		}
		rm_rom_free(&side);
	}
	if (sides < 2) return free(all);
	rm_rom_t joined = g_file;
	joined.data = all;
	joined.size = size;
	rm_rom_free(&g_file);
	g_file = joined;
}

// <card>/bios/ of the card the game is on
std::string bios_dir(const char* game) {
	const std::string p = game;
	const size_t at = p.rfind("/roms/");
	return (at == std::string::npos ? std::string("/sdcard") : p.substr(0, at)) + "/bios/";
}

void mkdirs_for(const std::string& file) {
	for (size_t i = 1; (i = file.find('/', i)) != std::string::npos; i++) mkdir(file.substr(0, i).c_str(), 0755);
}

// ---- The machine -----------------------------------------------------------------------

bool power_on() {
	MemESP::Reset();
	CPU::reset();
	VIDEO::Reset();
	AySound::init(g_rate);
	Audio::Reset();
	Ports::port254 = 0;
	Tape::Eject();
	g_type = -1;
	if (g_snap != Snapshot::NONE) return Snapshot::Load(g_snap, g_file.data, g_file.size);
	g_type = 0;
	return Tape::Open(g_file.data, g_file.size);
}

void stop() {
	Tape::Eject();
	MemESP::Free();
	free(VIDEO::frame);
	VIDEO::frame = nullptr;
	rm_rom_free(&g_file);
	g_running = false;
}

bool start_file(const char* path, uint32_t rate, const char*, char* err, size_t cap) {
	if (g_running) stop();
	const rm_rom_status_t st = rm_rom_load(path, rm_system_by_id("zxspectrum"), MAX_FILE, &g_file);
	if (st != RM_ROM_OK) return snprintf(err, cap, "%s", rm_rom_status_str(st)), false;

	if (g_file.from_zip) join_sides(path);

	// What it is: a tape by its content, a snapshot by name and content.
	const char* ext = strrchr(g_file.name, '.');
	const bool z80 = ext && !strcasecmp(ext, ".z80"), sna = ext && !strcasecmp(ext, ".sna");
	g_snap = z80 || sna ? Snapshot::Identify(g_file.data, g_file.size) : Snapshot::NONE;
	if ((z80 || sna) && g_snap == Snapshot::NONE) {
		snprintf(err, cap, "Damaged snapshot, or not of a 48K or 128K Spectrum");
		rm_rom_free(&g_file);
		return false;
	}
	const char* slash = strrchr(path, '/');
	const auto named = [&](const char* s) { return strstr(g_file.name, s) || strstr(slash ? slash : path, s); };
	bool is128, either = false;  // either: 128K if its ROM is there
	if (g_snap != Snapshot::NONE)
		is128 = g_snap == Snapshot::SNA128 || g_snap == Snapshot::Z80_128;
	else {
		is128 = named("128");
		if (!is128 && !named("48K")) is128 = either = Tape::For128(g_file.data, g_file.size);
	}
	VIDEO::frame = (uint16_t*)calloc(ZX_FRAME_W * ZX_FRAME_H, sizeof(uint16_t));
	if (!VIDEO::frame || !MemESP::Init()) {
		snprintf(err, cap, "out of memory");
		stop();
		return false;
	}
	static const char* const ROM48[] = {"spectrum48.rom", "spec48.rom", "48.rom", nullptr};
	static const char* const ROM128[] = {"spectrum128.rom", "spec128uk.rom", "128.rom", nullptr};
	const std::string bios = bios_dir(path);
	bool rom = is128 && read_rom(bios, ROM128, 2 * MEM_PG_SZ);
	if (!rom && (!is128 || either)) {
		is128 = false;
		rom = read_rom(bios, ROM48, MEM_PG_SZ);
	}
	if (!rom) {
		snprintf(err, cap, is128 ? "Needs the Spectrum 128 ROM on the card: /bios/spectrum128.rom (32 KB)"
		                         : "Needs the Spectrum ROM on the card: /bios/spectrum48.rom (16 KB)");
		stop();
		return false;
	}

	Z80Ops::is128 = is128;
	Z80Ops::is48 = !is128;
	static bool created;
	if (!created) Z80::create();
	created = true;
	g_rate = rate;
	g_buttons = 0;
	g_silent = g_skip_video = false;
	g_state_error = nullptr;
	g_zx_machine.fps = 3500000.0 / TSTATES_PER_FRAME_48;
	if (is128) g_zx_machine.fps = 3546900.0 / TSTATES_PER_FRAME_128;
	if (!power_on()) {
		snprintf(err, cap, "Not a tape or snapshot this can read");
		stop();
		return false;
	}
	g_running = true;
	return true;
}

bool fast() {
	return g_type >= 0 || Tape::tapeStatus == TAPE_LOADING;
}

void run_frame() {
	if (!g_running) return;
	g_silent = fast();
	for (int i = 1; i < TURBO && fast(); i++) {
		VIDEO::hidden = true;
		set_keys();
		Audio::BeginFrame(0, 1);  // no samples
		CPU::loop();
		Tape::EndFrame();
	}
	VIDEO::hidden = g_skip_video;
	set_keys();
	Audio::BeginFrame(g_rate, g_zx_machine.fps);
	CPU::loop();
	Audio::EndFrame();
	Tape::EndFrame();
}

uint32_t audio(int16_t* out, uint32_t cap) {
	const uint32_t n = std::min(Audio::count, cap);
	if (g_silent)
		memset(out, 0, n * sizeof(int16_t));
	else
		memcpy(out, Audio::out, n * sizeof(int16_t));
	return n;
}

bool state_save(const char* path) {
	if (!g_running || !path) return false;
	std::vector<uint8_t> s;
	s.reserve(9 * MEM_PG_SZ);
	StateIO::Save(s);
	const uint8_t* t = (const uint8_t*)&g_type;
	s.insert(s.end(), t, t + sizeof(g_type));

	mkdirs_for(path);
	const std::string tmp = std::string(path) + ".tmp";
	FILE* f = fopen(tmp.c_str(), "wb");
	if (!f) return false;
	bool ok = fwrite(s.data(), 1, s.size(), f) == s.size();
	ok = fclose(f) == 0 && ok;
	if (!ok) {
		remove(tmp.c_str());
		return false;
	}
	remove(path);  // FAT's rename won't overwrite
	return rename(tmp.c_str(), path) == 0;
}

bool state_load(const char* path) {
	g_state_error = nullptr;
	if (!g_running || !path) return false;
	FILE* f = fopen(path, "rb");
	if (!f) return false;
	std::vector<uint8_t> s;
	fseek(f, 0, SEEK_END);
	const long n = ftell(f);
	rewind(f);
	bool ok = n > 0 && n < 1024 * 1024;
	if (ok) {
		s.resize(n);
		ok = fread(s.data(), 1, n, f) == (size_t)n;
	}
	fclose(f);
	if (!ok) return false;
	const size_t used = StateIO::Load(s.data(), s.size());
	if (!used || s.size() - used != sizeof(g_type)) {
		g_state_error = "The saved state is damaged, or of another version";
		power_on();
		return false;
	}
	memcpy(&g_type, &s[used], sizeof(g_type));
	if (g_type < -1) g_type = -1;
	return true;
}

const char* info() {
	static char s[64];
	if (Tape::tapeNumBlocks)
		snprintf(s, sizeof(s), "%s, tape of %d blocks", Z80Ops::is128 ? "128K" : "48K", Tape::tapeNumBlocks);
	else
		snprintf(s, sizeof(s), "%s, snapshot", Z80Ops::is128 ? "128K" : "48K");
	return s;
}

}  // namespace

rm_machine_t g_zx_machine = {
	"ZX Spectrum",
	ZX_FRAME_W,
	ZX_FRAME_H,
	50.0,     // set at start: 50.08 (48K) or 50.02 (128K)
	nullptr,  // start: start_file instead
	stop,
	[](uint32_t b) { g_buttons = b; },
	run_frame,
	[]() -> const uint16_t* { return VIDEO::frame; },
	audio,
	[]() { return false; },  // has_battery
	[]() { return false; },  // save
	state_save,
	state_load,
	[]() {
		if (g_running) power_on();
	},
	info,
	[](const char*) {},
	nullptr,  // video_format
	start_file,
	[](bool skip) { g_skip_video = skip; },
	[]() { return g_state_error; },
};

const rm_machine_t* rm_zx_machine(void) {
	return &g_zx_machine;
}

void rm_zx_keyboard(uint8_t modifiers, const uint8_t u[6]) {
	g_kbd_lo = u[0] | (uint32_t)u[1] << 8 | (uint32_t)u[2] << 16 | (uint32_t)u[3] << 24;
	g_kbd_hi = u[4] | (uint32_t)u[5] << 8 | (uint32_t)modifiers << 16;
}
