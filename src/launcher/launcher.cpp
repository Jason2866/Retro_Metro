// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "launcher/launcher.h"

// Only built when the sketch (or host harness) has LVGL. Arduino adds a
// library's include path once the sketch includes it, so a launcher sketch
// does `#include <lvgl.h>` and this file comes alive.
#if defined(__has_include)
#if __has_include("lvgl.h")
#define RM_LAUNCHER_HAS_LVGL 1
#endif
#endif

#ifdef RM_LAUNCHER_HAS_LVGL

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#include <algorithm>
#include <cstdarg>
#include <functional>
#include <string>
#include <vector>

#include "lvgl.h"
#include "lvgl_private.h"  // lv_image_cache_drop()
#include "audio/rm_audio_ring.h"
#include "audio/rm_audio_ui.h"
#include "net/rm_net.h"
#include "net/rm_web.h"
#include "net/rm_scrape.h"
#include "settings/rm_time.h"
#include "input/rm_controls.h"
#include "settings/rm_settings.h"
#include "hal/rm_hal_storage.h"
#include "launcher/launcher_art.h"
#include "launcher/rm_fonts.h"
#include "theme/rm_theme.h"
#include "video/rm_video_scale.h"

namespace {

// ---- Look ------------------------------------------------------------------

const uint32_t COL_BG = 0x0D1117;
const uint32_t COL_PANEL = 0x161B22;
const uint32_t COL_CARD = 0x1B222C;
const uint32_t COL_TEXT = 0xE8ECF1;
const uint32_t COL_DIM = 0x8B96A5;
const uint32_t COL_TRACK = 0x2A323D;
const uint32_t COL_OFF = 0x56606D;  // a setting that does nothing right now

uint32_t accent_for(const char* id) {
	struct {
		const char* id;
		uint32_t c;
	} map[] = {
		{"nes", 0xD9453B},      {"snes", 0x7B5FD3},      {"gb", 0x8DB43A},           {"gbc", 0xE0A526},
		{"gba", 0x4C6FD8},      {"megadrive", 0x3F7FE0}, {"mastersystem", 0x29A3A3}, {"gamegear", 0x2E6EB0},
		{"pcengine", 0xE07B2B}, {"atari2600", 0xB5651D}, {"zxspectrum", 0xD7263D}, {"atarist", 0x3FA34D}, {"amiga", 0xE0523A}, {"atarilynx", 0xC9A227},    {"coleco", 0x5577AA},
		{"doom", 0xA3231F},
	};
	for (auto& m : map)
		if (!strcmp(m.id, id)) return m.c;
	return 0x58A6FF;
}

lv_color_t hex(uint32_t c) {
	return lv_color_hex(c);
}

// ---- Layout ----------------------------------------------------------------

const int MARGIN = 40;
const int HINT_Y = LAUNCHER_HEIGHT - 44;

const int CARD_W = 360, CARD_H = 450, CARD_PITCH = 400;
const int LOGO_W = 380, LOGO_H = 130, LOGO_PITCH = 440;  // themed carousel
const int BAND_Y = 470, BAND_H = 196;

const int ROWS = 14, ROW_H = 40;
const int LIST_X = MARGIN, LIST_Y = 96, LIST_W = 560;
const int DETAIL_X = 640, DETAIL_W = LAUNCHER_WIDTH - DETAIL_X - MARGIN;
const int COVER_W = 263, COVER_H = 360;
const int CARD_COVER_W = 132, CARD_COVER_H = 180;  // the covers on a system card
const int MARQUEE_H = 96;                         // the marquee beside the games view cover
const int COL2_X = DETAIL_X + COVER_W + 24, COL2_W = LAUNCHER_WIDTH - MARGIN - COL2_X;

// 12 rows of 44 px fit above the hint bar (78 + 12 x 44 + 18 = 624), so every
// current menu shows whole; longer ones scroll, with a bar on the right.
const int MENU_W = 820, MENU_ROW_H = 44, MENU_ROWS = 12, MENU_TITLE_H = 74;
const int MENU_TEXT_Y = (MENU_ROW_H - 4 - 24) / 2;  // a 20 px font's line, centered in the row
const uint32_t SAVE_DELAY_MS = 800;
const uint32_t CAPTURE_MS =
	5000;  // "Press a button..." gives up after this  // settings file written once changes stop

const uint32_t ART_DELAY_MS = 90;  // load art once the selection settles
const uint32_t REPEAT_FIRST_MS = 350, REPEAT_MS = 80, REPEAT_FAST_MS = 30, REPEAT_FAST_AFTER_MS = 1500;
// Holding a direction on the systems carousel steps at a steady pace (no
// acceleration), each pan lasting exactly one step at constant speed: the
// city glides and the mascot keeps running.
const uint32_t SYSTEMS_REPEAT_MS = 300;

// ---- State -----------------------------------------------------------------

enum class View { SYSTEMS, GAMES };

struct Level {
	uint32_t folder;  // entry index of the open folder, RM_ENTRY_NONE = top level
	uint32_t sel;
	uint32_t top;
};

struct Card {
	lv_obj_t* obj;
};

struct Row {
	lv_obj_t *obj, *name, *right;
};

// ---- Main menu model ----------------------------------------------------------

// SYSSET: per-system override. REMAP: one of a system's buttons (`id` the
// system, `sub` the control). REMAPSYS: opens that system's REMAP menu.
// PICK: one value (`sub`) of the setting `id`, in a menu that lists them all.
enum class MI { SUB, SET, ACTION, INFO, LETTER, HEADER, SYSSET, REMAP, REMAPSYS, FAVORITE, NETWORK, PICK };

struct MenuItem {
	MI type;
	const char* icon;   // LV_SYMBOL_* or ""
	const char* label;
	const char* id;     // setting key, action id or info id
	int sub;            // SUB: index into menus()
	const char* note;   // ACTION: shown when the device can't do it
};

const char IN_GAME_KEYBOARD[] = "USB keyboard layout";  // on the computers: row_applies()

struct Menu {
	const char* title;
	std::vector<MenuItem> items;
};

enum {
	M_MAIN,
	M_GAME,
	M_INPUT,
	M_UI,
	M_SOUND,
	M_NET,
	M_SCRAPER,
	M_SYSTEM,
	M_QUIT,
	M_QUICK,
	M_VIEW,
	M_INGAME,
	M_REMAP_SYS,
	M_REMAP,
	M_WIFI,
	M_TOS,
	M_KICKSTART,
	M_COUNT
};

const char* const NOT_YET = "Not built yet.";

// Every menu with every row; menus() is these with the rows that don't
// apply to the current system left out.
const std::vector<Menu>& menu_templates() {
	static std::vector<Menu> m;
	if (!m.empty()) return m;
	m.resize(M_COUNT);
	m[M_MAIN] = {"Main menu",
	             {
					 {MI::SUB, LV_SYMBOL_PLAY, "Game settings", "", M_GAME, nullptr},
					 {MI::SUB, LV_SYMBOL_USB, "Controller settings", "", M_INPUT, nullptr},
					 {MI::SUB, LV_SYMBOL_IMAGE, "User interface settings", "", M_UI, nullptr},
					 {MI::SUB, LV_SYMBOL_VOLUME_MAX, "Sound settings", "", M_SOUND, nullptr},
					 {MI::SUB, LV_SYMBOL_WIFI, "Network settings", "", M_NET, nullptr},
					 {MI::SUB, LV_SYMBOL_DOWNLOAD, "Scraper", "", M_SCRAPER, nullptr},
					 {MI::SUB, LV_SYMBOL_SETTINGS, "System settings", "", M_SYSTEM, nullptr},
					 {MI::SUB, LV_SYMBOL_POWER, "Quit", "", M_QUIT, nullptr},
				 }};
	m[M_GAME] = {"Game settings",
	             {
					 {MI::SET, "", "Aspect ratio", "game.aspect", 0, nullptr},
					 {MI::SET, "", "Crop overscan", "game.overscan", 0, nullptr},
					 {MI::SET, "", "Game Boy palette", "game.gb_palette", 0, nullptr},
					 {MI::SET, "", "Arcade screen rotation", "game.arcade_rotation", 0, nullptr},
					 {MI::SET, "", "Original GBA BIOS", "game.gba_bios", 0, nullptr},
					 {MI::SET, "", "Bezel", "game.bezel", 0, nullptr},
					 {MI::SET, "", "Show frame rate", "game.show_fps", 0, nullptr},
					 {MI::SET, "", "Save state on exit", "game.autosave", 0, nullptr},
					 {MI::SET, "", "Load state on start", "game.autoload", 0, nullptr},
				 }};
	m[M_INPUT] = {"Controller settings",
	              {
					  {MI::INFO, "", "Player 1", "pad.1", 0, nullptr},
					  {MI::INFO, "", "Player 2", "pad.2", 0, nullptr},
					  {MI::INFO, "", "Player 3", "pad.3", 0, nullptr},
					  {MI::INFO, "", "Player 4", "pad.4", 0, nullptr},
					  {MI::SET, "", "Bluetooth", "input.bluetooth", 0, nullptr},
					  {MI::INFO, "", "Bluetooth status", "bt.status", 0, nullptr},
					  {MI::ACTION, "", "Pair a Bluetooth controller", "bt.pair", 0, nullptr},
					  {MI::SET, "", "Touch input", "input.touch", 0, nullptr},
					  {MI::SET, "", "Button layout", "input.layout", 0, nullptr},
					  {MI::SUB, "", "Button mapping", "", M_REMAP_SYS, nullptr},
					  {MI::SET, "", "Hotkey (in-game menu)", "input.hotkey", 0, nullptr},
					  {MI::SET, "", "USB keyboard", "input.keyboard", 0, nullptr},
				  }};
	m[M_UI] = {"User interface settings",
	           {
				   {MI::SET, "", "Theme", "ui.theme", 0, nullptr},
				   {MI::SET, "", "Screen saver", "ui.screensaver", 0, nullptr},
				   {MI::SET, "", "Screen saver style", "ui.saver_style", 0, nullptr},
				   {MI::SET, "", "Button hints", "ui.hints", 0, nullptr},
				   {MI::SET, "", "Box art on system cards", "ui.card_art", 0, nullptr},
				   {MI::SET, "", "Clock", "ui.clock", 0, nullptr},
			   }};
	m[M_SOUND] = {"Sound settings",
	              {
					  {MI::SET, "", "Volume", "sound.volume", 0, nullptr},
					  {MI::SET, "", "Menu sounds", "sound.ui", 0, nullptr},
					  {MI::ACTION, "", "Play a test tone", "sound.test", 0, "There's no sound output on this system."},
				  }};
	m[M_NET] = {"Network settings",
	            {
					{MI::SET, "", "Wi-Fi", "net.wifi", 0, nullptr},
					{MI::INFO, "", "Status", "net.status", 0, nullptr},
					{MI::INFO, "", "Network", "net.ssid", 0, nullptr},
					{MI::INFO, "", "Signal", "net.rssi", 0, nullptr},
					{MI::INFO, "", "IP address", "net.ip", 0, nullptr},
					{MI::SUB, "", "Choose a Wi-Fi network", "", M_WIFI, nullptr},
					{MI::SET, "", "Web file manager", "net.web", 0, nullptr},
					{MI::INFO, "", "Web address", "net.url", 0, nullptr},
				}};
	m[M_TOS] = {"TOS version (restarts the ST)", {}};  // the ones on the card: versions_open()
	m[M_KICKSTART] = {"Kickstart (restarts the Amiga)", {}};  // the same
	m[M_WIFI] = {"Choose a Wi-Fi network", {}};  // the last scan: fit_wifi_menu()
	m[M_SCRAPER] = {"Scraper",
	                {
						{MI::INFO, "", "Status", "scrape.status", 0, nullptr},
						{MI::ACTION, "", "Scrape this system", "scrape.sys", 0, nullptr},
						{MI::ACTION, "", "Scrape all systems", "scrape.all", 0, nullptr},
						{MI::ACTION, "", "Stop scraping", "scrape.stop", 0, nullptr},
						{MI::SET, "", "Screenshot", "scrape.shot", 0, nullptr},
						{MI::ACTION, "", "About the scraper", "scraper.about", 0, nullptr},
						{MI::ACTION, "", "Scraping on a computer", "scraper.help", 0, nullptr},
					}};
	m[M_SYSTEM] = {"System settings",
	               {
					   {MI::INFO, "", "Version", "version", 0, nullptr},
					   {MI::INFO, "", "Game library", "library", 0, nullptr},
					   {MI::INFO, "", "SD card", "storage", 0, nullptr},
					   {MI::INFO, "", "Hardware", "hardware", 0, nullptr},
					   {MI::SET, "", "Brightness", "system.brightness", 0, nullptr},
					   {MI::INFO, "", "Date & time", "time.now", 0, nullptr},
					   {MI::SET, "", "Time zone", "system.timezone", 0, nullptr},
					   {MI::ACTION, "", "Rescan games", "rescan", 0, nullptr},
					   {MI::ACTION, "", "Reset all settings", "settings.reset", 0, nullptr},
				   }};
	// SELECT on the systems carousel.
	m[M_QUICK] = {"Quick access",
	              {
					  {MI::SET, LV_SYMBOL_VOLUME_MAX, "Volume", "sound.volume", 0, nullptr},
					  {MI::SET, LV_SYMBOL_EYE_OPEN, "Brightness", "system.brightness", 0, nullptr},
					  {MI::ACTION, LV_SYMBOL_SHUFFLE, "Jump to a random game", "random", 0, nullptr},
					  {MI::ACTION, LV_SYMBOL_IMAGE, "Start the screen saver", "screensaver", 0, nullptr},
					  {MI::ACTION, LV_SYMBOL_REFRESH, "Restart", "restart", 0, NOT_YET},
				  }};
	// SELECT in a game list.
	m[M_VIEW] = {"View options",
	             {
					 {MI::FAVORITE, "", "Favorite", "", 0, nullptr},  // the highlighted game
					 {MI::LETTER, "", "Jump to letter", "view.letter", 0, nullptr},
					 {MI::SET, "", "Sort games by", "view.sort", 0, nullptr},
					 {MI::SET, "", "Favorites only", "view.favorites", 0, nullptr},
					 {MI::SET, "", "Show folders", "view.folders", 0, nullptr},
					 {MI::ACTION, "", "Jump to a random game", "random.here", 0, nullptr},
					 // This system's own video settings ("Default" follows Game settings).
					 {MI::HEADER, "", "settings", "", 0, nullptr},
					 {MI::SYSSET, "", "Aspect ratio", "game.aspect", 0, nullptr},
					 {MI::SYSSET, "", "Crop overscan", "game.overscan", 0, nullptr},
					 {MI::SYSSET, "", "Palette", "game.gb_palette", 0, nullptr},
					 {MI::SYSSET, "", "Screen rotation", "game.arcade_rotation", 0, nullptr},
					 {MI::SUB, "", "Buttons", "this", M_REMAP, nullptr},
				 }};
	// The hotkey, in a game.
	m[M_INGAME] = {
		"Paused",
		{
			{MI::ACTION, LV_SYMBOL_PLAY, "Resume", "game.resume", 0, nullptr},
			{MI::ACTION, LV_SYMBOL_SAVE, "Save state", "game.save", 0, nullptr},
			{MI::ACTION, LV_SYMBOL_DOWNLOAD, "Load state", "game.load", 0, "Nothing saved in this slot yet."},
			{MI::ACTION, LV_SYMBOL_EDIT, "Save as program", "program.save", 0, nullptr},
			{MI::SET, LV_SYMBOL_LIST, "State slot", "game.slot", 0, nullptr},
			{MI::INFO, "", "In this slot", "game.slot.info", 0, nullptr},
			{MI::ACTION, LV_SYMBOL_REFRESH, "Reset game", "game.reset", 0, nullptr},
			{MI::FAVORITE, "", "Favorite", "", 0, nullptr},
			{MI::SET, LV_SYMBOL_VOLUME_MAX, "Volume", "sound.volume", 0, nullptr},  // takes effect on Resume
			{MI::HEADER, "", "settings", "", 0, nullptr},
			{MI::SYSSET, "", "Aspect ratio", "game.aspect", 0, nullptr},
			{MI::SYSSET, "", "Crop overscan", "game.overscan", 0, nullptr},
			{MI::SYSSET, "", "Palette", "game.gb_palette", 0, nullptr},
			{MI::SYSSET, "", "Screen rotation", "game.arcade_rotation", 0, nullptr},
			{MI::SET, "", "Faster, 1 frame delay", "game.snes_late", 0, nullptr},
			{MI::SET, "", "Computer (restarts the ST)", "game.st_model", 0, nullptr},
			{MI::SUB, "", "TOS version", "game.st_tos", M_TOS, nullptr},
			{MI::SET, "", "Drive B", "game.st_drive_b", 0, nullptr},
			{MI::SET, "", "Hard disk C (restarts the ST)", "game.st_hard_disk", 0, nullptr},
			{MI::SET, "", "Monitor (restarts the ST)", "game.st_monitor", 0, nullptr},
			{MI::SET, "", "Controller", "game.st_controller", 0, nullptr},
			{MI::SET, "", "Controller", "game.amiga_controller", 0, nullptr},
			{MI::SET, "", "Save disk", "game.amiga_save_disk", 0, nullptr},
			{MI::SUB, "", "Kickstart", "game.amiga_kickstart", M_KICKSTART, nullptr},
			{MI::SET, "", "Second drive (restarts the Amiga)", "game.amiga_drive_2", 0, nullptr},
			{MI::SET, "", "Hard disk (restarts the Amiga)", "game.amiga_hard_disk", 0, nullptr},
			{MI::SET, "", "Fast RAM (restarts the Amiga)", "game.amiga_fast_ram", 0, nullptr},
			{MI::SET, "", IN_GAME_KEYBOARD, "input.keyboard", 0, nullptr},
			{MI::SET, "", "USB mouse speed", "input.mouse", 0, nullptr},
			{MI::SUB, "", "Buttons", "this", M_REMAP, nullptr},
			{MI::ACTION, LV_SYMBOL_CLOSE, "Quit game", "game.quit", 0, nullptr},
		}};
	// Button mapping: a row per system with a button table; each opens
	// M_REMAP, filled in for that system by fit_remap_menu().
	m[M_REMAP_SYS] = {"Button mapping", {}};
	for (size_t i = 0; i < rm_controls_layout_count(); i++) {
		const rm_control_layout_t* l = rm_controls_layout(i);
		m[M_REMAP_SYS].items.push_back({MI::REMAPSYS, "", l->name, l->system, M_REMAP, nullptr});
	}
	m[M_REMAP] = {"Buttons", {}};
	m[M_QUIT] = {"Quit",
	             {
					 {MI::ACTION, LV_SYMBOL_REFRESH, "Restart", "restart", 0, NOT_YET},
				 }};
	return m;
}

struct MenuLevel {
	int menu;
	int sel, top;
};

struct MenuRow {
	lv_obj_t *obj, *icon, *label, *value, *toggle, *knob, *track, *fill;
};

struct Ui {
	const rm_theme_t* theme = nullptr;  // NULL: the built-in look
	std::string art_prefix;
	launcher_platform_t platform = {};

	View view = View::SYSTEMS;
	size_t sys = 0;
	std::vector<Level> stack;                    // games view: open folders
	std::vector<uint32_t> list;                  // games view: entries shown, in order
	std::vector<std::vector<Level>> remembered;  // per system, restored on re-entry

  // input
	uint32_t prev_held = 0, repeat_btn = 0, hold_start = 0, next_repeat = 0;
	// The screen saver (see "Screen saver" below).
	uint32_t last_input = 0, last_call = 0;  // a button last changed; launcher_input() last ran
	int saver_style = -1;                     // showing: SAVER_SLIDES, _DIM, _BLACK; -1 not
	lv_obj_t* saver = nullptr;                // its screen (slideshow, black) or overlay (dim)
	lv_obj_t* saver_prev = nullptr;           // the launcher's screen, to go back to
	lv_obj_t *saver_shot = nullptr, *saver_cover = nullptr, *saver_name = nullptr, *saver_info = nullptr;
	lv_timer_t* saver_timer = nullptr;
	bool saver_left = false;                  // the slideshow's picture side, swapped each slide

  // widgets
	lv_obj_t *systems_view, *cards_row, *sys_header_right = nullptr;
	std::vector<Card> cards;
	// themed systems view
	lv_obj_t *sys_bg = nullptr, *logos_row, *sys_info;
	std::vector<lv_obj_t*> logos;
	// ...with a parallax panorama and an animated mascot (theme permitting)
	struct PanoLayer {
		lv_obj_t *a, *b;  // b: the second tile, when looping
		int32_t w;        // drawn width (source width x scale)
		int32_t seam;     // tile overlap when looping: one source pixel for a scaled layer, 0 for the flat one
	};
	std::vector<PanoLayer> pano;   // systems view, far .. near
	std::vector<PanoLayer> gpano;  // the same city behind the game list
	int32_t pano_steps = 0;        // looping: moves so far (+right/-left), never wraps
	int32_t pano_T = 0;            // near layer's travel in px, as drawn (animated)
	lv_obj_t* mascot = nullptr;
	enum class Mascot { IDLE, RUN, RUN_LEFT, JUMP } mascot_state = Mascot::IDLE;
	int mascot_frame = 0;
	uint32_t mascot_run_until = 0;
	size_t mascot_prev_sys = 0;
	bool jump_then_open = false;           // A pressed: jump, then open the system
	lv_timer_t* mascot_timer = nullptr;
	// startup splash
	lv_obj_t *splash_img = nullptr, *splash_status = nullptr;
	lv_obj_t* splash_patch = nullptr;  // a patched splash: each frame's changing rectangle, over the base
	lv_timer_t* splash_timer = nullptr;
	int splash_frame = 0;
	uint32_t splash_start = 0, splash_min_ms = 0;
	lv_obj_t *games_view, *g_bar, *g_title, *g_crumb, *g_count;
	Row rows[ROWS];
	lv_obj_t *scroll_track, *scroll_thumb;
	lv_obj_t *cover_ph, *cover_ph_label, *cover, *logo, *d_title, *d_line1, *d_line2, *d_line3, *d_desc;
	lv_obj_t* rating[5];
	lv_obj_t* g_empty;
	// themed games view
	lv_obj_t *g_bg, *g_dim, *g_logo, *cover_console;
	size_t g_art_sys = SIZE_MAX;  // system whose background/logo is loaded
	bool has_console = false;     // ...and whether it has a console photo
	bool rebuild = false;         // theme changed: rebuild after input
	std::string reload_sys, reload_path;  // where to come back to after a rescan
	bool reload_games = false;
	const char* rescan_note = nullptr;  // why an automatic rescan is happening (its box says)
	bool held_pan = false;        // this carousel move comes from a held direction
	bool ingame = false;          // the in-game menu is open (over the game)
	std::string hints_shown;      // what set_hints() last drew, to skip redrawing it
	std::string ingame_title;
	lv_obj_t* hints;
	lv_obj_t* modal = nullptr;
	lv_obj_t *modal_body = nullptr, *modal_hint = nullptr;  // the box's text and its "A OK"
	std::string busy_note;  // a box that's working (a rescan): its text, above the progress
	struct Keyboard {
		lv_obj_t *root = nullptr, *title, *field, *keys[45], *labels[45];
		std::string text;
		int row = 1, col = 0, layer = 0;  // layer 0 lower case, 1 upper, 2 symbols
		int drawn_row = -1, drawn_col = -1, drawn_layer = -1;  // what kb_render last showed
		std::string drawn_text = "\x01";
		std::function<void(const std::string&)> done;
	} kb;
	lv_timer_t* net_timer = nullptr;
	uint32_t net_seq = 0, net_scan_seq = 0, scrape_seq = 0;
	std::string header_text;   // the systems view's top-right, as last set
	std::string clock_text;    // the clock, as last shown (header and menus)
	lv_timer_t* art_timer;

	// main menu
	std::vector<MenuLevel> menu;  // empty = closed
	lv_obj_t *menu_overlay = nullptr, *menu_panel, *menu_title, *menu_track, *menu_thumb;
	MenuRow menu_rows[MENU_ROWS];
	lv_timer_t* save_timer;
	const MenuItem* pending = nullptr;  // platform action to run after input
  // A on a button row: the next controller button pressed is assigned to it.
	const MenuItem* capture = nullptr;
	bool capture_armed = false;  // everything was let go since (so A itself isn't taken)
	uint32_t capture_until = 0;
};

Ui* ui;

// ---- Small helpers ---------------------------------------------------------

lv_obj_t* box(lv_obj_t* parent, int x, int y, int w, int h, uint32_t bg, lv_opa_t opa = LV_OPA_COVER) {
	lv_obj_t* o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_set_style_bg_color(o, hex(bg), 0);
	lv_obj_set_style_bg_opa(o, opa, 0);
	lv_obj_set_scrollable(o, false);
	lv_obj_set_clickable(o, false);
	return o;
}

lv_obj_t* text(lv_obj_t* parent, const lv_font_t* font, uint32_t color, int x, int y, int w = 0) {
	lv_obj_t* l = lv_label_create(parent);
	lv_obj_set_style_text_font(l, font, 0);
	lv_obj_set_style_text_color(l, hex(color), 0);
	lv_obj_set_pos(l, x, y);
	if (w) {  // one line, cut with an ellipsis
		lv_obj_set_size(l, w, lv_font_get_line_height(font));
		lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	}
	lv_label_set_text(l, "");
	return l;
}

const rm_system_t* cur_sys() {
	return rm_catalog_system(ui->sys);
}
const rm_entry_t* selected();
const rm_system_t* game_sys();
void ui_sound(rm_ui_sound_t s);
void fit_wifi_menu();
void wifi_join(const std::string& ssid, const std::string& password, hal_net_auth_t auth = HAL_NET_AUTH_UNKNOWN);
void update_header();
void kb_open(const std::string& title, std::function<void(const std::string&)> done, const std::string& text_ = "");
std::vector<hal_net_ap_t> g_wifi_aps;  // the last scan: M_WIFI's rows point at these names

// Where rm_gba.cpp looks for a real Game Boy Advance BIOS.
bool gba_bios_on_card() {
	struct stat st;
	return stat(HAL_STORAGE_ROOT "/gba_bios.bin", &st) == 0 || stat(HAL_STORAGE_ROOT "/bios/gba_bios.bin", &st) == 0;
}

// Rows that only some systems have: the computers' keyboard; "Crop overscan" where the picture has
// overscan to crop (NES, Master System...), not on a Game Boy; "Palette"
// only on the Game Boy; "Screen rotation" only on Arcade; "Faster" only on SNES.
bool row_applies(const MenuItem& it) {
	// On an emulated computer: BASIC, and the player's own programs.
	if (!strcmp(it.id, "program.save")) {
		char name[128];
		return ui && ui->platform.info && ui->platform.info("game.program", name, sizeof(name), ui->platform.ctx);
	}
	// A game to mark: not a folder, not an empty list.
	if (it.type == MI::FAVORITE) return ui && cur_sys() && selected() && !selected()->is_folder;
	// The per-system rows follow the highlighted game's system; in Favorites
	// with nothing highlighted there's none.
	if ((it.type == MI::SYSSET || it.type == MI::HEADER || (it.type == MI::SUB && it.sub == M_REMAP)) && ui &&
	    cur_sys() && rm_catalog_is_favorites(game_sys()))
		return false;
	// Off: GBA games use mGBA's built-in BIOS, which is faster.
	if (it.type == MI::SET && !strcmp(it.id, "game.gba_bios")) return gba_bios_on_card();
	if (it.type == MI::SUB && it.sub == M_REMAP) return ui && cur_sys() && rm_controls_for(game_sys()->info->id);
	// The palette colors original Game Boy games; GBC games have their own.
	if (it.type == MI::SYSSET && !strcmp(it.id, "game.gb_palette"))
		return ui && cur_sys() && !strcmp(game_sys()->info->id, "gb");
	if (it.type == MI::SYSSET && !strcmp(it.id, "game.arcade_rotation"))
		return ui && cur_sys() && !strcmp(game_sys()->info->id, "arcade");
	// Only where the platform has Bluetooth: then it knows the status.
	if (!strcmp(it.id, "input.bluetooth") || !strncmp(it.id, "bt.", 3)) {
		char v[96];
		return ui && ui->platform.info && ui->platform.info("bt.status", v, sizeof(v), ui->platform.ctx);
	}
	if (!strcmp(it.id, "game.st_tos") || !strcmp(it.id, "game.st_model") ||
	    !strcmp(it.id, "game.st_monitor") || !strcmp(it.id, "game.st_drive_b") ||
	    !strcmp(it.id, "game.st_hard_disk") || !strcmp(it.id, "game.st_controller") ||
	    !strcmp(it.id, "input.mouse"))
		return ui && cur_sys() && (!strcmp(game_sys()->info->id, "atarist") ||
		                           (!strcmp(it.id, "input.mouse") && !strcmp(game_sys()->info->id, "amiga")));
	if (!strncmp(it.id, "game.amiga_", 11))
		return ui && cur_sys() && !strcmp(game_sys()->info->id, "amiga");
	if (!strcmp(it.label, IN_GAME_KEYBOARD))  // the controller settings have the same one for all systems
		return ui && cur_sys() &&
		       (!strcmp(game_sys()->info->id, "atarist") || !strcmp(game_sys()->info->id, "amiga") ||
		        !strcmp(game_sys()->info->id, "zxspectrum"));
	if (!strcmp(it.id, "game.snes_late")) return ui && cur_sys() && !strcmp(game_sys()->info->id, "snes");
	if (it.type == MI::SYSSET && !strcmp(it.id, "game.overscan") && ui && cur_sys()) {
		const rm_video_format_t* f = rm_video_system_format(game_sys()->info->id);
		return !f || f->crop_top || f->crop_bottom || f->crop_left || f->crop_right;
	}
	return true;
}

std::vector<Menu> g_menus;
void fit_remap_menu(const char* system);
const char* g_remap_sys = nullptr;  // the system M_REMAP shows (a static string from rm_controls)

// Rebuilds menus() for the current system (each time a menu opens).
void fit_menus() {
	g_menus = menu_templates();
	for (Menu& mn : g_menus)
		mn.items.erase(
			std::remove_if(mn.items.begin(), mn.items.end(), [](const MenuItem& it) { return !row_applies(it); }),
			mn.items.end());
	if (g_remap_sys) fit_remap_menu(g_remap_sys);
}

const std::vector<Menu>& menus() {
	if (g_menus.empty()) fit_menus();
	return g_menus;
}

// M_REMAP for one system: a row per button, then "Reset to defaults".
// Only this menu changes, so references into the others stay good.
std::string g_remap_title;
void fit_remap_menu(const char* system) {
	menus();
	const rm_control_layout_t* l = rm_controls_for(system);
	Menu& m = g_menus[M_REMAP];
	m.items.clear();
	if (!l) return;
	g_remap_sys = l->system;
	g_remap_title = std::string(l->name) + " buttons";
	m.title = g_remap_title.c_str();
	for (size_t i = 0; i < l->count; i++)
		m.items.push_back({MI::REMAP, "", l->controls[i].label, l->system, (int)i, nullptr});
	m.items.push_back({MI::ACTION, "", "Reset to defaults", "controls.reset", 0, nullptr});
}

uint32_t accent() {
	return ui->theme ? ui->theme->base : accent_for(cur_sys()->info->id);
}

std::string theme_asset(const char* system_id, const char* asset) {
	char p[512];
	return rm_theme_asset(ui->theme, system_id, asset, p, sizeof(p)) ? std::string(p) : std::string();
}

// ---- The game list: what the open folder shows, after view options -------

char letter_of(const char* name) {
	unsigned char c = (unsigned char)name[0];
	return isalpha(c) ? (char)toupper(c) : '#';
}

bool has_favorite(const rm_system_t* s, const rm_entry_t* f) {
	for (uint32_t i = f->first_child; i < f->first_child + f->child_count; i++) {
		const rm_entry_t* e = &s->entries[i];
		if (e->is_folder ? has_favorite(s, e) : e->favorite) return true;
	}
	return false;
}

void collect_games(const rm_system_t* s, uint32_t first, uint32_t count, std::vector<uint32_t>* out) {
	for (uint32_t i = first; i < first + count; i++) {
		const rm_entry_t* e = &s->entries[i];
		if (e->is_folder) collect_games(s, e->first_child, e->child_count, out);
		else out->push_back(i);
	}
}

// Rebuilds ui->list for the open folder (or the whole system, flat, when
// folders are off), filtered and sorted by the view settings. Selects `keep`
// if it is in the list; otherwise keeps the index, clamped.
void build_list(uint32_t keep) {
	const rm_system_t* s = cur_sys();
	std::vector<uint32_t>& list = ui->list;
	list.clear();
	if (!rm_settings_get("view.folders")) {
		ui->stack.resize(1);
		collect_games(s, 0, s->top_count, &list);
	} else {
		uint32_t f = ui->stack.back().folder;
		uint32_t first = f == RM_ENTRY_NONE ? 0 : s->entries[f].first_child;
		uint32_t count = f == RM_ENTRY_NONE ? s->top_count : s->entries[f].child_count;
		for (uint32_t i = first; i < first + count; i++) list.push_back(i);
	}
	if (rm_settings_get("view.favorites")) {
		list.erase(std::remove_if(list.begin(), list.end(),
		                          [&](uint32_t i) {
									  const rm_entry_t* e = &s->entries[i];
									  return e->is_folder ? !has_favorite(s, e) : !e->favorite;
								  }),
		           list.end());
	}
	int sort = rm_settings_get("view.sort");
	std::stable_sort(list.begin(), list.end(), [&](uint32_t ia, uint32_t ib) {
		const rm_entry_t *a = &s->entries[ia], *b = &s->entries[ib];
		if (a->is_folder != b->is_folder) return a->is_folder > b->is_folder;  // folders first
		int byname = strcasecmp(a->name, b->name);
		if (a->is_folder) return byname < 0;
		switch (sort) {
			case 1: return byname > 0;
			case 2: {  // oldest first, undated last
				int ya = rm_release_year(a->release), yb = rm_release_year(b->release);
				if (ya != yb) return ya && (!yb || ya < yb);
				break;
			}
			case 3:  // best first, unrated last
				if (a->rating != b->rating) return a->rating > b->rating;
				break;
			case 4: {  // by developer, unknown last
				int c = strcasecmp(a->developer, b->developer);
				if (c && (!*a->developer || !*b->developer)) return *a->developer != 0;
				if (c) return c < 0;
				break;
			}
		}
		return byname < 0;
	});
	Level& lv = ui->stack.back();
	if (keep != RM_ENTRY_NONE) {
		auto it = std::find(list.begin(), list.end(), keep);
		if (it != list.end()) lv.sel = (uint32_t)(it - list.begin());
	}
	if (lv.sel >= list.size()) lv.sel = list.empty() ? 0 : (uint32_t)list.size() - 1;
}

// Opens the folders down to `entry` and selects it.
void select_entry(uint32_t entry) {
	const rm_system_t* s = cur_sys();
	ui->stack.assign(1, {RM_ENTRY_NONE, 0, 0});
	if (rm_settings_get("view.folders")) {
		std::vector<uint32_t> path;
		for (uint32_t p = s->entries[entry].parent; p != RM_ENTRY_NONE; p = s->entries[p].parent) path.push_back(p);
		for (auto it = path.rbegin(); it != path.rend(); ++it) {
			build_list(*it);
			ui->stack.push_back({*it, 0, 0});
		}
	}
	build_list(entry);
}

const rm_entry_t* selected() {
	// Only in a game list: after a rebuild (a new theme) the stack is empty
	// while ui->list still holds the old list.
	if (ui->view != View::GAMES || ui->stack.empty() || ui->stack.back().sel >= ui->list.size()) return nullptr;
	return &cur_sys()->entries[ui->list[ui->stack.back().sel]];
}

// The system whose settings apply: the current one, or in Favorites the
// highlighted game's own.
const rm_system_t* game_sys() {
	const rm_system_t* s = cur_sys();
	if (!rm_catalog_is_favorites(s) || !selected()) return s;
	uint32_t e;
	rm_catalog_resolve(s, ui->list[ui->stack.back().sel], &s, &e);
	return s;
}

bool file_exists(const char* path) {
	struct stat st;
	return *path && stat(path, &st) == 0;
}

// Points an image widget at a picture on the card (its cached copy at the
// size `v` shows it, if there is one: launcher_art.h); hides it if there is
// none.
bool g_jpeg = true;  // launcher_set_jpeg(): JPEGs shown as they are
uint32_t g_splash_sound_delay = 0;  // launcher_set_splash_sound_delay()

bool is_jpeg(const std::string& p) {
	size_t n = p.size();
	return (n > 4 && !strcasecmp(p.c_str() + n - 4, ".jpg")) || (n > 5 && !strcasecmp(p.c_str() + n - 5, ".jpeg"));
}

// Cached pictures (.bin) held in memory. Given to LVGL as a path, a .bin is
// read from the card row by row every time it's drawn (no
// LV_BIN_DECODER_RAM_LOAD), and the PPA takes only pictures in memory, so
// every cover went through the CPU, from the card. Here each is read once
// into a draw buffer and the widget shows that.
// A picture stays while a widget shows it; the rest are kept, the least
// recently shown leaving first, up to ART_MEM_IDLE_MAX. For a game they all
// go (the widgets back on their files) and come back after it
// (launcher_release_memory(), launcher_restore_memory()).
struct ArtMem {
	std::string path;  // the cached .bin
	lv_draw_buf_t* buf = nullptr;
	int users = 0;  // widgets showing it
	uint32_t last_used = 0;
};
std::vector<ArtMem*> g_art_mem;
std::vector<std::pair<lv_obj_t*, ArtMem*>> g_art_user;          // widget -> what it shows
std::vector<std::pair<lv_obj_t*, std::string>> g_art_reload;  // a game took the memory: show these again after
std::vector<lv_obj_t*> g_art_watched;                          // widgets with art_widget_gone() on their deletion
uint32_t g_art_clock = 0;
const size_t ART_MEM_IDLE_MAX = 8 * 1024 * 1024;
// LVGL's own image cache, for pictures shown from their files (screenshots),
// once the splash is over. With LV_CACHE_DEF_SIZE (16 MB) the two together
// filled PSRAM, and what a game then got back was in pieces: a GBA game found
// no block for its ROM.
const uint32_t LV_CACHE_MAX = 4 * 1024 * 1024;
bool g_art_mem_off = false;  // between launcher_release_memory() and launcher_restore_memory()

template <typename T>
static auto art_find(std::vector<std::pair<lv_obj_t*, T>>& v, lv_obj_t* o) {
	return std::find_if(v.begin(), v.end(), [o](const std::pair<lv_obj_t*, T>& p) { return p.first == o; });
}

void art_mem_free(ArtMem* m) {
	lv_image_cache_drop(m->buf);  // LVGL's cache knows it by its address, which a later picture may get
	lv_draw_buf_destroy(m->buf);
	delete m;
}

// The pictures no widget shows, down to ART_MEM_IDLE_MAX (`keep` bytes: 0
// frees them all).
void art_mem_trim(size_t keep = ART_MEM_IDLE_MAX) {
	for (;;) {
		size_t idle = 0;
		ArtMem* oldest = nullptr;
		for (ArtMem* m : g_art_mem)
			if (!m->users) {
				idle += m->buf->data_size;
				if (!oldest || m->last_used < oldest->last_used) oldest = m;
			}
		if (!oldest || idle <= keep) return;
		g_art_mem.erase(std::find(g_art_mem.begin(), g_art_mem.end(), oldest));
		art_mem_free(oldest);
	}
}

// The pixels go in PSRAM, never internal RAM: malloc() falls back to it when
// PSRAM is short (SPIRAM_USE_MALLOC), and the internal RAM is for the
// emulators. The rest is LVGL's own handlers (the PPA's cache maintenance).
#ifdef ESP_PLATFORM
// Aligned here, so LVGL's rounding of the pointer (lv_draw_buf_align) leaves it
// alone: its own malloc adds LV_DRAW_BUF_ALIGN - 1 bytes for that instead.
void* art_mem_malloc(size_t size, lv_color_format_t) {
	return heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, size, MALLOC_CAP_SPIRAM);
}
void art_mem_free_px(void* p) {
	heap_caps_free(p);
}
#endif

const lv_draw_buf_handlers_t* art_mem_handlers() {
	static lv_draw_buf_handlers_t h;
	static bool init = false;
	if (!init) {
		h = *lv_draw_buf_get_handlers();
#ifdef ESP_PLATFORM
		h.buf_malloc_cb = art_mem_malloc;
		h.buf_free_cb = art_mem_free_px;
#endif
		init = true;
	}
	return &h;
}

// A cached picture's file: a header, then the pixels. The card's driver is fast
// only into memory aligned to the cache's lines and from the start of a sector
// on. Behind the 12 bytes of the header neither is true, and a city of 4 MB took
// 2.8 s. So the file goes through an aligned buffer, in large pieces.
class PictureFile {
  public:
	explicit PictureFile(const char* path) : fd_(open(path, O_RDONLY)) {
		if (fd_ < 0) return;
#ifdef ESP_PLATFORM
		buf_ = (uint8_t*)heap_caps_aligned_alloc(128, SIZE, MALLOC_CAP_SPIRAM);
#else
		buf_ = (uint8_t*)malloc(SIZE);
#endif
	}
	~PictureFile() {
		if (fd_ >= 0) close(fd_);
		free(buf_);
	}
	PictureFile(const PictureFile&) = delete;
	PictureFile& operator=(const PictureFile&) = delete;

	bool is_open() const { return fd_ >= 0; }

	size_t size() const {
		struct stat st;
		return fd_ >= 0 && fstat(fd_, &st) == 0 ? (size_t)st.st_size : 0;
	}

	// The next n bytes: false if the file has fewer
	bool get(void* data, size_t n) {
		if (fd_ < 0) return false;
		for (uint8_t* p = (uint8_t*)data; n;) {
			if (!buf_) {  // no memory for it: slowly, then
				const ssize_t k = read(fd_, p, n);
				if (k <= 0) return false;
				p += k, n -= (size_t)k;
				continue;
			}
			if (at_ == have_) {
				const ssize_t k = read(fd_, buf_, SIZE);
				if (k <= 0) return false;
				at_ = 0, have_ = (size_t)k;
			}
			const size_t k = std::min(n, have_ - at_);
			memcpy(p, buf_ + at_, k);
			p += k, n -= k, at_ += k;
		}
		return true;
	}

  private:
	static constexpr size_t SIZE = 64 * 1024;
	int fd_;
	uint8_t* buf_ = nullptr;
	size_t at_ = 0, have_ = 0;
};

// `path` in memory: nullptr if it isn't a picture we can keep (compressed,
// indexed, unreadable) or there's no memory; it's then shown from the card.
ArtMem* art_mem_get(const std::string& path) {
	if (g_art_mem_off) return nullptr;
	for (ArtMem* m : g_art_mem)
		if (m->path == path) return m;
	PictureFile f(path.c_str());
	if (!f.is_open()) return nullptr;
	lv_image_header_t h;
	bool ok = f.get(&h, sizeof(h)) && h.magic == LV_IMAGE_HEADER_MAGIC &&
	          !(h.flags & LV_IMAGE_FLAGS_COMPRESSED) &&
	          (h.cf == LV_COLOR_FORMAT_RGB565 || h.cf == LV_COLOR_FORMAT_RGB565A8 || h.cf == LV_COLOR_FORMAT_RGB888 ||
	           h.cf == LV_COLOR_FORMAT_ARGB8888 || h.cf == LV_COLOR_FORMAT_XRGB8888) &&
	          h.w > 0 && h.h > 0;
	// Every reader walks w pixels per row, so a row can't be shorter than that
	// (the file decoder checks the same in lv_bin_decoder_info()).
	ok = ok && (h.stride == LV_STRIDE_AUTO ||
	            h.stride >= ((uint32_t)h.w * lv_color_format_get_bpp((lv_color_format_t)h.cf) + 7) / 8);
	lv_draw_buf_t* buf =
		ok ? lv_draw_buf_create_ex(art_mem_handlers(), h.w, h.h, (lv_color_format_t)h.cf, h.stride) : nullptr;
	// The pixels are the rest of the file: at least a row of the buffer's
	// stride per line (LV_STRIDE_AUTO resolved), and for RGB565A8 the alpha
	// rows after them; at most the buffer (rounded up to LV_DRAW_BUF_ALIGN).
	const size_t size = buf ? f.size() : 0;
	size_t px = size > sizeof(h) ? size - sizeof(h) : 0;
	// In 64 bits: with RGB565A8's alpha rows a corrupt header can wrap a 32-bit
	// size_t (and LVGL's own buffer size with it) past a small payload.
	uint64_t need = 0;
	if (buf) {
		uint64_t stride = buf->header.stride;
		need = stride * h.h + (h.cf == LV_COLOR_FORMAT_RGB565A8 ? stride / 2 * h.h : 0);
	}
	ok = buf && need <= UINT32_MAX && px >= need && px <= buf->data_size && f.get(buf->data, px);
	if (!ok) {
		if (buf) lv_draw_buf_destroy(buf);
		return nullptr;
	}
	lv_draw_buf_flush_cache(buf, nullptr);  // the PPA reads it from PSRAM
	ArtMem* m = new ArtMem;
	m->path = path;
	m->buf = buf;
	g_art_mem.push_back(m);
	return m;
}

// `img` no longer shows its picture from memory (if it did).
void art_unuse(lv_obj_t* img) {
	auto it = art_find(g_art_user, img);
	if (it == g_art_user.end()) return;
	it->second->users--;
	it->second->last_used = ++g_art_clock;
	g_art_user.erase(it);
}

// Shows the file `path` in `img`, which then no longer shows a picture from
// memory. Out of memory for the path, LVGL keeps the old source: the widget
// is then cleared, never left on a buffer that may go.
void art_show_file(lv_obj_t* img, const std::string& path) {
	auto it = art_find(g_art_user, img);
	lv_image_set_src(img, path.c_str());
	if (it != g_art_user.end() && lv_image_get_src(img) == it->second->buf) lv_image_set_src(img, nullptr);
	art_unuse(img);
}

void art_widget_gone(lv_event_t* e) {
	lv_obj_t* o = lv_event_get_target_obj(e);
	art_unuse(o);
	auto r = art_find(g_art_reload, o);
	if (r != g_art_reload.end()) g_art_reload.erase(r);
	g_art_watched.erase(std::remove(g_art_watched.begin(), g_art_watched.end(), o), g_art_watched.end());
	art_mem_trim();  // a view with no pictures may follow, with no set_art() to do it
}

// Shows `m` in `img`.
void art_show(lv_obj_t* img, ArtMem* m) {
	auto it = art_find(g_art_user, img);
	if (it != g_art_user.end() && it->second == m) return;  // already
	lv_image_set_src(img, m->buf);
	art_unuse(img);
	m->users++;
	m->last_used = ++g_art_clock;
	g_art_user.push_back({img, m});
	if (std::find(g_art_watched.begin(), g_art_watched.end(), img) == g_art_watched.end()) {
		g_art_watched.push_back(img);
		lv_obj_add_event_cb(img, art_widget_gone, LV_EVENT_DELETE, nullptr);
	}
}

// Every picture out of memory, what shows them back on their files.
void art_mem_release() {
	while (!g_art_user.empty()) {
		auto u = g_art_user.back();
		g_art_reload.push_back({u.first, u.second->path});
		art_show_file(u.first, ui->art_prefix + u.second->path);
	}
	art_mem_trim(0);
	g_art_mem_off = true;
}

void art_mem_restore() {
	g_art_mem_off = false;
	std::vector<std::pair<lv_obj_t*, std::string>> reload;
	reload.swap(g_art_reload);
	for (auto& r : reload)
		if (ArtMem* m = art_mem_get(r.second)) art_show(r.first, m);
}

void set_art(lv_obj_t* img, const char* path, ArtVariant v = ArtVariant::NONE) {
	// A new picture during a game: the one shown before it isn't to come back after.
	auto r = art_find(g_art_reload, img);
	if (r != g_art_reload.end()) g_art_reload.erase(r);
	// The cache first: it mostly answers from its index, while each look for a
	// file searches its folder on the card, slow with thousands of games in it.
	std::string cached = art_cache_path(path, v);
	size_t n = cached.size();
	ArtMem* m = n > 4 && !strcmp(cached.c_str() + n - 4, ".bin") ? art_mem_get(cached) : nullptr;
	if (!m) {  // not prepared, or not to be kept in memory; or gone from the card since the index was made
		if (cached != path && !file_exists(cached.c_str())) cached = path;
		if (cached == path && !file_exists(path)) cached.clear();
	}
	if (cached.empty() ||
	    (!g_jpeg && is_jpeg(cached))) {  // none, or not converted and this host can't decode it every frame
		lv_obj_set_hidden(img, true);
		if (art_find(g_art_user, img) != g_art_user.end()) {
			lv_image_set_src(img, nullptr);  // its picture may leave memory while it's hidden
			art_unuse(img);
			art_mem_trim();
		}
		return;
	}
	if (m) {
		art_show(img, m);
	} else {
		art_show_file(img, ui->art_prefix + cached);
	}
	lv_obj_set_hidden(img, false);
	art_mem_trim();
}

// A theme's system background, 1280x720 and opaque, prepared into the art
// cache: read into one buffer we keep and drawn from it directly (an LVGL
// image variable). Through LVGL's image cache, two of them (the systems
// view's and the game list's) plus the covers overflowed its 4 MB, and
// every frame read 1.8 MB from the card again: Carbon drew a frame in
// 0.4-1.3 s. The two views are never shown together and each shows the
// current system's, so one buffer does.
// Not prepared: set_art() (the picture itself, where the host can show it).
// With no city in the theme, the pixels go in the city's block when there
// is one (see FlatPano): two big blocks didn't fit in PSRAM (DEVNOTES #68).
struct BgPic {
	std::string path;    // the cached .bin in px
	uint16_t* px = nullptr;
	bool borrowed = false;  // px is the city's block, not our own
	std::string reload;  // a game took the block: read this back afterwards
	lv_image_dsc_t dsc{};
} g_bgpic;

struct FlatPano;
extern FlatPano g_flat;
uint16_t* flat_block_for_background(size_t bytes);

void set_background(lv_obj_t* img, const char* path) {
	std::string bin = file_exists(path) ? art_cache_path(path, ArtVariant::BACKGROUND) : std::string();
	bool cached = bin.size() > 4 && !strcmp(bin.c_str() + bin.size() - 4, ".bin");
	if (!cached) {
		set_art(img, path, ArtVariant::BACKGROUND);
		return;
	}
	if (bin != g_bgpic.path) {
		g_bgpic.path.clear();
		PictureFile f(bin.c_str());
		lv_image_header_t h;
		bool ok = f.get(&h, sizeof(h)) && h.cf == LV_COLOR_FORMAT_RGB565 && h.w == LAUNCHER_WIDTH &&
		          h.h == LAUNCHER_HEIGHT;
		const size_t n = (size_t)LAUNCHER_WIDTH * LAUNCHER_HEIGHT;
		if (ok && !g_bgpic.px) {
			g_bgpic.px = flat_block_for_background(n * 2);
			g_bgpic.borrowed = g_bgpic.px != nullptr;
			if (!g_bgpic.px) g_bgpic.px = (uint16_t*)malloc(n * 2);
		}
		ok = ok && g_bgpic.px && f.get(g_bgpic.px, n * 2);
		if (!ok) {
			lv_obj_set_hidden(img, true);
			return;
		}
		g_bgpic.path = bin;
		g_bgpic.dsc = lv_image_dsc_t{};
		g_bgpic.dsc.header = h;
		g_bgpic.dsc.data = (const uint8_t*)g_bgpic.px;
		g_bgpic.dsc.data_size = (uint32_t)(n * 2);
		lv_obj_invalidate(img);  // same source pointer, new pixels (the other view sets its own when shown)
	}
	if (lv_image_get_src(img) != &g_bgpic.dsc) lv_image_set_src(img, &g_bgpic.dsc);
	art_unuse(img);  // (it may have shown a picture through set_art() before)
	art_mem_trim();
	lv_obj_set_hidden(img, false);
}

// The picture a game shows as its cover: its box art, or without any its
// screenshot (homebrew rarely has box art, but often has a screenshot).
const char* cover_of(const rm_entry_t* e) {
	if (e->thumbnail && *e->thumbnail) return e->thumbnail;
	if (e->image && *e->image) return e->image;
	return "";
}

// First `max` games with a cover, depth first.
void find_covers(const rm_system_t* s, uint32_t first, uint32_t count, std::vector<const rm_entry_t*>* out,
                 size_t max) {
	for (uint32_t i = first; i < first + count && out->size() < max; i++) {
		const rm_entry_t* e = &s->entries[i];
		if (e->is_folder) find_covers(s, e->first_child, e->child_count, out, max);
		else if (file_exists(cover_of(e))) out->push_back(e);
	}
}

// ---- Hint bar --------------------------------------------------------------

void set_hints(std::initializer_list<std::pair<const char*, const char*>> items) {
	lv_obj_set_hidden(ui->hints, !rm_settings_get("ui.hints"));
	std::string key;
	for (auto& it : items) key += std::string(it.first) + '\1' + it.second + '\2';
	if (key == ui->hints_shown && lv_obj_get_child_count(ui->hints)) return;
	ui->hints_shown = key;
	lv_obj_clean(ui->hints);
	for (auto& it : items) {
		lv_obj_t* badge = lv_obj_create(ui->hints);
		lv_obj_remove_style_all(badge);
		lv_obj_set_height(badge, 26);
		lv_obj_set_width(badge, LV_SIZE_CONTENT);
		lv_obj_set_style_pad_hor(badge, 9, 0);
		lv_obj_set_style_radius(badge, 13, 0);
		lv_obj_set_style_bg_color(badge, hex(COL_TRACK), 0);
		lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
		lv_obj_t* k = lv_label_create(badge);
		lv_obj_set_style_text_font(k, rm_font(14), 0);
		lv_obj_set_style_text_color(k, hex(COL_TEXT), 0);
		lv_label_set_text(k, it.first);
		lv_obj_center(k);
		lv_obj_t* t = lv_label_create(ui->hints);
		lv_obj_set_style_text_font(t, rm_font(16), 0);
		lv_obj_set_style_text_color(t, hex(ui->theme ? 0xFFFFFF : COL_DIM), 0);  // themes put a colored bar here
		lv_obj_set_style_pad_right(t, 18, 0);
		lv_label_set_text(t, it.second);
	}
}

// ---- Systems view ----------------------------------------------------------

// ---- Panorama -------------------------------------------------------------

// launcher_set_flat_panorama(): the theme's layers as one picture, in memory
// (an LVGL image variable: drawn 1:1 with no cache and no decoding). Its
// block is allocated once and kept: while a game runs the pixels are gone
// and the block is lent out (launcher_release_memory()); afterwards they're
// read back into it. Freed and reallocated, it didn't fit again after a
// game (7.5 MB free, no 4.2 MB block). Plain malloc, not a vector: no block
// leaves the city out (the theme's color shows), not an abort.
bool g_flat_pano = false;
//
// Kept through theme changes too (DEVNOTES #68): freed for a theme without a
// city, it didn't fit again coming back (5.1 MB free, no 4.2 MB block, the
// layers drawn live at 0.6 s a frame). A theme without a city keeps its
// background picture in it instead (BgPic).
struct FlatPano {
	std::string path;     // the cached .bin, when the pixels are in
	uint16_t* px = nullptr;
	size_t cap = 0;       // bytes
	bool lent = false;    // launcher_release_memory() gave the block to a game
	lv_image_dsc_t dsc{};
};
FlatPano g_flat;

// The city's block for a background picture, if there is one, free, and
// big enough; it holds no city then (the theme has none).
uint16_t* flat_block_for_background(size_t bytes) {
	if (!g_flat.px || g_flat.lent || g_flat.cap < bytes || !g_flat.path.empty()) return nullptr;
	return g_flat.px;
}

// The background picture lets go of the city's block (the city goes in),
// or of its own buffer (so the city's block has room to be made).
void bgpic_drop(bool own_too) {
	if (g_bgpic.borrowed || own_too) {
		if (!g_bgpic.borrowed) free(g_bgpic.px);
		g_bgpic.px = nullptr;
		g_bgpic.borrowed = false;
		g_bgpic.path.clear();
		g_bgpic.reload.clear();
	}
}

bool flat_panorama() {
	const rm_theme_t* t = ui->theme;
	if (!t || !t->panorama_layers) {  // the built-in look, or a theme without a city
		g_flat.path.clear();  // the block stays, free for a background picture
		return false;
	}
	bgpic_drop(false);  // the city goes in the block
	std::vector<std::string> layers;
	for (int i = 0; i < t->panorama_layers; i++) {
		char p[512];
		rm_theme_panorama_path(t, i, p, sizeof(p));
		layers.push_back(p);
	}
	std::string bin = art_flat_panorama(layers, t->panorama_scale, t->background, ui->art_prefix.c_str());
	if (bin.empty()) return false;
	if (bin == g_flat.path) return true;
	g_flat.path.clear();
	PictureFile f(bin.c_str());
	lv_image_header_t h;
	bool ok = f.get(&h, sizeof(h)) && h.cf == LV_COLOR_FORMAT_RGB565;
	size_t n = ok ? (size_t)h.w * h.h : 0;
	if (ok && n * 2 > g_flat.cap) {  // first time, or a bigger theme
		bgpic_drop(true);  // a theme with a city shows no background picture
		free(g_flat.px);
		g_flat.px = (uint16_t*)malloc(n * 2);
		g_flat.cap = g_flat.px ? n * 2 : 0;
		if (!g_flat.px) printf("panorama: no memory for %u KB: left out\n", (unsigned)(n * 2 / 1024));
	}
	ok = ok && g_flat.px && f.get(g_flat.px, n * 2);
	if (!ok) return false;
	g_flat.path = bin;
	g_flat.dsc = lv_image_dsc_t{};
	g_flat.dsc.header = h;
	g_flat.dsc.data = (const uint8_t*)g_flat.px;
	g_flat.dsc.data_size = (uint32_t)(n * 2);
	return true;
}

void pano_build(lv_obj_t* parent, std::vector<Ui::PanoLayer>& out) {
	out.clear();
	const rm_theme_t* t = ui->theme;
	if (g_flat_pano) {
		if (flat_panorama()) {
			Ui::PanoLayer L = {nullptr, nullptr, (int32_t)g_flat.dsc.header.w, 0};
			for (int k = 0; k < (t->panorama_loop ? 2 : 1); k++) {
				lv_obj_t* img = lv_image_create(parent);
				lv_image_set_src(img, &g_flat.dsc);
				(k ? L.b : L.a) = img;
			}
			out.push_back(L);
			return;
		}
		// No city then, not the layers: drawn live they took 0.6 s a frame on
		// the board, the screen flashing (DEVNOTES #68). The theme's color shows.
		return;
	}
	for (int i = 0; i < t->panorama_layers; i++) {
		char p[512];
		rm_theme_panorama_path(t, i, p, sizeof(p));
		Ui::PanoLayer L = {nullptr, nullptr, 0, t->panorama_scale};
		for (int k = 0; k < (t->panorama_loop ? 2 : 1); k++) {
			lv_obj_t* img = lv_image_create(parent);
			set_art(img, p);
			lv_image_set_pivot(img, 0, 0);
			lv_image_set_scale(img, (uint32_t)(256 * t->panorama_scale));
			lv_image_set_antialias(img, false);
			(k ? L.b : L.a) = img;
		}
		L.w = lv_image_get_src_width(L.a) * t->panorama_scale;
		out.push_back(L);
	}
}

// Near layer's travel for the current selection.
int32_t pano_target() {
	const rm_theme_t* t = ui->theme;
	if (ui->pano.empty()) return 0;
	if (t->panorama_loop) return ui->pano_steps * t->panorama_step;
	size_t n = rm_catalog_system_count();
	if (n <= 1) return 0;
	int32_t overflow = ui->pano.back().w - LAUNCHER_WIDTH;
	if (overflow < 0) overflow = 0;
	int32_t per = overflow / (int32_t)(n - 1);
	if (per > t->panorama_step) per = t->panorama_step;
	return (int32_t)ui->sys * per;
}

void pano_place(std::vector<Ui::PanoLayer>& layers, int32_t T) {
	int32_t n = (int32_t)layers.size();
	for (int32_t i = 0; i < n; i++) {
		Ui::PanoLayer& L = layers[i];
		int32_t off = T * (i + 1) / n;
		if (L.b && L.w > 0) {  // looping: two tiles cover any offset
	  // LVGL draws a scaled image's last column a little short, so the tiles
	  // overlap by one source pixel to close the seam.
			int32_t period = L.w - L.seam;
			int32_t x = -(((off % period) + period) % period);
			lv_obj_set_x(L.a, x);
			lv_obj_set_x(L.b, x + period);
		} else {
			int32_t max = L.w > LAUNCHER_WIDTH ? L.w - LAUNCHER_WIDTH : 0;
			lv_obj_set_x(L.a, -(off < 0 ? 0 : off > max ? max : off));
		}
	}
}

void build_theme_systems_view(lv_obj_t* scr) {
	const rm_theme_t* t = ui->theme;
	lv_obj_t* v = ui->systems_view = box(scr, 0, 0, LAUNCHER_WIDTH, LAUNCHER_HEIGHT, t->background);
	ui->sys_bg = lv_image_create(v);
	lv_obj_set_size(ui->sys_bg, LAUNCHER_WIDTH, LAUNCHER_HEIGHT);
	lv_image_set_inner_align(ui->sys_bg, LV_IMAGE_ALIGN_COVER);

	// Parallax panorama: native-size pixel art, scaled up nearest-neighbour
	// at draw time (a 1004x240 layer costs ~1 MB decoded, not ~9 MB).
	pano_build(v, ui->pano);
	if (!ui->pano.empty()) lv_obj_set_hidden(ui->sys_bg, true);
	int band_y = ui->pano.empty() ? BAND_Y : 92;  // panorama: logos up in the sky (under the header), the walkway clear

	// Mascot sprite, feet on the ground (bottom-center at mascot_x, mascot_bottom).
	ui->mascot = nullptr;
	if (t->mascot_frames_idle) {
		ui->mascot = lv_image_create(v);
		lv_image_set_pivot(ui->mascot, 0, 0);
		lv_image_set_scale(ui->mascot, (uint32_t)(256 * t->mascot_scale));
		lv_image_set_antialias(ui->mascot, false);
		ui->mascot_state = Ui::Mascot::IDLE;
		ui->mascot_frame = 0;
		ui->mascot_prev_sys = ui->sys;
	}

	// Readable header over busy art.
	box(v, 0, 0, LAUNCHER_WIDTH, 92, 0x000000, LV_OPA_50);
	char brand_path[512];
	if (rm_theme_asset(t, nullptr, "brand", brand_path, sizeof(brand_path))) {  // the theme's own header logo
		lv_obj_t* img = lv_image_create(v);
		set_art(img, brand_path);
		int32_t h = lv_image_get_src_height(img);
		lv_obj_set_pos(img, MARGIN, h < 92 ? (92 - h) / 2 : 0);  // centered in the header bar
	} else {
		lv_obj_t* brand = text(v, rm_font(24), COL_TEXT, MARGIN, 30);
		lv_obj_set_style_text_letter_space(brand, 4, 0);
		lv_label_set_text(brand, "RETRO METRO");
	}
	ui->sys_header_right = text(v, rm_font(16), t->text, 0, 36);
	lv_obj_set_align(ui->sys_header_right, LV_ALIGN_TOP_RIGHT);
	lv_obj_set_x(ui->sys_header_right, -MARGIN);
	size_t n = rm_catalog_system_count();
	ui->header_text.clear();
	update_header();

	// The logo strip.
	lv_obj_t* band = box(v, 0, band_y, LAUNCHER_WIDTH, BAND_H, 0x000000, ui->pano.empty() ? LV_OPA_70 : LV_OPA_50);
	ui->logos_row = box(band, 0, 18, (int)n * LOGO_PITCH, LOGO_H, 0, LV_OPA_TRANSP);
	lv_obj_set_overflow_visible(ui->logos_row, true);
	ui->logos.clear();
	for (size_t i = 0; i < n; i++) {
		const rm_system_t* s = rm_catalog_system(i);
		std::string logo = theme_asset(s->info->id, "logo");
		lv_obj_t* slot = box(ui->logos_row, (int)i * LOGO_PITCH, 0, LOGO_W, LOGO_H, 0, LV_OPA_TRANSP);
		if (!logo.empty()) {
			lv_obj_t* img = lv_image_create(slot);
			lv_obj_set_size(img, LOGO_W, LOGO_H);
			lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CONTAIN);
			set_art(img, logo.c_str());
		} else {  // the theme has no logo for this system: its name
			lv_obj_t* l = text(slot, rm_font(40), COL_TEXT, 0, 0);
			lv_label_set_text(l, s->info->short_name);
			lv_obj_center(l);
		}
		ui->logos.push_back(slot);
	}
	ui->sys_info = text(band, rm_font(20), t->text, 0, 158);
	lv_obj_set_width(ui->sys_info, LAUNCHER_WIDTH);
	lv_obj_set_style_text_align(ui->sys_info, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_letter_space(ui->sys_info, 2, 0);
}

void build_systems_view(lv_obj_t* scr) {
	if (ui->theme) return build_theme_systems_view(scr);
	ui->systems_view = box(scr, 0, 0, LAUNCHER_WIDTH, LAUNCHER_HEIGHT, COL_BG, LV_OPA_TRANSP);

	lv_obj_t* brand = text(ui->systems_view, rm_font(24), COL_TEXT, MARGIN, 30);
	lv_obj_set_style_text_letter_space(brand, 4, 0);
	lv_label_set_text(brand, "RETRO METRO");
	ui->sys_header_right = text(ui->systems_view, rm_font(16), COL_DIM, 0, 36);
	lv_obj_set_align(ui->sys_header_right, LV_ALIGN_TOP_RIGHT);
	lv_obj_set_x(ui->sys_header_right, -MARGIN);

	size_t n = rm_catalog_system_count();
	ui->header_text.clear();
	update_header();

	ui->cards_row = box(ui->systems_view, 0, 120, (int)n * CARD_PITCH, CARD_H, 0, LV_OPA_TRANSP);
	lv_obj_set_overflow_visible(ui->cards_row, true);
	for (size_t i = 0; i < n; i++) {
		const rm_system_t* s = rm_catalog_system(i);
		uint32_t acc = accent_for(s->info->id);
		lv_obj_t* c = box(ui->cards_row, (int)i * CARD_PITCH, 0, CARD_W, CARD_H, COL_CARD);
		lv_obj_set_style_radius(c, 18, 0);
		lv_obj_set_style_clip_corner(c, true, 0);
		lv_obj_set_style_border_color(c, hex(acc), 0);
		box(c, 0, 0, CARD_W, 10, acc);

		// Big name; a smaller size when it wouldn't fit ("Game Boy Color").
		const lv_font_t* big_font = rm_font(40);
		lv_point_t sz;
		lv_text_get_size(&sz, s->info->short_name, big_font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
		if (sz.x > CARD_W - 40) big_font = rm_font(28);
		lv_obj_t* sn = text(c, big_font, COL_TEXT, 0, big_font == rm_font(40) ? 34 : 44);
		lv_label_set_text(sn, s->info->short_name);
		lv_obj_set_width(sn, CARD_W);
		lv_obj_set_style_text_align(sn, LV_TEXT_ALIGN_CENTER, 0);

		lv_obj_t* fn = text(c, rm_font(16), COL_DIM, 20, 92);
		lv_obj_set_width(fn, CARD_W - 40);
		lv_label_set_long_mode(fn, LV_LABEL_LONG_MODE_WRAP);
		lv_obj_set_style_text_align(fn, LV_TEXT_ALIGN_CENTER, 0);
		lv_label_set_text(fn, s->info->name);

		// A fan of up to three covers, or the game count large.
		std::vector<const rm_entry_t*> covers;
		if (rm_settings_get("ui.card_art")) find_covers(s, 0, s->top_count, &covers, 3);
		if (covers.empty()) {
			lv_obj_t* big = text(c, rm_font(48), acc, 0, 200);
			lv_obj_set_width(big, CARD_W);
			lv_obj_set_style_text_align(big, LV_TEXT_ALIGN_CENTER, 0);
			lv_label_set_text_fmt(big, "%lu", (unsigned long)s->game_count);
			lv_obj_t* g = text(c, rm_font(20), COL_DIM, 0, 262);
			lv_obj_set_width(g, CARD_W);
			lv_obj_set_style_text_align(g, LV_TEXT_ALIGN_CENTER, 0);
			lv_label_set_text(g, s->game_count == 1 ? "game" : "games");
		} else {
			static const int dx[3] = {0, -96, 96};
			static const int dy[3] = {0, 14, 14};
			// Draw the side covers first so the middle one sits on top.
			for (int k = (int)covers.size() - 1; k >= 0; k--) {
				lv_obj_t* img = lv_image_create(c);
				lv_obj_set_size(img, CARD_COVER_W, CARD_COVER_H);
				lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CONTAIN);
				lv_obj_set_pos(img, (CARD_W - CARD_COVER_W) / 2 + dx[k], 150 + dy[k]);
				lv_obj_set_style_shadow_width(img, 24, 0);
				lv_obj_set_style_shadow_opa(img, LV_OPA_60, 0);
				set_art(img, cover_of(covers[k]), ArtVariant::THUMB);
			}
		}
		lv_obj_t* cnt = text(c, rm_font(20), COL_TEXT, 0, CARD_H - 58);
		lv_obj_set_width(cnt, CARD_W);
		lv_obj_set_style_text_align(cnt, LV_TEXT_ALIGN_CENTER, 0);
		if (covers.empty()) lv_label_set_text(cnt, "");
		else lv_label_set_text_fmt(cnt, "%lu games", (unsigned long)s->game_count);
		ui->cards.push_back({c});
	}
}

void slide(lv_obj_t* row, int target, bool animate) {
	lv_anim_delete(row, nullptr);
	if (!animate) return lv_obj_set_x(row, target);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, row);
	lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_obj_set_x((lv_obj_t*)o, v); });
	lv_anim_set_values(&a, lv_obj_get_x(row), target);
	lv_anim_set_duration(&a, 220);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_start(&a);
}

// ---- Mascot ----------------------------------------------------------------

int mascot_frames(Ui::Mascot m) {
	const rm_theme_t* t = ui->theme;
	switch (m) {
		case Ui::Mascot::RUN: return t->mascot_frames_run;
		case Ui::Mascot::RUN_LEFT: return t->mascot_frames_run_left ? t->mascot_frames_run_left : t->mascot_frames_run;
		case Ui::Mascot::JUMP: return t->mascot_frames_jump;
		default: return t->mascot_frames_idle;
	}
}

void mascot_show() {
	if (!ui->mascot) return;
	const rm_theme_t* t = ui->theme;
	Ui::Mascot m = ui->mascot_state;
	if (!mascot_frames(m)) m = Ui::Mascot::IDLE;
	const char* anim = m == Ui::Mascot::RUN        ? "run"
	                   : m == Ui::Mascot::RUN_LEFT ? (t->mascot_frames_run_left ? "run_left" : "run")
	                   : m == Ui::Mascot::JUMP     ? "jump"
	                                               : "idle";
	char p[512];
	rm_theme_mascot_path(t, anim, ui->mascot_frame % mascot_frames(m), p, sizeof(p));
	lv_image_set_src(ui->mascot, (ui->art_prefix + p).c_str());
	int32_t w = lv_image_get_src_width(ui->mascot), h = lv_image_get_src_height(ui->mascot);
	lv_obj_set_pos(ui->mascot, t->mascot_x - w * t->mascot_scale / 2, t->mascot_bottom - h * t->mascot_scale);
}

void mascot_set(Ui::Mascot m) {
	if (!ui->mascot || ui->mascot_state == m) return;
	ui->mascot_state = m;
	ui->mascot_frame = 0;
	mascot_show();
}

void show_games();

void mascot_tick(lv_timer_t*) {
	if (!ui || !ui->mascot || ui->view != View::SYSTEMS) return;
	// Under a menu or a message she's covered: no redraws behind it (a dark
	// rectangle flashed over the menu on one display, DEVNOTES #69).
	if ((!ui->menu.empty() || ui->modal) && ui->mascot_state != Ui::Mascot::JUMP) return;
	uint32_t now = lv_tick_get();
	ui->mascot_frame++;
	if (ui->mascot_state == Ui::Mascot::JUMP && ui->mascot_frame >= mascot_frames(Ui::Mascot::JUMP)) {
		ui->mascot_state = Ui::Mascot::IDLE;
		ui->mascot_frame = 0;
		if (ui->jump_then_open) {
			ui->jump_then_open = false;
			return show_games();
		}
	}
	if ((ui->mascot_state == Ui::Mascot::RUN || ui->mascot_state == Ui::Mascot::RUN_LEFT) &&
	    (int32_t)(now - ui->mascot_run_until) >= 0) {
		ui->mascot_state = Ui::Mascot::IDLE;
		ui->mascot_frame = 0;
	}
	mascot_show();
	// The jump plays at double speed so opening a system stays snappy.
	lv_timer_set_period(ui->mascot_timer,
	                    (uint32_t)(1000 / (ui->theme->mascot_fps * (ui->mascot_state == Ui::Mascot::JUMP ? 2 : 1))));
}

void update_theme_systems_view(bool animate) {
	// Panorama: pan to the selection; nearer layers move further.
	int32_t target = pano_target();
	int32_t from = ui->pano_T;
	lv_anim_delete(ui, nullptr);
	if (!animate || ui->pano.empty()) {
		ui->pano_T = target;
		pano_place(ui->pano, target);
	} else if (target != from) {
		lv_anim_t a;
		lv_anim_init(&a);
		lv_anim_set_var(&a, ui);
		lv_anim_set_exec_cb(&a, [](void*, int32_t v) {
			ui->pano_T = v;
			pano_place(ui->pano, v);
		});
		lv_anim_set_values(&a, from, target);
		// A held direction chains steps at constant speed; a single press eases.
		lv_anim_set_duration(&a, ui->held_pan ? SYSTEMS_REPEAT_MS : 420);
		lv_anim_set_path_cb(&a, ui->held_pan ? lv_anim_path_linear : lv_anim_path_ease_in_out);
		lv_anim_start(&a);
	}
	// Mascot runs the way the city scrolls, for as long as it scrolls.
	if (ui->mascot) {
		if (animate && target != from) {
			mascot_set(target > from ? Ui::Mascot::RUN : Ui::Mascot::RUN_LEFT);
			ui->mascot_run_until = lv_tick_get() + 520;
		}
		ui->mascot_prev_sys = ui->sys;
		mascot_show();
	}
	for (size_t i = 0; i < ui->logos.size(); i++)
		lv_obj_set_style_opa(ui->logos[i], i == ui->sys ? LV_OPA_COVER : LV_OPA_30, 0);
	slide(ui->logos_row, LAUNCHER_WIDTH / 2 - ((int)ui->sys * LOGO_PITCH + LOGO_W / 2), animate);
	const rm_system_t* s = cur_sys();
	if (ui->pano.empty()) set_background(ui->sys_bg, theme_asset(s->info->id, "background").c_str());
	lv_label_set_text_fmt(ui->sys_info, "%lu %s AVAILABLE", (unsigned long)s->game_count,
	                      s->game_count == 1 ? "GAME" : "GAMES");
}

void update_systems_view(bool animate) {
	if (ui->theme) return update_theme_systems_view(animate);
	size_t n = ui->cards.size();
	for (size_t i = 0; i < n; i++) {
		lv_obj_t* c = ui->cards[i].obj;
		bool sel = i == ui->sys;
		lv_obj_set_style_border_width(c, sel ? 4 : 0, 0);
		lv_obj_set_style_opa(c, sel ? LV_OPA_COVER : LV_OPA_50, 0);
	}
	int target = LAUNCHER_WIDTH / 2 - ((int)ui->sys * CARD_PITCH + CARD_W / 2);
	lv_anim_delete(ui->cards_row, nullptr);
	if (animate) {
		lv_anim_t a;
		lv_anim_init(&a);
		lv_anim_set_var(&a, ui->cards_row);
		lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_obj_set_x((lv_obj_t*)o, v); });
		lv_anim_set_values(&a, lv_obj_get_x(ui->cards_row), target);
		lv_anim_set_duration(&a, 220);
		lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
		lv_anim_start(&a);
	} else {
		lv_obj_set_x(ui->cards_row, target);
	}
}

// ---- Games view ------------------------------------------------------------

void build_games_view(lv_obj_t* scr) {
	lv_obj_t* v = ui->games_view = box(scr, 0, 0, LAUNCHER_WIDTH, LAUNCHER_HEIGHT, COL_BG, LV_OPA_TRANSP);
	// Themed: the system's background, darkened so the list stays readable.
	ui->g_bg = lv_image_create(v);
	lv_obj_set_size(ui->g_bg, LAUNCHER_WIDTH, LAUNCHER_HEIGHT);
	lv_image_set_inner_align(ui->g_bg, LV_IMAGE_ALIGN_COVER);
	lv_obj_set_hidden(ui->g_bg, true);
	// ...or, with a panorama, the same city drawn live where this system sits.
	ui->gpano.clear();
	if (ui->theme && ui->theme->panorama_layers) pano_build(v, ui->gpano);
	ui->g_dim = box(v, 0, 0, LAUNCHER_WIDTH, LAUNCHER_HEIGHT, ui->theme ? ui->theme->background : 0, LV_OPA_80);
	lv_obj_set_hidden(ui->g_dim, !ui->theme);
	ui->g_logo = lv_image_create(v);
	lv_obj_set_pos(ui->g_logo, MARGIN, 14);
	lv_obj_set_size(ui->g_logo, 300, 64);
	lv_image_set_inner_align(ui->g_logo, LV_IMAGE_ALIGN_CONTAIN);
	lv_obj_set_hidden(ui->g_logo, true);

	ui->g_bar = box(v, MARGIN, 24, 8, 40, 0xFFFFFF);
	lv_obj_set_style_radius(ui->g_bar, 4, 0);
	ui->g_title = text(v, rm_font(28), COL_TEXT, MARGIN + 22, 20, 700);
	ui->g_crumb = text(v, rm_font(16), COL_DIM, MARGIN + 22, 54, 900);
	ui->g_count = text(v, rm_font(20), COL_DIM, 0, 30);
	lv_obj_set_align(ui->g_count, LV_ALIGN_TOP_RIGHT);
	lv_obj_set_x(ui->g_count, -MARGIN);

	for (int r = 0; r < ROWS; r++) {
		Row& row = ui->rows[r];
		row.obj = box(v, LIST_X, LIST_Y + r * ROW_H, LIST_W, ROW_H - 2, 0, LV_OPA_TRANSP);
		lv_obj_set_style_radius(row.obj, 8, 0);
		row.name = text(row.obj, rm_font(20), COL_TEXT, 16, 8, LIST_W - 100);
		row.right = text(row.obj, rm_font(16), COL_DIM, 0, 10);
		lv_obj_set_align(row.right, LV_ALIGN_TOP_RIGHT);
		lv_obj_set_x(row.right, -14);
	}
	ui->scroll_track = box(v, LIST_X + LIST_W + 10, LIST_Y, 4, ROWS * ROW_H - 2, COL_TRACK);
	lv_obj_set_style_radius(ui->scroll_track, 2, 0);
	ui->scroll_thumb = box(ui->scroll_track, 0, 0, 4, 40, COL_DIM);
	lv_obj_set_style_radius(ui->scroll_thumb, 2, 0);

	// Detail panel: cover (or placeholder) left, logo/title/info right, description below.
	ui->cover_ph = box(v, DETAIL_X, LIST_Y, COVER_W, COVER_H, COL_PANEL);
	lv_obj_set_style_radius(ui->cover_ph, 12, 0);
	lv_obj_set_style_border_width(ui->cover_ph, 2, 0);
	ui->cover_ph_label = text(ui->cover_ph, rm_font(28), COL_DIM, 0, 0);
	lv_obj_set_width(ui->cover_ph_label, COVER_W - 24);
	lv_label_set_long_mode(ui->cover_ph_label, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_style_text_align(ui->cover_ph_label, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_center(ui->cover_ph_label);
	ui->cover_console = lv_image_create(ui->cover_ph);
	lv_obj_set_size(ui->cover_console, COVER_W - 24, COVER_H - 24);
	lv_image_set_inner_align(ui->cover_console, LV_IMAGE_ALIGN_CONTAIN);
	lv_obj_center(ui->cover_console);
	lv_obj_set_hidden(ui->cover_console, true);
	ui->cover = lv_image_create(v);
	lv_obj_set_pos(ui->cover, DETAIL_X, LIST_Y);
	lv_obj_set_size(ui->cover, COVER_W, COVER_H);
	lv_image_set_inner_align(ui->cover, LV_IMAGE_ALIGN_CONTAIN);

	ui->logo = lv_image_create(v);
	lv_obj_set_pos(ui->logo, COL2_X, LIST_Y);
	lv_obj_set_size(ui->logo, COL2_W, MARQUEE_H);
	lv_image_set_inner_align(ui->logo, LV_IMAGE_ALIGN_CONTAIN);

	ui->d_title = text(v, rm_font(24), COL_TEXT, COL2_X, LIST_Y + 112);
	lv_obj_set_width(ui->d_title, COL2_W);
	lv_label_set_long_mode(ui->d_title, LV_LABEL_LONG_MODE_WRAP);
	ui->d_line1 = text(v, rm_font(16), COL_DIM, COL2_X, LIST_Y + 196, COL2_W);
	ui->d_line2 = text(v, rm_font(16), COL_DIM, COL2_X, LIST_Y + 222, COL2_W);
	ui->d_line3 = text(v, rm_font(16), COL_DIM, COL2_X, LIST_Y + 248, COL2_W);
	for (int i = 0; i < 5; i++) {
		ui->rating[i] = box(v, COL2_X + i * 22, LIST_Y + 282, 16, 16, COL_TRACK);
		lv_obj_set_style_radius(ui->rating[i], 4, 0);
	}

	lv_obj_t* desc_box =
		box(v, DETAIL_X, LIST_Y + COVER_H + 20, DETAIL_W, ROWS * ROW_H - COVER_H - 20, 0, LV_OPA_TRANSP);
	ui->d_desc = text(desc_box, rm_font(16), COL_DIM, 0, 0);
	lv_obj_set_size(ui->d_desc, DETAIL_W, ROWS * ROW_H - COVER_H - 20);
	lv_label_set_long_mode(ui->d_desc, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_line_space(ui->d_desc, 4, 0);

	ui->g_empty = text(v, rm_font(20), COL_DIM, LIST_X + 16, LIST_Y + 8);
	lv_obj_set_width(ui->g_empty, LIST_W - 32);
	lv_label_set_long_mode(ui->g_empty, LV_LABEL_LONG_MODE_WRAP);
	lv_label_set_text(ui->g_empty,
	                  "No favorites here.\n\nPress SELECT on a game and choose Favorite, or press SELECT and turn off "
	                  "Favorites only.");
	lv_obj_set_hidden(ui->g_empty, true);

	lv_obj_set_hidden(v, true);
}

void restore_view_hints();
void saver_start();

// The box art's frame without box art: the theme's console photo, or the
// system's name. Empty when there's box art (it would show around it).
void cover_stand_in(bool show) {
	bool console = ui->theme && ui->has_console;
	lv_obj_set_hidden(ui->cover_console, !show || !console);
	lv_obj_set_hidden(ui->cover_ph_label, !show || console);
}

// The title and the lines under it: below the logo, or without one in its place.
void place_details(bool logo) {
	int y0 = logo ? LIST_Y + 112 : LIST_Y;
	lv_obj_set_y(ui->d_title, y0);
	lv_obj_update_layout(ui->d_title);
	int th = lv_obj_get_height(ui->d_title);
	int y = y0 + th + 14;
	lv_obj_set_y(ui->d_line1, y);
	lv_obj_set_y(ui->d_line2, y + 26);
	lv_obj_set_y(ui->d_line3, y + 52);
	for (int i = 0; i < 5; i++) lv_obj_set_y(ui->rating[i], y + 86);
}

void show_art_now() {
	if (ui->view != View::GAMES) return;
	const rm_entry_t* e = selected();
	if (!e) return;
	set_art(ui->cover, e->is_folder ? "" : cover_of(e), ArtVariant::COVER);
	if (!e->is_folder) cover_stand_in(lv_obj_is_hidden(ui->cover));  // its picture wasn't there after all
	set_art(ui->logo, e->is_folder ? "" : e->marquee, ArtVariant::MARQUEE);
	place_details(!lv_obj_is_hidden(ui->logo));
}

void update_games_view() {
	const rm_system_t* s = cur_sys();
	uint32_t acc = accent();
	Level& lv = ui->stack.back();
	uint32_t count = (uint32_t)ui->list.size();

	// Keep the selection two rows from the edges while scrolling.
	if (lv.sel < lv.top + 2) lv.top = lv.sel >= 2 ? lv.sel - 2 : 0;
	if (lv.sel + 3 > lv.top + ROWS) lv.top = lv.sel + 3 - ROWS;
	if (count <= ROWS) lv.top = 0;
	else if (lv.top > count - ROWS) lv.top = count - ROWS;

	if (!ui->gpano.empty()) pano_place(ui->gpano, pano_target());
	// Themed: this system's background and logo, loaded once per system.
	if (ui->theme && ui->g_art_sys != ui->sys) {
		ui->g_art_sys = ui->sys;
		if (ui->gpano.empty()) set_background(ui->g_bg, theme_asset(s->info->id, "background").c_str());
		set_art(ui->g_logo, theme_asset(s->info->id, "logo").c_str());
		set_art(ui->cover_console, theme_asset(s->info->id, "console").c_str());
		ui->has_console = !lv_obj_is_hidden(ui->cover_console);
		if (!lv_obj_is_hidden(ui->g_logo)) {  // size the box to the logo, left-aligned
			int32_t w = lv_image_get_src_width(ui->g_logo), h = lv_image_get_src_height(ui->g_logo);
			int bw = h > 0 ? (int)(64 * w / h) : 300;
			lv_obj_set_width(ui->g_logo, bw > 420 ? 420 : bw);
		}
	}
	bool has_logo = ui->theme && !lv_obj_is_hidden(ui->g_logo);
	lv_obj_set_hidden(ui->g_bar, has_logo);
	lv_obj_set_hidden(ui->g_title, has_logo);
	lv_obj_set_style_bg_color(ui->g_bar, hex(acc), 0);
	lv_label_set_text(ui->g_title, s->info->name);
	std::string crumb;
	for (size_t i = 1; i < ui->stack.size(); i++) {
		if (!crumb.empty()) crumb += "  " LV_SYMBOL_RIGHT "  ";
		crumb += s->entries[ui->stack[i].folder].name;
	}
	lv_label_set_text(ui->g_crumb, crumb.c_str());
	if (has_logo) {  // crumbs beside the logo
		lv_obj_set_pos(ui->g_crumb, MARGIN + lv_obj_get_width(ui->g_logo) + 24, 38);
		lv_obj_set_width(ui->g_crumb, 760 - lv_obj_get_width(ui->g_logo));
	} else {
		lv_obj_set_pos(ui->g_crumb, MARGIN + 22, 54);
		lv_obj_set_width(ui->g_crumb, 900);
	}
	lv_obj_set_y(ui->g_title, crumb.empty() ? 30 : 16);
	lv_obj_set_y(ui->g_bar, crumb.empty() ? 30 : 20);
	lv_obj_set_height(ui->g_bar, crumb.empty() ? 32 : 56);
	lv_label_set_text_fmt(ui->g_count, "%lu / %lu", (unsigned long)(count ? lv.sel + 1 : 0), (unsigned long)count);

	for (int r = 0; r < ROWS; r++) {
		Row& row = ui->rows[r];
		uint32_t idx = lv.top + r;
		if (idx >= count) {
			lv_obj_set_hidden(row.obj, true);
			continue;
		}
		lv_obj_set_hidden(row.obj, false);
		const rm_entry_t* e = &s->entries[ui->list[idx]];
		bool sel = idx == lv.sel;
		lv_obj_set_style_bg_color(row.obj, hex(acc), 0);
		lv_obj_set_style_bg_opa(row.obj, sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
		lv_obj_set_style_text_color(row.name, hex(sel ? 0xFFFFFF : COL_TEXT), 0);
		lv_obj_set_style_text_color(row.right, hex(sel ? 0xFFFFFF : COL_DIM), 0);
		if (e->is_folder) {
			lv_label_set_text_fmt(row.name, LV_SYMBOL_DIRECTORY "  %s", e->name);
			lv_label_set_text_fmt(row.right, "%lu", (unsigned long)e->game_count);
		} else {
			lv_label_set_text(row.name, e->name);
			if (rm_catalog_is_favorites(s)) {  // all hearts here: say whose game it is
				const rm_system_t* gs;
				uint32_t gi;
				rm_catalog_resolve(s, ui->list[idx], &gs, &gi);
				lv_label_set_text(row.right, gs->info->short_name);
			} else {
				lv_label_set_text(row.right, e->favorite ? "\xE2\x99\xA5" : "");
			}
		}
	}

	// Scrollbar.
	int track = ROWS * ROW_H - 2;
	if (count > ROWS) {
		int h = track * ROWS / (int)count;
		if (h < 24) h = 24;
		int y = (int)((int64_t)(track - h) * lv.top / (count - ROWS));
		lv_obj_set_hidden(ui->scroll_track, false);
		lv_obj_set_height(ui->scroll_thumb, h);
		lv_obj_set_y(ui->scroll_thumb, y);
	} else {
		lv_obj_set_hidden(ui->scroll_track, true);
	}

	// Details: text now, art once the selection settles.
	lv_obj_set_hidden(ui->cover, true);
	lv_obj_set_hidden(ui->logo, true);
	lv_obj_set_style_border_color(ui->cover_ph, hex(acc), 0);
	lv_obj_set_hidden(ui->g_empty, count != 0);
	for (lv_obj_t* o : {ui->cover_ph, ui->d_title, ui->d_line1, ui->d_line2, ui->d_line3, ui->d_desc})
		lv_obj_set_hidden(o, count == 0);
	if (!count) {
		for (int i = 0; i < 5; i++) lv_obj_set_hidden(ui->rating[i], true);
		return;
	}
	const rm_entry_t* e = &s->entries[ui->list[lv.sel]];
	lv_label_set_text(ui->d_title, e->name);
	if (e->is_folder) {
		lv_obj_set_style_text_font(ui->cover_ph_label, rm_font(48), 0);
		lv_label_set_text(ui->cover_ph_label, LV_SYMBOL_DIRECTORY);
		lv_obj_set_hidden(ui->cover_ph_label, false);
		lv_obj_set_hidden(ui->cover_console, true);
		lv_label_set_text_fmt(ui->d_line1, "%lu games", (unsigned long)e->game_count);
		lv_label_set_text(ui->d_line2, "");
		lv_label_set_text(ui->d_line3, "");
		lv_label_set_text(ui->d_desc, e->desc);
		for (int i = 0; i < 5; i++) lv_obj_set_hidden(ui->rating[i], true);
	} else {
		lv_obj_set_style_text_font(ui->cover_ph_label, rm_font(28), 0);
		lv_label_set_text(ui->cover_ph_label, e->name);  // no picture at all: the game's name
		cover_stand_in(!*cover_of(e));
		int year = rm_release_year(e->release);
		std::string l1;
		if (year) l1 += std::to_string(year);
		if (*e->developer) l1 += (l1.empty() ? "" : "  " LV_SYMBOL_BULLET "  ") + std::string(e->developer);
		if (l1.empty()) l1 = e->file;  // no gamelist: show the file name
		lv_label_set_text(ui->d_line1, l1.c_str());
		lv_label_set_text(ui->d_line2, e->genre);
		if (*e->players)
			lv_label_set_text_fmt(ui->d_line3, "%s %s", e->players, strcmp(e->players, "1") ? "players" : "player");
		else lv_label_set_text(ui->d_line3, "");
		lv_label_set_text(ui->d_desc, *e->desc ? e->desc : "");
		int filled = e->rating < 0 ? -1 : (int)(e->rating * 5 + 0.5f);
		for (int i = 0; i < 5; i++) {
			if (filled < 0) {
				lv_obj_set_hidden(ui->rating[i], true);
				continue;
			}
			lv_obj_set_hidden(ui->rating[i], false);
			lv_obj_set_style_bg_color(ui->rating[i], hex(i < filled ? acc : COL_TRACK), 0);
		}
	}
	place_details(!e->is_folder && *e->marquee);  // the art itself is deferred: reading it here held up scrolling
	lv_obj_set_hidden(ui->cover, true);
	lv_obj_set_hidden(ui->logo, true);
	lv_timer_reset(ui->art_timer);
	lv_timer_resume(ui->art_timer);
}

// ---- View switching --------------------------------------------------------

void show_systems() {
	ui->view = View::SYSTEMS;
	lv_obj_set_hidden(ui->games_view, true);
	lv_obj_set_hidden(ui->systems_view, false);
	update_systems_view(false);
	restore_view_hints();
}

void show_games() {
	ui->view = View::GAMES;
	ui->stack = ui->remembered[ui->sys];
	if (ui->stack.empty()) ui->stack.push_back({RM_ENTRY_NONE, 0, 0});
	lv_obj_set_hidden(ui->systems_view, true);
	lv_obj_set_hidden(ui->games_view, false);
	build_list(RM_ENTRY_NONE);
	update_games_view();
	restore_view_hints();
}

// Shows `entry` of system `sys` in its game list, selected.
void goto_game(size_t sys, uint32_t entry) {
	if (ui->view == View::GAMES) ui->remembered[ui->sys] = ui->stack;
	ui->sys = sys;
	ui->pano_steps = (int32_t)sys;
	update_systems_view(false);
	show_games();
	select_entry(entry);
	update_games_view();
}

void close_modal() {
	if (!ui->modal) return;
	lv_obj_delete(ui->modal);
	ui->modal = ui->modal_body = ui->modal_hint = nullptr;
	ui->busy_note.clear();
}

// ---- Main menu --------------------------------------------------------------

uint32_t menu_accent() {
	return rm_catalog_system_count() ? accent() : 0x58A6FF;
}

void restore_view_hints() {
	if (rm_catalog_system_count() == 0) set_hints({{"START", "Menu"}});
	else if (ui->view == View::SYSTEMS)
		set_hints({{LV_SYMBOL_LEFT " " LV_SYMBOL_RIGHT, "Choose"},
		           {"A", "Open"},
		           {"START", "Menu"},
		           {"SELECT", "Quick access"}});
	else
		set_hints({{"A", "Play"},
		           {"B", "Back"},
		           {"L  R", "Page"},
		           {LV_SYMBOL_LEFT " " LV_SYMBOL_RIGHT, "System"},
		           {"START", "Menu"},
		           {"SELECT", "Options"}});
}

const char* signal_word(int rssi) {
	return rssi >= -55 ? "Strong" : rssi >= -67 ? "Good" : rssi >= -78 ? "Fair" : "Weak";
}

// Network settings' rows, from the Wi-Fi manager (src/net/rm_net.h).
bool net_info(const char* id, char* out, size_t cap) {
	rm_net_state_t st;
	rm_net_get(&st);
	bool connected = st.module && st.status == HAL_NET_CONNECTED;
	if (!strcmp(id, "net.status")) {
		if (!st.enabled) snprintf(out, cap, "Off");
		else if (st.message[0]) snprintf(out, cap, "%.60s", st.message);
		else if (!st.module) snprintf(out, cap, "Starting...");
		else if (st.joining) snprintf(out, cap, "Connecting...");
		else if (connected) snprintf(out, cap, "Connected");
		else snprintf(out, cap, "Not connected");
	} else if (!strcmp(id, "net.ssid")) {
		char saved[40];
		if ((connected || st.joining) && st.ssid[0]) snprintf(out, cap, "%s", st.ssid);
		else if (rm_net_saved_ssid(saved, sizeof(saved))) snprintf(out, cap, "%s (saved)", saved);
		else snprintf(out, cap, "None");
	} else if (!strcmp(id, "net.rssi")) {
		if (connected && st.rssi) snprintf(out, cap, "%s, %d dBm", signal_word(st.rssi), st.rssi);
		else snprintf(out, cap, "-");
	} else if (!strcmp(id, "net.ip")) {
		snprintf(out, cap, "%s", connected && st.ip[0] ? st.ip : "-");
	} else if (!strcmp(id, "net.url")) {
		if (!rm_settings_get("net.web")) snprintf(out, cap, "Off");
		else if (connected && st.ip[0]) snprintf(out, cap, "http://%s", st.ip);
		else snprintf(out, cap, "Needs Wi-Fi");
	} else if (!strcmp(id, "scrape.status")) {
		rm_scrape_status_t s;
		rm_scrape_get(&s);
		if (s.running && s.total)
			snprintf(out, cap, "%.20s %u/%u%s %.30s", s.system, (unsigned)s.done, (unsigned)s.total,
			         s.paused ? " (paused)" : "", s.game);
		else if (s.running) snprintf(out, cap, "%.20s: %.40s", s.system, s.game);
		else if (s.update_waiting) snprintf(out, cap, "Done. Leave the menu to see the art");
		else snprintf(out, cap, "%s", s.message[0] ? s.message : "Not running");
	} else if (!strcmp(id, "net.note")) {
		out[0] = 0;
	} else {
		return false;
	}
	return true;
}

void info_text(const char* id, char* out, size_t cap) {
	if (!strcmp(id, "time.now")) {
		rm_time_format(rm_net_now(), rm_settings_get("ui.clock") == 2, true, out, cap);
		if (!out[0]) snprintf(out, cap, "Not set (it comes from Wi-Fi)");
		return;
	}
	if (!strcmp(id, "library")) {
		uint32_t games = 0;
		size_t systems = 0;
		for (size_t i = 0; i < rm_catalog_system_count(); i++) {
			if (rm_catalog_is_favorites(rm_catalog_system(i))) continue;  // the same games again
			games += rm_catalog_system(i)->game_count;
			systems++;
		}
		snprintf(out, cap, "%lu games, %u systems", (unsigned long)games, (unsigned)systems);
		return;
	}
	if ((!strncmp(id, "net.", 4) || !strncmp(id, "scrape.", 7)) && net_info(id, out, cap)) return;
	if (ui->platform.info && ui->platform.info(id, out, cap, ui->platform.ctx)) return;
	snprintf(out, cap, "-");
}

void build_menu() {
	lv_obj_t* o = ui->menu_overlay =
		box(lv_screen_active(), 0, 0, LAUNCHER_WIDTH, LAUNCHER_HEIGHT, 0x000000, LV_OPA_70);
	lv_obj_t* p = ui->menu_panel = box(o, (LAUNCHER_WIDTH - MENU_W) / 2, 0, MENU_W, 100, COL_CARD);
	lv_obj_set_style_radius(p, 18, 0);
	lv_obj_set_style_border_width(p, 2, 0);
	// No clip_corner: it draws the whole panel into a layer and masks it on
	// every redraw (slow on the board), and nothing inside reaches the corners.
	ui->menu_title = text(p, rm_font(28), COL_TEXT, 28, 24, MENU_W - 56);
	for (int r = 0; r < MENU_ROWS; r++) {
		MenuRow& m = ui->menu_rows[r];
		m.obj = box(p, 14, MENU_TITLE_H + r * MENU_ROW_H, MENU_W - 28, MENU_ROW_H - 4, 0, LV_OPA_TRANSP);
		lv_obj_set_style_radius(m.obj, 10, 0);
		m.icon = text(m.obj, rm_font(20), COL_DIM, 16, MENU_TEXT_Y);
		m.label = text(m.obj, rm_font(20), COL_TEXT, 54, MENU_TEXT_Y, 430);
		m.value = text(m.obj, rm_font(20), COL_DIM, 0, MENU_TEXT_Y);
		lv_obj_set_align(m.value, LV_ALIGN_TOP_RIGHT);
		// Switch for on/off settings.
		m.toggle = box(m.obj, 0, 0, 56, 30, COL_TRACK);
		lv_obj_set_align(m.toggle, LV_ALIGN_RIGHT_MID);
		lv_obj_set_x(m.toggle, -18);
		lv_obj_set_style_radius(m.toggle, 15, 0);
		m.knob = box(m.toggle, 4, 4, 22, 22, 0xFFFFFF);
		lv_obj_set_style_radius(m.knob, 11, 0);
		// Bar for ranges, value text to its right.
		m.track = box(m.obj, 0, 0, 200, 8, COL_TRACK);
		lv_obj_set_align(m.track, LV_ALIGN_RIGHT_MID);
		lv_obj_set_x(m.track, -96);
		lv_obj_set_style_radius(m.track, 4, 0);
		m.fill = box(m.track, 0, 0, 100, 8, 0xFFFFFF);
		lv_obj_set_style_radius(m.fill, 4, 0);
	}
	// Scroll bar, shown when a menu has more items than rows.
	ui->menu_track = box(p, MENU_W - 9, MENU_TITLE_H, 4, 100, COL_TRACK);
	lv_obj_set_style_radius(ui->menu_track, 2, 0);
	ui->menu_thumb = box(ui->menu_track, 0, 0, 4, 40, COL_DIM);
	lv_obj_set_style_radius(ui->menu_thumb, 2, 0);
}

// render_menu() runs on every button press. LVGL redraws an object whenever
// a property is set, even to the value it has, so setting every row's text,
// colors and visibility each time redrew the whole panel (and the paused
// game and the dim layer under it): 85-320 ms a press on the board. These
// change only what differs, so moving the cursor redraws two rows.
void m_text(lv_obj_t* l, const char* t) {
	if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}
void m_text_fmt(lv_obj_t* l, const char* fmt, ...) {
	char buf[160];
	va_list ap;
	// __builtin_va_start, not va_start: GCC 16 headers map va_start to
	// __builtin_c23_va_start under -std=gnu++26, which clangd (clang) lacks.
	__builtin_va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	m_text(l, buf);
}
void m_hidden(lv_obj_t* o, bool h) {
	if (lv_obj_is_hidden(o) != h) lv_obj_set_hidden(o, h);  // (lv_obj_has_flag() is deprecated, and logs so)
}
void m_text_color(lv_obj_t* o, lv_color_t c) {
	if (!lv_color_eq(lv_obj_get_style_text_color(o, LV_PART_MAIN), c)) lv_obj_set_style_text_color(o, c, 0);
}
void m_bg_color(lv_obj_t* o, lv_color_t c) {
	if (!lv_color_eq(lv_obj_get_style_bg_color(o, LV_PART_MAIN), c)) lv_obj_set_style_bg_color(o, c, 0);
}
void m_bg_opa(lv_obj_t* o, lv_opa_t a) {
	if (lv_obj_get_style_bg_opa(o, LV_PART_MAIN) != a) lv_obj_set_style_bg_opa(o, a, 0);
}
void m_border_color(lv_obj_t* o, lv_color_t c) {
	if (!lv_color_eq(lv_obj_get_style_border_color(o, LV_PART_MAIN), c)) lv_obj_set_style_border_color(o, c, 0);
}
void m_x(lv_obj_t* o, int32_t x) {
	if (lv_obj_get_style_x(o, LV_PART_MAIN) != x) lv_obj_set_x(o, x);
}
void m_y(lv_obj_t* o, int32_t y) {
	if (lv_obj_get_style_y(o, LV_PART_MAIN) != y) lv_obj_set_y(o, y);
}
void m_width(lv_obj_t* o, int32_t w) {
	if (lv_obj_get_style_width(o, LV_PART_MAIN) != w) lv_obj_set_width(o, w);
}
void m_height(lv_obj_t* o, int32_t h) {
	if (lv_obj_get_style_height(o, LV_PART_MAIN) != h) lv_obj_set_height(o, h);
}

// A setting that does nothing right now, shown grayed out and left alone,
// with why in place of its value.
// The board's (launcher_set_unavailable), then the launcher's own.
std::vector<std::pair<std::string, std::string>> g_unavailable;

void menu_hints();

const char* setting_unavailable(const char* id) {
	for (const auto& u : g_unavailable)
		if (u.first == id) return u.second.c_str();
	if (!strcmp(id, "ui.card_art") && ui->theme)
		return "Not available on this theme";  // themes draw their own systems view
	return nullptr;
}

void render_menu() {
	const MenuLevel& lv = ui->menu.back();
	const Menu& menu = menus()[lv.menu];
	uint32_t acc = menu_accent();
	int n = (int)menu.items.size();
	int visible = n < MENU_ROWS ? n : MENU_ROWS;
	int h = MENU_TITLE_H + visible * MENU_ROW_H + 18;
	m_height(ui->menu_panel, h);
	m_y(ui->menu_panel, (HINT_Y - h) / 2 + 4);
	m_hidden(ui->menu_track, n <= MENU_ROWS);
	if (n > MENU_ROWS) {
		int track = visible * MENU_ROW_H - 4;
		int th = track * visible / n;
		m_height(ui->menu_track, track);
		m_height(ui->menu_thumb, th);
		m_y(ui->menu_thumb, (track - th) * lv.top / (n - visible));
	}
	m_border_color(ui->menu_panel, hex(acc));
	std::string title = menu.title;
	if (lv.menu == M_VIEW) title += std::string("  " LV_SYMBOL_BULLET "  ") + cur_sys()->info->short_name;
	if (lv.menu == M_INGAME) title = ui->ingame_title;
	if (ui->menu.size() > 1) title = std::string(LV_SYMBOL_LEFT "  ") + title;
	m_text(ui->menu_title, title.c_str());

	for (int r = 0; r < MENU_ROWS; r++) {
		MenuRow& m = ui->menu_rows[r];
		int idx = lv.top + r;
		m_hidden(m.obj, idx >= n);
		if (idx >= n) continue;
		const MenuItem& it = menu.items[idx];
		bool sel = idx == lv.sel;
		m_bg_color(m.obj, hex(acc));
		m_bg_opa(m.obj, sel ? LV_OPA_COVER : LV_OPA_TRANSP);
		uint32_t fg = sel ? 0xFFFFFF : COL_TEXT, dim = sel ? 0xFFFFFF : COL_DIM;
		m_text(m.icon, it.icon);
		m_text_color(m.icon, hex(dim));
		m_x(m.label, *it.icon ? 54 : 18);
		m_text(m.label, it.label);
		m_text_color(m.label, hex(fg));
		m_text_color(m.value, hex(dim));
		m_x(m.value, -18);
		m_hidden(m.value, false);
		m_hidden(m.toggle, true);
		m_hidden(m.track, true);

		char v[96];
		switch (it.type) {
			case MI::SUB:
				if (rm_settings_choices(it.id)) {  // a list to pick from: what is picked now
					rm_settings_format(it.id, v, sizeof(v));
					m_text_fmt(m.value, "%s   " LV_SYMBOL_RIGHT, v);
				} else {
					m_text(m.value, LV_SYMBOL_RIGHT);
				}
				break;
			case MI::PICK: m_text(m.value, rm_settings_get(it.id) == it.sub ? LV_SYMBOL_OK : ""); break;
			case MI::ACTION: m_text(m.value, ""); break;
			case MI::HEADER: {  // "NES settings", a divider the cursor skips
				m_text_fmt(m.label, "%s %s", game_sys()->info->short_name, it.label);
				m_text_color(m.label, hex(acc));
				m_bg_opa(m.obj, LV_OPA_TRANSP);
				m_text(m.value, "");
				break;
			}
			case MI::NETWORK: {  // a scanned network: joined, or its signal and lock
				const hal_net_ap_t& ap = g_wifi_aps[(size_t)it.sub];
				rm_net_state_t st;
				rm_net_get(&st);
				bool here = !strcmp(st.ssid, ap.ssid);
				if (here && st.module && st.status == HAL_NET_CONNECTED && !st.joining) m_text(m.value, "Connected");
				else if (here && st.joining) m_text(m.value, "Connecting...");
				else
					m_text_fmt(m.value, "%s   %s", signal_word(ap.rssi),
					           ap.open ? "Open" : LV_SYMBOL_EYE_CLOSE " Secured");
				break;
			}
			case MI::FAVORITE: {  // a heart, filled when it's a favorite
				bool fav = selected() && selected()->favorite;
				m_text(m.value, fav ? "\xE2\x99\xA5" : "\xE2\x99\xA1");
				if (fav) m_text_color(m.value, hex(sel ? 0xFFFFFF : acc));
				break;
			}
			case MI::SYSSET: {
				const char* sys = game_sys()->info->id;
				int ov = rm_settings_override(it.id, sys);
				const rm_setting_def_t* d = rm_settings_def(it.id);
				char g[48];
				rm_settings_format(it.id, g, sizeof(g));
				if (ov < 0) snprintf(v, sizeof(v), "Default (%s)", g);
				else if (d->type == RM_SET_BOOL) snprintf(v, sizeof(v), "%s", ov ? "On" : "Off");
				else snprintf(v, sizeof(v), "%s", d->choices[ov]);
				if (sel) m_text_fmt(m.value, LV_SYMBOL_LEFT "   %s   " LV_SYMBOL_RIGHT, v);
				else m_text(m.value, v);
				if (ov >= 0) m_text_color(m.value, hex(sel ? 0xFFFFFF : COL_TEXT));  // overridden: brighter
				break;
			}
			case MI::REMAP: {
				if (ui->capture == &it) {
					m_text(m.value, "Press a button...");
					break;
				}
				rm_controls_format(it.id, (size_t)it.sub, v, sizeof(v));
				if (sel) m_text_fmt(m.value, LV_SYMBOL_LEFT "   %s   " LV_SYMBOL_RIGHT, v);
				else m_text(m.value, v);
				if (!rm_controls_is_default(it.id, (size_t)it.sub))
					m_text_color(m.value, hex(sel ? 0xFFFFFF : COL_TEXT));  // remapped: brighter
				break;
			}
			case MI::REMAPSYS: m_text(m.value, LV_SYMBOL_RIGHT); break;
			case MI::LETTER: {
				const rm_entry_t* e = selected();
				char l[2] = {e ? letter_of(e->name) : '-', 0};
				if (sel && e) m_text_fmt(m.value, LV_SYMBOL_LEFT "   %s   " LV_SYMBOL_RIGHT, l);
				else m_text(m.value, l);
				break;
			}
			case MI::INFO:
				info_text(it.id, v, sizeof(v));
				m_text(m.value, v);
				break;
			case MI::SET: {
				const rm_setting_def_t* d = rm_settings_def(it.id);
				int val = rm_settings_get(it.id);
				if (const char* why = setting_unavailable(it.id)) {
					m_text_color(m.label, hex(sel ? 0xFFFFFF : COL_OFF));
					m_text_color(m.value, hex(sel ? 0xFFFFFF : COL_OFF));
					m_text(m.value, why);
					break;
				}
				if (d && d->type == RM_SET_BOOL) {
					m_hidden(m.value, true);
					m_hidden(m.toggle, false);
					m_bg_color(m.toggle, hex(val ? (sel ? 0xFFFFFF : acc) : COL_TRACK));
					m_bg_opa(m.toggle, val && sel ? LV_OPA_40 : LV_OPA_COVER);
					m_x(m.knob, val ? 30 : 4);
				} else if (d && d->type == RM_SET_RANGE && (d->max - d->min) / d->step >= 10) {
					m_hidden(m.track, false);
					m_width(m.fill, 200 * (val - d->min) / (d->max - d->min));
					m_bg_color(m.fill, hex(sel ? 0xFFFFFF : acc));
					m_bg_color(m.track, hex(COL_TRACK));
					rm_settings_format(it.id, v, sizeof(v));
					m_text(m.value, v);
				} else {
					rm_settings_format(it.id, v, sizeof(v));
					if (sel) m_text_fmt(m.value, LV_SYMBOL_LEFT "   %s   " LV_SYMBOL_RIGHT, v);
					else m_text(m.value, v);
				}
				break;
			}
		}
	}
	if (!ui->kb.root) menu_hints();  // "Not available" on a grayed-out row
}

void open_menu(int which) {
	fit_menus();
	ui->menu.assign(1, {which, 0, 0});
	if (!ui->menu_overlay) build_menu();
	lv_obj_set_hidden(ui->menu_overlay, false);
	lv_obj_move_foreground(ui->menu_overlay);
	lv_obj_move_foreground(ui->hints);
	render_menu();
}

void close_menu() {
	ui->menu.clear();
	ui->capture = nullptr;
	if (ui->menu_overlay) lv_obj_set_hidden(ui->menu_overlay, true);
	if (ui->ingame) {  // back under the launcher's own screen
		ui->ingame = false;
		if (ui->menu_overlay) lv_obj_set_parent(ui->menu_overlay, lv_screen_active());
		lv_obj_set_parent(ui->hints, lv_screen_active());
		lv_obj_set_pos(ui->hints, MARGIN, HINT_Y);
	}
	restore_view_hints();
}

void rebuild_systems_view() {
	lv_obj_delete(ui->systems_view);
	ui->cards.clear();
	build_systems_view(lv_screen_active());
	lv_obj_move_to_index(ui->systems_view, 0);
	lv_obj_set_hidden(ui->systems_view, ui->view != View::SYSTEMS);
	update_systems_view(false);
}

void setting_changed(const char* key) {
	int v = rm_settings_get(key);
	if (const char* at = strchr(key, '@')) {  // a per-system override ("game.aspect@nes")
		std::string base(key, at - key);
		v = rm_settings_override(base.c_str(), at + 1);
	}
	if (!strcmp(key, "ui.hints")) lv_obj_set_hidden(ui->hints, !v);
	else if (!strcmp(key, "ui.card_art") && !ui->theme) rebuild_systems_view();
	else if (!strcmp(key, "ui.theme")) ui->rebuild = true;  // after input handling
	else if (!strcmp(key, "net.wifi")) rm_net_enable(v != 0);
	else if (!strcmp(key, "net.web")) rm_net_web(v != 0);
	else if (!strcmp(key, "system.timezone") || !strcmp(key, "ui.clock")) {
		if (!strcmp(key, "system.timezone")) rm_time_set_zone(v);
		ui->clock_text.clear();  // shown again at the next tick
	} else if (!strncmp(key, "view.", 5) && ui->view == View::GAMES) {
		// Re-sort/filter, staying on the same game where it is still shown.
		const rm_entry_t* e = selected();
		if (e) select_entry((uint32_t)(e - cur_sys()->entries));
		else build_list(RM_ENTRY_NONE);
		update_games_view();
	}
	if (ui->platform.setting_changed) ui->platform.setting_changed(key, v, ui->platform.ctx);
	lv_timer_reset(ui->save_timer);
	lv_timer_resume(ui->save_timer);
}

// A button was remapped: saved like any setting, under its "map." key.
void remap_changed(const char* system, size_t i) {
	const rm_control_layout_t* l = rm_controls_for(system);
	if (!l || i >= l->count) return;
	char key[64];
	snprintf(key, sizeof(key), "map.%s.%s", l->system, l->controls[i].key);
	setting_changed(key);
}

// "Save as program": asks for a name, and again if there is one like it.
void program_ask(const std::string& title, const std::string& text, const std::string& replace) {
	kb_open(
		title,
		[replace](const std::string& name) {
			if (name.find_first_not_of(" .") == std::string::npos) return;
			char out[8];
			if (name != replace &&
		        ui->platform.info(("game.program.exists:" + name).c_str(), out, sizeof(out), ui->platform.ctx))
				return program_ask("There is one by that name. Done again replaces it", name, name);
			static std::string id;
			id = "game.program:" + name;
			static MenuItem save;
			save = {MI::ACTION, "", "Save as program", id.c_str(), 0, nullptr};
			ui->pending = &save;
		},
		text);
}

void run_action(const MenuItem& it) {
	if (!strcmp(it.id, "program.save")) {
		char name[128] = "";
		ui->platform.info("game.program", name, sizeof(name), ui->platform.ctx);
		return program_ask("Name of the program", name, "");
	}
	if (!strcmp(it.id, "game.resume")) return close_menu();
	if (!strcmp(it.id, "net.rescan")) {
		rm_net_scan();
		fit_wifi_menu();
		render_menu();
		return;
	}
	if (!strcmp(it.id, "net.other")) {  // a hidden network: its name, then its password
		kb_open("Network name", [](const std::string& name) {
			if (name.empty()) return;
			std::string ssid = name;
			kb_open("Password for " + ssid + " (blank if open)",
			        [ssid](const std::string& pw) { wifi_join(ssid, pw); });
		});
		return;
	}
	if (!strcmp(it.id, "controls.reset")) {
		if (g_remap_sys && rm_controls_reset(g_remap_sys)) remap_changed(g_remap_sys, 0);
		render_menu();
		return;
	}
	if (!strcmp(it.id, "settings.reset")) {
		rm_settings_reset();
		for (size_t i = 0; i < RM_SETTING_COUNT; i++) setting_changed(RM_SETTINGS[i].key);
		render_menu();
		launcher_message("Settings reset", "Every setting is back to its default.");
		return;
	}
	if (!strcmp(it.id, "scrape.sys") || !strcmp(it.id, "scrape.all")) {
		rm_scrape_status_t ss;
		rm_scrape_get(&ss);
		if (ss.running) return launcher_message("Already scraping", "Stop it first, or wait for it to finish.");
		rm_net_state_t st;
		rm_net_get(&st);
		if (!st.module || st.status != HAL_NET_CONNECTED)
			return launcher_message("Needs Wi-Fi", "Join a network in Network settings first.");
		bool all = !strcmp(it.id, "scrape.all");
		size_t added = 0;
		std::string names;
		for (size_t i = 0; i < rm_catalog_system_count(); i++) {
			const rm_system_t* s = rm_catalog_system(i);
			if (!all && i != ui->sys) continue;
			if (rm_catalog_is_favorites(s) || !rm_scrape_supported(s->info->id)) continue;
			rm_scrape_add_system(s->info->id, s->info->short_name, s->dir);
			for (uint32_t k = 0; k < s->entry_count; k++)
				if (!s->entries[k].is_folder && !s->entries[k].builtin) rm_scrape_add_game(s->entries[k].path);
			if (added++ < 3) names += std::string(names.empty() ? "" : ", ") + s->info->short_name;
		}
		if (!added)
			return launcher_message("Nothing to scrape",
			                        all ? "None of these systems has a source yet."
			                            : "There's no source for this system yet (arcade is coming).");
		rm_scrape_set_titles(rm_settings_get("scrape.shot") == 1);
		rm_scrape_start(false);
		render_menu();
		std::string body = "The scraper is getting box art, screenshots and game details for " + names +
		                   (added > 3 ? ", ..." : "") +
		                   " in the background.\n\nPress A to keep using Retro Metro while it works. It pauses while "
		                   "you play a game, and the game lists update by themselves when it's done. Progress is "
		                   "in Scraper > Status.";
		return launcher_message("Scraping started", body.c_str());
	}
	if (!strcmp(it.id, "scrape.stop")) {
		rm_scrape_stop();
		render_menu();
		return;
	}
	if (!strcmp(it.id, "scraper.about")) {
		launcher_message("About the scraper",
		                 "Free sources, no account: libretro's game databases (a file per system, matched by "
		                 "the ROM's checksum, or an arcade set's zip name, kept in /retro_metro/scraper) and "
		                 "libretro-thumbnails' box art "
		                 "and screenshots. It writes media/covers, media/screenshots and media/scraped.xml in "
		                 "each system's folder and never changes a gamelist.xml. Games already done are "
		                 "skipped; delete media/scraped.xml to do a system again.");
		return;
	}
	if (!strcmp(it.id, "scraper.help")) {
		launcher_message("Scraping your games",
		                 "Use Skyscraper on a computer with the SD card in it. For each system:\n\n"
		                 "1. Skyscraper -p nes -s screenscraper -i <card>/roms/nes\n"
		                 "2. Skyscraper -p nes -f emulationstation -i <card>/roms/nes -g <card>/roms/nes "
		                 "-o <card>/roms/nes/media -a artwork.xml --flags relative,nobrackets\n\n"
		                 "artwork.xml is in the library's extras/skyscraper folder. Full steps: "
		                 "extras/SD_CARD_LAYOUT.md.");
		return;
	}
	if (!strcmp(it.id, "screensaver")) {
		close_menu();
		ui->prev_held = LAUNCHER_A;  // the A that chose it doesn't wake it
		return saver_start();
	}
	if (!strcmp(it.id, "random") || !strcmp(it.id, "random.here")) {
		static bool seeded;
		if (!seeded) {
			srand((unsigned)lv_tick_get());
			seeded = true;
		}
		// Any game (favorites only, if that view option is on), from any
		// system or just this one.
		bool fav = rm_settings_get("view.favorites");
		std::vector<std::pair<size_t, uint32_t>> pool;
		size_t from = it.id[6] ? ui->sys : 0, to = it.id[6] ? ui->sys + 1 : rm_catalog_system_count();
		for (size_t si = from; si < to; si++) {
			const rm_system_t* s = rm_catalog_system(si);
			if (!it.id[6] && rm_catalog_is_favorites(s)) continue;  // its games are in their systems
			std::vector<uint32_t> g;
			collect_games(s, 0, s->top_count, &g);
			for (uint32_t i : g)
				if (!fav || s->entries[i].favorite) pool.push_back({si, i});
		}
		close_menu();
		if (pool.empty()) return launcher_message("No games", "There is nothing to pick from.");
		auto pick = pool[(size_t)rand() % pool.size()];
		goto_game(pick.first, pick.second);
		return;
	}
	ui->pending = &it;  // the platform's turn, once input handling is done
}

// Left/right on "Jump to letter": the next letter that has games, live.
void jump_letter(int dir) {
	if (ui->list.empty()) return;
	const rm_system_t* s = cur_sys();
	std::string letters;
	for (uint32_t i : ui->list) {
		char c = letter_of(s->entries[i].name);
		if (letters.find(c) == std::string::npos) letters += c;
	}
	std::sort(letters.begin(), letters.end());  // '#' sorts before A-Z
	char cur = letter_of(selected()->name);
	int k = (int)letters.find(cur);
	int n = (int)letters.size();
	char want = letters[(size_t)(((k + dir) % n + n) % n)];
	for (uint32_t i = 0; i < ui->list.size(); i++) {
		if (letter_of(s->entries[ui->list[i]].name) == want) {
			ui->stack.back().sel = i;
			break;
		}
	}
	update_games_view();
}

// ---- Wi-Fi: Choose a network, and the on-screen keyboard ---------------------

void menu_hints() {
	if (ui->menu.empty()) return restore_view_hints();
	const MenuLevel& lv = ui->menu.back();
	const Menu& menu = menus()[lv.menu];
	bool off = lv.sel >= 0 && lv.sel < (int)menu.items.size() && menu.items[lv.sel].type == MI::SET &&
	           setting_unavailable(menu.items[lv.sel].id);
	const char* change = off ? "Not available" : "Change";
	if (ui->ingame) set_hints({{"A", "Select"}, {"B", "Resume"}, {LV_SYMBOL_LEFT " " LV_SYMBOL_RIGHT, change}});
	else
		set_hints({{"A", "Select"},
		           {"B", "Back"},
		           {LV_SYMBOL_LEFT " " LV_SYMBOL_RIGHT, change},
		           {ui->menu.front().menu == M_MAIN ? "START" : "SELECT", "Close"}});
}

// M_WIFI from the last scan: the networks, then "Search again" and "Other network".
void fit_wifi_menu() {
	menus();
	static hal_net_ap_t aps[24];
	int n = rm_net_scan_results(aps, 24);
	rm_net_state_t st;
	rm_net_get(&st);
	g_wifi_aps.assign(aps, aps + n);
	Menu& m = g_menus[M_WIFI];
	m.items.clear();
	if (st.scanning)
		m.items.push_back({MI::INFO, LV_SYMBOL_REFRESH, "Searching for networks...", "net.note", 0, nullptr});
	else if (!n) m.items.push_back({MI::INFO, "", "No networks found", "net.note", 0, nullptr});
	for (size_t i = 0; i < g_wifi_aps.size(); i++)
		m.items.push_back({MI::NETWORK, LV_SYMBOL_WIFI, g_wifi_aps[i].ssid, "", (int)i, nullptr});
	m.items.push_back({MI::ACTION, LV_SYMBOL_REFRESH, "Search again", "net.rescan", 0, nullptr});
	m.items.push_back({MI::ACTION, LV_SYMBOL_EDIT, "Other network...", "net.other", 0, nullptr});
	for (MenuLevel& lv : ui->menu) {
		if (lv.menu != M_WIFI) continue;
		int cn = (int)m.items.size();
		if (lv.sel >= cn) lv.sel = cn - 1;
		if (lv.top > lv.sel) lv.top = lv.sel;
		if (lv.sel >= lv.top + MENU_ROWS) lv.top = lv.sel - MENU_ROWS + 1;
	}
}

// Opening TOS version or Kickstart: every one that the running computer found on the
// card, with the cursor on the one it has.
void versions_open(int menu, const char* key) {
	Menu& m = g_menus[menu];
	m.items.clear();
	const char* const* names = rm_settings_choices(key);
	for (int i = 0; names && names[i]; i++) m.items.push_back({MI::PICK, "", names[i], key, i, nullptr});
	ui->menu.back().sel = rm_settings_get(key);
}

// Opening Choose a network: Wi-Fi on if it was off, and a fresh scan.
void wifi_open() {
	if (!rm_settings_get("net.wifi") && rm_settings_set("net.wifi", 1)) setting_changed("net.wifi");
	rm_net_scan();
	fit_wifi_menu();
}

// Joins, and goes back to Network settings to watch it happen.
void wifi_join(const std::string& ssid, const std::string& password, hal_net_auth_t auth) {
	rm_net_join(ssid.c_str(), password.c_str(), auth);
	if (!ui->menu.empty() && ui->menu.back().menu == M_WIFI) ui->menu.pop_back();
	if (!ui->menu.empty()) render_menu();
}

void wifi_pick(size_t i) {
	if (i >= g_wifi_aps.size()) return;
	std::string ssid = g_wifi_aps[i].ssid;
	hal_net_auth_t auth = g_wifi_aps[i].auth;
	if (g_wifi_aps[i].open) return wifi_join(ssid, "", auth);
	kb_open("Password for " + ssid, [ssid, auth](const std::string& pw) { wifi_join(ssid, pw, auth); });
}

// Network settings and Choose a network follow the Wi-Fi manager as it works.
// The systems view's top-right: the counts, then the clock once the time
// is known (from Wi-Fi) and the Clock setting is on.
void update_header() {
	if (!ui->sys_header_right) return;
	size_t n = rm_catalog_system_count();
	uint32_t total = 0;
	for (size_t i = 0; i < n; i++) total += rm_catalog_system(i)->game_count;
	char buf[96];
	int len =
		snprintf(buf, sizeof(buf), "%u systems  " LV_SYMBOL_BULLET "  %lu games", (unsigned)n, (unsigned long)total);
	if (!ui->clock_text.empty() && len > 0 && len < (int)sizeof(buf))
		snprintf(buf + len, sizeof(buf) - len, "  " LV_SYMBOL_BULLET "  %s", ui->clock_text.c_str());
	if (ui->header_text == buf) return;
	ui->header_text = buf;
	lv_label_set_text(ui->sys_header_right, buf);
}

// Each tick: the clock's text; when the minute turns, the header, and
// System settings' "Date & time" if it's open.
void clock_tick() {
	int mode = rm_settings_get("ui.clock");
	char now[24] = "";
	if (mode) rm_time_format(rm_net_now(), mode == 2, false, now, sizeof(now));
	if (ui->clock_text == now && !ui->header_text.empty()) return;
	ui->clock_text = now;
	update_header();
	if (!ui->menu.empty() && ui->menu.back().menu == M_SYSTEM && !ui->kb.root) render_menu();
}

// ---- Screen saver -----------------------------------------------------------
// After "Screen saver" minutes with no button in the launcher (never in a
// game: launcher_input() doesn't run then, and the in-game menu doesn't
// count), one of: a slideshow of the games' screenshots and box art, the
// launcher dimmed, or black. Any button wakes it, back where the launcher was;
// that press does nothing else.
// The slideshow and black are a screen of their own, so the launcher's
// animations stop drawing underneath; dim is an overlay on top.

enum { SAVER_SLIDES, SAVER_DIM, SAVER_BLACK };
const uint32_t SAVER_SLIDE_MS = 8000;
const uint32_t SAVER_MINUTES[] = {0, 1, 5, 10};  // the "Screen saver" choices

// A random game with a screenshot or box art (Favorites skipped: its games
// are in their systems too). NULL if there's none.
const rm_entry_t* saver_pick(const rm_system_t** sys_out) {
	size_t total = 0;
	for (size_t i = 0; i < rm_catalog_system_count(); i++) {
		const rm_system_t* s = rm_catalog_system(i);
		if (rm_catalog_is_favorites(s)) continue;
		for (uint32_t k = 0; k < s->entry_count; k++) {
			const rm_entry_t* e = &s->entries[k];
			if (!e->is_folder && ((e->image && *e->image) || (e->thumbnail && *e->thumbnail))) total++;
		}
	}
	if (!total) return nullptr;
	size_t want = (size_t)(lv_rand(0, (uint32_t)total - 1));
	for (size_t i = 0; i < rm_catalog_system_count(); i++) {
		const rm_system_t* s = rm_catalog_system(i);
		if (rm_catalog_is_favorites(s)) continue;
		for (uint32_t k = 0; k < s->entry_count; k++) {
			const rm_entry_t* e = &s->entries[k];
			if (e->is_folder || !((e->image && *e->image) || (e->thumbnail && *e->thumbnail))) continue;
			if (!want--) {
				*sys_out = s;
				return e;
			}
		}
	}
	return nullptr;
}

// The slideshow keeps no pictures: it hardly ever shows one twice.
void saver_forget() {
	lv_image_cache_drop(nullptr);
	art_mem_trim(0);
}

// The next slide: the screenshot large on one side (sides swap each time,
// so nothing stays put on the screen), the box art, name, system and year on
// the other. Without a screenshot the box art takes the big space.
void saver_slide(lv_timer_t* = nullptr) {
	if (!ui || ui->saver_style != SAVER_SLIDES) return;
	const rm_system_t* s = nullptr;
	const rm_entry_t* e = saver_pick(&s);
	static const rm_entry_t* last;
	for (int tries = 0; e && e == last && tries < 4; tries++) e = saver_pick(&s);  // not the same one twice
	last = e;
	if (!e) {  // no art on the card: just the name, moving about
		lv_obj_set_hidden(ui->saver_shot, true);
		lv_obj_set_hidden(ui->saver_cover, true);
		lv_obj_set_hidden(ui->saver_info, true);
		lv_label_set_text(ui->saver_name, "RETRO METRO");
		lv_obj_set_pos(ui->saver_name, (int32_t)lv_rand(40, LAUNCHER_WIDTH - 340),
		               (int32_t)lv_rand(40, LAUNCHER_HEIGHT - 80));
		return;
	}
	saver_forget();
	ui->saver_left = !ui->saver_left;
	const int BIG_W = 860, BIG_H = 640, COL_W = 300, M = 40;
	int big_x = ui->saver_left ? M : LAUNCHER_WIDTH - M - BIG_W;
	int col_x = ui->saver_left ? LAUNCHER_WIDTH - M - COL_W : M;
	bool shot = e->image && *e->image && file_exists(e->image);
	// The big picture, scaled to fit (screenshots are small: 256x224 and the like).
	lv_obj_t* big = ui->saver_shot;
	set_art(big, shot ? e->image : e->thumbnail, shot ? ArtVariant::NONE : ArtVariant::COVER);
	if (!lv_obj_is_hidden(big)) {
		int32_t w = lv_image_get_src_width(big), h = lv_image_get_src_height(big);
		uint32_t scale = 256;
		if (w > 0 && h > 0) {
			uint32_t sw = (uint32_t)(BIG_W * 256 / w), sh = (uint32_t)(BIG_H * 256 / h);
			scale = sw < sh ? sw : sh;
		}
		lv_image_set_scale(big, scale);
		lv_obj_set_size(big, BIG_W, BIG_H);
		lv_obj_set_pos(big, big_x, M);
	}
	// The column: box art (when the big one is the screenshot), name, system and year.
	int y = M + 20;
	if (shot) set_art(ui->saver_cover, e->thumbnail, ArtVariant::COVER);
	else lv_obj_set_hidden(ui->saver_cover, true);
	if (!lv_obj_is_hidden(ui->saver_cover)) {
		lv_obj_set_pos(ui->saver_cover, col_x + (COL_W - COVER_W) / 2, y);
		y += COVER_H + 24;
	}
	lv_obj_set_pos(ui->saver_name, col_x, y);
	lv_obj_set_width(ui->saver_name, COL_W);
	lv_label_set_text(ui->saver_name, e->name);
	lv_obj_update_layout(ui->saver_name);
	y += lv_obj_get_height(ui->saver_name) + 10;
	std::string info = s->info->short_name;
	if (int year = rm_release_year(e->release)) info += "  " LV_SYMBOL_BULLET "  " + std::to_string(year);
	lv_label_set_text(ui->saver_info, info.c_str());
	lv_obj_set_pos(ui->saver_info, col_x, y);
	lv_obj_set_hidden(ui->saver_info, false);
}

void saver_start() {
	if (!ui || ui->saver_style >= 0) return;
	int style = rm_settings_get("ui.saver_style");
	ui->saver_style = style;
	if (style == SAVER_DIM) {
		ui->saver = box(lv_layer_top(), 0, 0, LAUNCHER_WIDTH, LAUNCHER_HEIGHT, 0x000000, LV_OPA_70);
		lv_obj_move_foreground(ui->saver);  // over the button hints too
		return;
	}
	ui->saver_prev = lv_screen_active();
	ui->saver = lv_obj_create(nullptr);
	lv_obj_remove_style_all(ui->saver);
	lv_obj_set_size(ui->saver, LAUNCHER_WIDTH, LAUNCHER_HEIGHT);
	lv_obj_set_style_bg_color(ui->saver, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(ui->saver, LV_OPA_COVER, 0);
	lv_obj_set_scrollable(ui->saver, false);
	if (style == SAVER_SLIDES) {
		// LVGL doesn't show a picture that is larger than its cache, and a
		// 1920x1080 screenshot takes 8 MB. Only one is there at a time.
		lv_image_cache_resize(LV_CACHE_DEF_SIZE, false);
		ui->saver_shot = lv_image_create(ui->saver);
		lv_image_set_inner_align(ui->saver_shot, LV_IMAGE_ALIGN_CENTER);
		lv_image_set_antialias(ui->saver_shot, false);  // pixels stay sharp, and it's quicker
		ui->saver_cover = lv_image_create(ui->saver);
		lv_obj_set_size(ui->saver_cover, COVER_W, COVER_H);
		lv_image_set_inner_align(ui->saver_cover, LV_IMAGE_ALIGN_CONTAIN);
		ui->saver_name = text(ui->saver, rm_font(28), COL_TEXT, 0, 0, 300);
		lv_label_set_long_mode(ui->saver_name, LV_LABEL_LONG_MODE_WRAP);
		ui->saver_info = text(ui->saver, rm_font(20), COL_DIM, 0, 0, 300);
		ui->saver_timer = lv_timer_create(saver_slide, SAVER_SLIDE_MS, nullptr);
		saver_slide();
	}
	lv_screen_load(ui->saver);
}

void saver_stop() {
	if (!ui || ui->saver_style < 0) return;
	if (ui->saver_timer) lv_timer_delete(ui->saver_timer);
	ui->saver_timer = nullptr;
	if (ui->saver_prev) lv_screen_load(ui->saver_prev);
	lv_obj_delete(ui->saver);
	if (ui->saver_style == SAVER_SLIDES) {
		saver_forget();
		lv_image_cache_resize(LV_CACHE_MAX, true);
	}
	ui->saver = ui->saver_prev = ui->saver_shot = ui->saver_cover = ui->saver_name = ui->saver_info = nullptr;
	ui->saver_style = -1;
}

// From launcher_input(), every tick. True if the input was the saver's (it
// woke it, or it's showing), so the launcher leaves it alone.
bool saver_input(uint32_t held, uint32_t pressed, uint32_t now) {
	// A gap in the calls is a game that ran: its time doesn't count as idle.
	if (now - ui->last_call > 1000) ui->last_input = now;
	ui->last_call = now;
	if (held || ui->ingame) ui->last_input = now;
	if (ui->saver_style >= 0) {
		if (pressed) saver_stop();
		return true;
	}
	int choice = rm_settings_get("ui.screensaver");
	uint32_t minutes = choice >= 0 && choice < 4 ? SAVER_MINUTES[choice] : 0;
	if (minutes && !ui->splash_img && now - ui->last_input >= minutes * 60000u) {
		saver_start();
		return true;
	}
	return false;
}

void net_tick(lv_timer_t*) {
	if (!ui) return;
	clock_tick();
	// Games added or removed over the web: rescan once it's quiet, while
	// nothing is open (a menu, a box, the keyboard, a game).
	if (ui->menu.empty() && !ui->modal && !ui->kb.root && !ui->ingame && !ui->pending && ui->saver_style < 0 &&
	    ui->platform.action) {
		bool web = rm_web_roms_changed(3000);
		bool scraped = rm_scrape_take_finished();
		if (scraped || web) {
			ui->rescan_note = scraped ? "Adding the box art and game details the scraper found..."
			                          : "Adding the games you uploaded...";
			ui->platform.action("rescan.auto", ui->platform.ctx);
		}
	}
	// The scraper's progress, while its menu is open.
	if (!ui->menu.empty() && ui->menu.back().menu == M_SCRAPER && !ui->kb.root) {
		rm_scrape_status_t s;
		rm_scrape_get(&s);
		if (s.seq != ui->scrape_seq) {
			ui->scrape_seq = s.seq;
			render_menu();
		}
	}
	if (ui->menu.empty()) return;
	int top = ui->menu.back().menu;
	// Controllers come and go, and Bluetooth takes a moment to switch and to search.
	if (top == M_INPUT && !ui->kb.root) {
		const MenuLevel& lv = ui->menu.back();
		const auto& items = menus()[top].items;
		for (int r = 0; r < MENU_ROWS && lv.top + r < (int)items.size(); r++) {
			const MenuItem& it = items[lv.top + r];
			if (it.type != MI::INFO) continue;
			char v[96];
			info_text(it.id, v, sizeof(v));
			m_text(ui->menu_rows[r].value, v);  // redraws only what differs
		}
	}
	if (top != M_NET && top != M_WIFI) return;
	rm_net_state_t st;
	rm_net_get(&st);
	if (st.change_seq == ui->net_seq) return;
	ui->net_seq = st.change_seq;
	ui->net_scan_seq = st.scan_seq;
	if (top == M_WIFI) fit_wifi_menu();
	if (!ui->kb.root) render_menu();
}

// The keyboard: four rows of characters in three layers, and a row of
// Shift, Symbols, Space, Delete, Done. D-pad moves, A types; B deletes, L
// shifts, R symbols, START is Done, SELECT cancels.
const char* const KB_ROWS[3][4] = {
	{"1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.-"},
	{"1234567890", "QWERTYUIOP", "ASDFGHJKL\"", "ZXCVBNM<>_"},
	{"!@#$%^&*()", "-_=+[]{}\\|", ";:'\",.<>/?", "`~"},
};
const int KB_KEY_W = 84, KB_KEY_H = 58, KB_GAP = 8, KB_PAD = 28;
const int KB_W = 10 * KB_KEY_W + 9 * KB_GAP + 2 * KB_PAD;
const size_t KB_MAX = 63;  // a WPA passphrase

int kb_row_len(int r) {
	return r == 4 ? 5 : (int)strlen(KB_ROWS[ui->kb.layer][r]);
}

// Touches only what changed: the panel sits over a dimmed screen, so every
// key redrawn means redrawing what's behind it too.
void kb_render() {
	auto& k = ui->kb;
	uint32_t acc = menu_accent();
	if (k.text != k.drawn_text) {
		std::string shown = k.text + "_";
		lv_label_set_text(k.field, shown.c_str());
		k.drawn_text = k.text;
	}
	bool relabel = k.layer != k.drawn_layer;
	const char* special[5] = {k.layer == 1 ? LV_SYMBOL_UP " abc" : LV_SYMBOL_UP " Shift",
	                          k.layer == 2 ? "abc" : "#+=", "Space", LV_SYMBOL_BACKSPACE " Delete",
	                          LV_SYMBOL_OK " Done"};
	for (int i = 0; i < 45; i++) {
		int r = i < 40 ? i / 10 : 4, c = i < 40 ? i % 10 : i - 40;
		bool sel = r == k.row && c == k.col;
		bool was = r == k.drawn_row && c == k.drawn_col;
		if (!relabel && sel == was) continue;
		bool exists = c < kb_row_len(r);
		if (relabel) {
			lv_obj_set_hidden(k.keys[i], !exists);
			if (!exists) {  // shown plain when it comes back
				lv_obj_set_style_bg_color(k.keys[i], hex(COL_TRACK), 0);
				lv_obj_set_style_text_color(k.labels[i], hex(COL_TEXT), 0);
				continue;
			}
			if (r < 4) {
				char ch[2] = {KB_ROWS[k.layer][r][c], 0};
				lv_label_set_text(k.labels[i], ch);
			} else if (c < 2) {  // only Shift and Symbols change their names
				lv_label_set_text(k.labels[i], special[c]);
			} else if (k.drawn_layer < 0) {
				lv_label_set_text(k.labels[i], special[c]);
			}
		} else if (!exists) {
			continue;
		}
		if (relabel && !sel && !was && k.drawn_layer >= 0) continue;  // colours already right
		lv_obj_set_style_bg_color(k.keys[i], hex(sel ? acc : COL_TRACK), 0);
		lv_obj_set_style_text_color(k.labels[i], hex(sel ? 0xFFFFFF : COL_TEXT), 0);
	}
	k.drawn_row = k.row;
	k.drawn_col = k.col;
	k.drawn_layer = k.layer;
}

void kb_open(const std::string& title, std::function<void(const std::string&)> done, const std::string& text_) {
	auto& k = ui->kb;
	if (k.root) lv_obj_delete(k.root);
	k = Ui::Keyboard{};
	k.done = std::move(done);
	k.text = text_.substr(0, KB_MAX);
	// In a game the picture is on the top layer, over the screen.
	lv_obj_t* dim = k.root = box(ui->ingame ? lv_layer_top() : lv_screen_active(), 0, 0, LAUNCHER_WIDTH, LAUNCHER_HEIGHT, 0x000000, LV_OPA_60);
	int h = 54 + 76 + 5 * (KB_KEY_H + KB_GAP) + KB_PAD;
	lv_obj_t* p = box(dim, (LAUNCHER_WIDTH - KB_W) / 2, (HINT_Y - h) / 2, KB_W, h, COL_CARD);
	lv_obj_set_style_radius(p, 18, 0);
	lv_obj_set_style_border_width(p, 2, 0);
	lv_obj_set_style_border_color(p, hex(menu_accent()), 0);
	k.title = text(p, rm_font(24), COL_TEXT, KB_PAD, 18, KB_W - 2 * KB_PAD);
	lv_label_set_text(k.title, title.c_str());
	lv_obj_t* fbox = box(p, KB_PAD, 58, KB_W - 2 * KB_PAD, 58, 0x0D1117);
	lv_obj_set_style_radius(fbox, 10, 0);
	k.field = text(fbox, rm_font(28), COL_TEXT, 16, 12, KB_W - 2 * KB_PAD - 32);
	lv_label_set_long_mode(k.field, LV_LABEL_LONG_MODE_CLIP);
	int y0 = 54 + 76;
	for (int i = 0; i < 45; i++) {
		int r = i < 40 ? i / 10 : 4, c = i < 40 ? i % 10 : i - 40;
		int w = r < 4 ? KB_KEY_W : 2 * KB_KEY_W + KB_GAP;
		int x = KB_PAD + c * (w + KB_GAP);
		lv_obj_t* key = k.keys[i] = box(p, x, y0 + r * (KB_KEY_H + KB_GAP), w, KB_KEY_H, COL_TRACK);
		lv_obj_set_style_radius(key, 8, 0);
		k.labels[i] = text(key, rm_font(r < 4 ? 28 : 20), COL_TEXT, 0, 0);
		lv_obj_center(k.labels[i]);
	}
	lv_obj_move_foreground(dim);
	set_hints(
		{{"A", "Type"}, {"B", "Delete"}, {"L", "Shift"}, {"R", "Symbols"}, {"START", "Done"}, {"SELECT", "Cancel"}});
	lv_obj_move_foreground(ui->hints);
	kb_render();
}

void kb_close() {
	auto& k = ui->kb;
	if (k.root) lv_obj_delete(k.root);
	k.root = nullptr;
	menu_hints();
}

void kb_finish() {
	auto done = std::move(ui->kb.done);
	std::string t = ui->kb.text;
	kb_close();
	if (done) done(t);  // may open the keyboard again (a hidden network's password)
}

void kb_press(uint32_t btn, bool repeat) {
	auto& k = ui->kb;
	if (btn & (LAUNCHER_UP | LAUNCHER_DOWN)) {
		int from = k.row;
		k.row = (k.row + ((btn & LAUNCHER_UP) ? 4 : 1)) % 5;
		if (from == 4 && k.row != 4) k.col = k.col * 2;  // the wide keys span two columns
		else if (from != 4 && k.row == 4) k.col = k.col / 2;
		while (k.row != 4 && kb_row_len(k.row) == 0) k.row = (k.row + 1) % 5;
		if (k.col >= kb_row_len(k.row)) k.col = kb_row_len(k.row) - 1;
		ui_sound(RM_UI_SOUND_MOVE);
	} else if (btn & (LAUNCHER_LEFT | LAUNCHER_RIGHT)) {
		int n = kb_row_len(k.row);
		k.col = (k.col + ((btn & LAUNCHER_LEFT) ? n - 1 : 1)) % n;
		ui_sound(RM_UI_SOUND_MOVE);
	} else if (btn & LAUNCHER_A) {
		if (k.row < 4) {
			if (k.text.size() < KB_MAX) k.text += KB_ROWS[k.layer][k.row][k.col];
			if (k.layer == 1) k.layer = 0;  // Shift is for one letter
			ui_sound(RM_UI_SOUND_MOVE);
		} else if (!repeat) {
			switch (k.col) {
				case 0: k.layer = k.layer == 1 ? 0 : 1; break;
				case 1: k.layer = k.layer == 2 ? 0 : 2; break;
				case 2:
					if (k.text.size() < KB_MAX) k.text += ' ';
					break;
				case 3:
					if (!k.text.empty()) k.text.pop_back();
					break;
				case 4: ui_sound(RM_UI_SOUND_SELECT); return kb_finish();
			}
			ui_sound(RM_UI_SOUND_MOVE);
		}
	} else if (btn & LAUNCHER_B) {
		if (!k.text.empty()) k.text.pop_back();
		ui_sound(RM_UI_SOUND_BACK);
	} else if ((btn & LAUNCHER_L) && !repeat) {
		k.layer = k.layer == 1 ? 0 : 1;
	} else if ((btn & LAUNCHER_R) && !repeat) {
		k.layer = k.layer == 2 ? 0 : 2;
	} else if ((btn & LAUNCHER_START) && !repeat) {
		ui_sound(RM_UI_SOUND_SELECT);
		return kb_finish();
	} else if ((btn & LAUNCHER_SELECT) && !repeat) {
		ui_sound(RM_UI_SOUND_BACK);
		return kb_close();
	} else {
		return;
	}
	if (k.col >= kb_row_len(k.row)) k.col = kb_row_len(k.row) - 1;
	kb_render();
}

// Marks the highlighted game a favorite or not. In Favorites, unmarking
// one takes it off the list: the highlight moves to its neighbour, or, in a
// game (it's the one being played), to the game in its own system's list.
void toggle_favorite() {
	const rm_entry_t* e = selected();
	if (!e || e->is_folder) return;
	const rm_system_t *s = cur_sys(), *gs;
	uint32_t idx = ui->list[ui->stack.back().sel], gi;
	rm_catalog_resolve(s, idx, &gs, &gi);
	size_t gsi = 0;
	while (gsi < rm_catalog_system_count() && rm_catalog_system(gsi) != gs) gsi++;
	bool saved = rm_catalog_set_favorite(s, idx, !e->favorite);
	if (rm_catalog_is_favorites(s)) {  // its entries moved
		if (ui->ingame) goto_game(gsi, gi);
		else build_list(RM_ENTRY_NONE);
	}
	update_games_view();
	if (!saved)
		launcher_message("Favorite not saved",
		                 "Couldn't write /retro_metro/favorites.txt on the SD card. It holds until the card is "
		                 "scanned again.");
}

// Interface sounds, with Menu sounds on: the built-in theme's RETRO set, or
// the one a theme names (none if it names none).
void ui_sound(rm_ui_sound_t s) {
	int set = ui->theme ? ui->theme->ui_sounds : RM_UI_SOUNDS_RETRO;
	if (set < 0 || !rm_settings_get("sound.ui")) return;
	rm_audio_ui_play((rm_ui_sound_set_t)set, s, rm_audio_ring_volume_for_percent(rm_settings_get("sound.volume")));
}

void menu_press(uint32_t btn, bool repeat) {
	MenuLevel& lv = ui->menu.back();
	const Menu& menu = menus()[lv.menu];
	int n = (int)menu.items.size();
	const MenuItem& it = menu.items[lv.sel];
	if (btn & (LAUNCHER_START | LAUNCHER_SELECT)) {
		if (!repeat) {
			ui_sound(RM_UI_SOUND_BACK);
			close_menu();
		}
		return;
	}
	if (btn & LAUNCHER_B) {
		if (repeat) return;
		ui_sound(RM_UI_SOUND_BACK);
		ui->menu.pop_back();
		if (ui->menu.empty()) return close_menu();
	} else if (btn & (LAUNCHER_UP | LAUNCHER_DOWN)) {
		int dir = (btn & LAUNCHER_UP) ? -1 : 1;
		int s0 = lv.sel;
		do {  // skip divider rows
			if (lv.sel + dir < 0) {
				if (repeat) {
					lv.sel = s0;
					break;
				}
				lv.sel = n - 1;
			} else if (lv.sel + dir >= n) {
				if (repeat) {
					lv.sel = s0;
					break;
				}
				lv.sel = 0;
			} else {
				lv.sel += dir;
			}
		} while (menu.items[lv.sel].type == MI::HEADER && lv.sel != s0);
		if (lv.sel != s0) ui_sound(RM_UI_SOUND_MOVE);
	} else if ((btn & LAUNCHER_A) && it.type == MI::NETWORK) {
		if (repeat) return;
		ui_sound(RM_UI_SOUND_SELECT);
		return wifi_pick((size_t)it.sub);  // may open the keyboard
	} else if ((btn & (LAUNCHER_LEFT | LAUNCHER_RIGHT | LAUNCHER_A)) && it.type == MI::FAVORITE) {
		if (repeat) return;
		toggle_favorite();
		ui_sound(RM_UI_SOUND_SELECT);
	} else if ((btn & (LAUNCHER_LEFT | LAUNCHER_RIGHT | LAUNCHER_A)) && it.type == MI::SYSSET) {
		if (repeat && (btn & LAUNCHER_A)) return;
		int dir = (btn & LAUNCHER_LEFT) ? -1 : 1;
		char key[64];
		snprintf(key, sizeof(key), "%s@%s", it.id, game_sys()->info->id);
		rm_settings_step_override(it.id, game_sys()->info->id, dir, !repeat || (btn & LAUNCHER_A));
		setting_changed(key);
		ui_sound(RM_UI_SOUND_MOVE);
	} else if ((btn & (LAUNCHER_LEFT | LAUNCHER_RIGHT)) && it.type == MI::REMAP) {
		rm_controls_step(it.id, (size_t)it.sub, (btn & LAUNCHER_LEFT) ? -1 : 1);
		remap_changed(it.id, (size_t)it.sub);
		ui_sound(RM_UI_SOUND_MOVE);
	} else if ((btn & LAUNCHER_A) && it.type == MI::REMAP) {
		if (repeat) return;
		ui_sound(RM_UI_SOUND_SELECT);
		ui->capture = &it;
		ui->capture_armed = false;
		ui->capture_until = 0;  // set by the next input tick, on its clock
	} else if ((btn & (LAUNCHER_LEFT | LAUNCHER_RIGHT)) && it.type == MI::LETTER) {
		jump_letter((btn & LAUNCHER_LEFT) ? -1 : 1);
		ui_sound(RM_UI_SOUND_MOVE);
	} else if (btn & (LAUNCHER_LEFT | LAUNCHER_RIGHT)) {
		if (it.type != MI::SET || setting_unavailable(it.id)) return;
		const rm_setting_def_t* d = rm_settings_def(it.id);
		if (d && d->type == RM_SET_BOOL && repeat) return;
		int before = rm_settings_get(it.id);
		rm_settings_step(it.id, (btn & LAUNCHER_LEFT) ? -1 : 1, !repeat);
		if (rm_settings_get(it.id) != before) {
			setting_changed(it.id);
			ui_sound(RM_UI_SOUND_MOVE);  // after: turning Menu sounds on says so
		}
	} else if (btn & LAUNCHER_A) {
		if (repeat) return;
		if (it.type == MI::SUB || it.type == MI::REMAPSYS) {
			if (it.sub == M_REMAP) fit_remap_menu(it.type == MI::REMAPSYS ? it.id : game_sys()->info->id);
			ui_sound(RM_UI_SOUND_SELECT);
			int sub = it.sub;
			ui->menu.push_back({sub, 0, 0});
			if (sub == M_WIFI) wifi_open();  // refills the menu (`it` may be gone)
			if (sub == M_TOS) versions_open(sub, "game.st_tos");
			if (sub == M_KICKSTART) versions_open(sub, "game.amiga_kickstart");
		} else if (it.type == MI::PICK) {  // back to the game, which applies it
			ui_sound(RM_UI_SOUND_SELECT);
			rm_settings_set(it.id, it.sub);
			return close_menu();
		} else if (it.type == MI::SET) {
			if (setting_unavailable(it.id)) return;
			int before = rm_settings_get(it.id);
			rm_settings_step(it.id, 1, true);
			if (rm_settings_get(it.id) != before) {
				setting_changed(it.id);
				ui_sound(RM_UI_SOUND_SELECT);
			}
		} else if (it.type == MI::ACTION) {
			ui_sound(RM_UI_SOUND_SELECT);
			run_action(it);
		} else if (it.type == MI::LETTER) {
			jump_letter(1);
			ui_sound(RM_UI_SOUND_MOVE);
		}
	} else {
		return;
	}
	if (ui->menu.empty()) return;
	MenuLevel& cur = ui->menu.back();
	int cn = (int)menus()[cur.menu].items.size();
	if (cur.sel < cur.top) cur.top = cur.sel;
	if (cur.sel >= cur.top + MENU_ROWS) cur.top = cur.sel - MENU_ROWS + 1;
	if (cur.top > cn - MENU_ROWS) cur.top = cn > MENU_ROWS ? cn - MENU_ROWS : 0;
	render_menu();
}

// ---- Input -----------------------------------------------------------------

void press(uint32_t btn, bool repeat) {
	if (ui->kb.root) return kb_press(btn, repeat);
	if (ui->modal) {
		if (!repeat && (btn & (LAUNCHER_A | LAUNCHER_B))) {
			ui_sound((btn & LAUNCHER_A) ? RM_UI_SOUND_SELECT : RM_UI_SOUND_BACK);
			close_modal();
		}
		return;
	}
	if (!ui->menu.empty()) return menu_press(btn, repeat);
	if (ui->jump_then_open) return;  // mid-hop into a system
	if (btn & LAUNCHER_START) {
		if (!repeat) {
			ui_sound(RM_UI_SOUND_SELECT);
			open_menu(M_MAIN);
		}
		return;
	}
	if (rm_catalog_system_count() == 0) return;
	if (btn & LAUNCHER_SELECT) {
		if (!repeat) {
			ui_sound(RM_UI_SOUND_SELECT);
			open_menu(ui->view == View::SYSTEMS ? M_QUICK : M_VIEW);
		}
		return;
	}
	size_t nsys = rm_catalog_system_count();
	if (ui->view == View::SYSTEMS) {
		if (btn & (LAUNCHER_LEFT | LAUNCHER_UP)) {
			ui->sys = (ui->sys + nsys - 1) % nsys;
			ui->pano_steps--;
		} else if (btn & (LAUNCHER_RIGHT | LAUNCHER_DOWN)) {
			ui->sys = (ui->sys + 1) % nsys;
			ui->pano_steps++;
		} else if (btn & LAUNCHER_A) {
			if (repeat) return;
			ui_sound(RM_UI_SOUND_SELECT);
			if (ui->mascot && ui->theme->mascot_frames_jump) {  // a hop, then in
				ui->jump_then_open = true;
				mascot_set(Ui::Mascot::JUMP);
				return;
			}
			return show_games();
		} else return;
		ui_sound(RM_UI_SOUND_MOVE);
		ui->held_pan = repeat;
		update_systems_view(true);
		ui->held_pan = false;
		return;
	}

	// Games view.
	Level& lv = ui->stack.back();
	uint32_t count = (uint32_t)ui->list.size();
	if (btn & (LAUNCHER_LEFT | LAUNCHER_RIGHT)) {
		if (repeat) return;
		ui->remembered[ui->sys] = ui->stack;
		ui->sys = (btn & LAUNCHER_LEFT) ? (ui->sys + nsys - 1) % nsys : (ui->sys + 1) % nsys;
		ui->pano_steps += (btn & LAUNCHER_LEFT) ? -1 : 1;
		ui_sound(RM_UI_SOUND_MOVE);
		update_systems_view(false);
		return show_games();
	}
	if (btn & LAUNCHER_B) {
		if (repeat) return;
		ui_sound(RM_UI_SOUND_BACK);
		if (ui->stack.size() > 1) {
			ui->stack.pop_back();
			build_list(RM_ENTRY_NONE);
			return update_games_view();
		}
		ui->remembered[ui->sys] = ui->stack;
		return show_systems();
	}
	if (!count) return;
	uint32_t sel0 = lv.sel;
	if (btn & LAUNCHER_UP) {
		if (lv.sel > 0) lv.sel--;
		else if (!repeat) lv.sel = count - 1;  // wrap only on a fresh press
	} else if (btn & LAUNCHER_DOWN) {
		if (lv.sel + 1 < count) lv.sel++;
		else if (!repeat) lv.sel = 0;
	} else if (btn & LAUNCHER_L) {
		lv.sel = lv.sel > (uint32_t)(ROWS - 1) ? lv.sel - (ROWS - 1) : 0;
	} else if (btn & LAUNCHER_R) {
		lv.sel = lv.sel + (ROWS - 1) < count ? lv.sel + (ROWS - 1) : count - 1;
	} else if (btn & LAUNCHER_A) {
		if (repeat) return;
		uint32_t idx = ui->list[lv.sel];
		const rm_entry_t* e = &cur_sys()->entries[idx];
		if (e->is_folder) {
			ui_sound(RM_UI_SOUND_SELECT);
			ui->stack.push_back({idx, 0, 0});
			build_list(RM_ENTRY_NONE);
		} else {
			ui_sound(RM_UI_SOUND_LAUNCH);
			const rm_system_t* gs;  // a Favorites entry plays as the game in its own system
			uint32_t gi;
			rm_catalog_resolve(cur_sys(), idx, &gs, &gi);
			if (ui->platform.play) ui->platform.play(gs, &gs->entries[gi], ui->platform.ctx);
			return;
		}
	} else {
		return;
	}
	if (!(btn & LAUNCHER_A) && lv.sel != sel0) ui_sound(RM_UI_SOUND_MOVE);
	update_games_view();
}

}  // namespace

// ---- Public API ------------------------------------------------------------

namespace {

void build_all() {
	ui->remembered.assign(rm_catalog_system_count(), {});
	ui->view = View::SYSTEMS;
	ui->sys = 0;
	ui->stack.clear();
	ui->menu.clear();
	ui->menu_overlay = nullptr;
	ui->modal = nullptr;
	ui->pending = nullptr;
	ui->cards.clear();
	ui->logos.clear();
	ui->pano.clear();
	ui->gpano.clear();
	ui->pano_steps = 0;
	ui->pano_T = 0;
	ui->mascot = nullptr;
	if (ui->splash_timer) {  // the splash is over
		lv_timer_delete(ui->splash_timer);
		ui->splash_timer = nullptr;
	}
	ui->splash_img = ui->splash_status = ui->splash_patch = nullptr;
	ui->jump_then_open = false;
	ui->g_art_sys = SIZE_MAX;
	char theme_name[64];
	rm_settings_format("ui.theme", theme_name, sizeof(theme_name));
	ui->theme = rm_settings_get("ui.theme") ? rm_theme_find(theme_name) : nullptr;

	lv_obj_t* scr = lv_screen_active();
	lv_obj_clean(scr);
	ui->sys_header_right = nullptr;
	lv_obj_set_scrollable(scr, false);
	lv_obj_set_style_bg_color(scr, hex(ui->theme ? ui->theme->background : COL_BG), 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

	ui->hints = lv_obj_create(scr);
	lv_obj_remove_style_all(ui->hints);
	lv_obj_set_pos(ui->hints, MARGIN, HINT_Y);
	lv_obj_set_size(ui->hints, LAUNCHER_WIDTH - 2 * MARGIN, 30);
	lv_obj_set_flex_flow(ui->hints, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(ui->hints, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(ui->hints, 8, 0);

	if (rm_catalog_system_count() == 0) {
		lv_obj_t* l = text(scr, rm_font(28), COL_TEXT, 0, 0);
		lv_label_set_text(l, "No games found.\nPut ROMs in /roms/<system>/ on the SD card.");
		lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_center(l);
		restore_view_hints();
		return;
	}
	build_systems_view(scr);
	build_games_view(scr);
	if (ui->theme) {  // a bar in the theme's color behind the button hints
		lv_obj_t* bar =
			box(scr, 0, HINT_Y - 10, LAUNCHER_WIDTH, LAUNCHER_HEIGHT - HINT_Y + 10, ui->theme->base, LV_OPA_80);
		(void)bar;
	}
	lv_obj_move_foreground(ui->hints);
	show_systems();
}

}  // namespace

namespace {

void ensure_ui() {
	if (!ui) {
		ui = new Ui();
		rm_time_set_zone(rm_settings_get("system.timezone"));
		ui->mascot_timer = lv_timer_create(mascot_tick, 1000 / 12, nullptr);
		ui->art_timer = lv_timer_create(
			[](lv_timer_t* t) {
				lv_timer_pause(t);
				show_art_now();
			},
			ART_DELAY_MS, nullptr);
		lv_timer_pause(ui->art_timer);
		ui->net_timer = lv_timer_create(net_tick, 400, nullptr);
		ui->save_timer = lv_timer_create(
			[](lv_timer_t* t) {
				lv_timer_pause(t);
				rm_settings_save();
			},
			SAVE_DELAY_MS, nullptr);
		lv_timer_pause(ui->save_timer);
	}
}

const rm_theme_t* selected_theme() {
	char name[64];
	rm_settings_format("ui.theme", name, sizeof(name));
	return rm_settings_get("ui.theme") ? rm_theme_find(name) : nullptr;
}

void splash_tick(lv_timer_t*) {
	if (!ui || !ui->splash_img || !ui->theme || ui->theme->splash_frames <= 1) return;
	char p[512];
	rm_theme_splash_path(ui->theme, ++ui->splash_frame, p, sizeof(p));
	lv_image_set_src(ui->splash_patch ? ui->splash_patch : ui->splash_img, (ui->art_prefix + p).c_str());
}

}  // namespace

void launcher_splash(const char* art_prefix) {
	ensure_ui();
	ui->art_prefix = art_prefix ? art_prefix : "";
	ui->theme = selected_theme();
	const rm_theme_t* t = ui->theme;
	lv_obj_t* scr = lv_screen_active();
	lv_obj_clean(scr);
	ui->sys_header_right = nullptr;
	lv_obj_set_scrollable(scr, false);
	lv_obj_set_style_bg_color(scr, hex(t && t->splash_frames ? 0x000000 : COL_BG), 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
	ui->splash_start = lv_tick_get();
	ui->splash_frame = 0;
	uint32_t text_color = t ? t->text : COL_DIM;
	if (t && t->splash_frames) {
		char p[512];
		rm_theme_splash_path(t, 0, p, sizeof(p));
		ui->splash_img = lv_image_create(scr);
		if (t->splash_patched) {  // the base once; frames are patches over it
			char base[512];
			rm_theme_splash_base_path(t, base, sizeof(base));
			lv_image_set_src(ui->splash_img, (ui->art_prefix + base).c_str());
		} else {
			lv_image_set_src(ui->splash_img, (ui->art_prefix + p).c_str());
		}
		lv_image_set_scale(ui->splash_img, (uint32_t)(256 * t->splash_scale));
		lv_image_set_antialias(ui->splash_img, false);
		lv_obj_center(ui->splash_img);
		if (t->splash_patched && t->splash_frames > 0) {
			// On the screen, not inside the base (a scaled image's children
			// aren't scaled with it): placed by the base's top-left corner.
			lv_obj_update_layout(ui->splash_img);
			int32_t bw = lv_image_get_src_width(ui->splash_img) * t->splash_scale;
			int32_t bh = lv_image_get_src_height(ui->splash_img) * t->splash_scale;
			ui->splash_patch = lv_image_create(scr);
			lv_image_set_src(ui->splash_patch, (ui->art_prefix + p).c_str());
			lv_image_set_pivot(ui->splash_patch, 0, 0);
			lv_image_set_scale(ui->splash_patch, (uint32_t)(256 * t->splash_scale));
			lv_image_set_antialias(ui->splash_patch, false);
			lv_obj_set_pos(ui->splash_patch, (LAUNCHER_WIDTH - bw) / 2 + t->splash_patch_x * t->splash_scale,
			               (LAUNCHER_HEIGHT - bh) / 2 + t->splash_patch_y * t->splash_scale);
		}
		ui->splash_min_ms = (uint32_t)t->splash_min_ms;
		if (t->splash_frames > 1)
			ui->splash_timer = lv_timer_create(splash_tick, (uint32_t)(1000 / t->splash_fps), nullptr);
	} else {  // built-in: the name, letter-spaced
		lv_obj_t* l = text(scr, rm_font(48), COL_TEXT, 0, 0);
		lv_obj_set_style_text_letter_space(l, 10, 0);
		lv_label_set_text(l, "RETRO METRO");
		lv_obj_center(l);
		lv_obj_set_y(l, -20);
		ui->splash_min_ms = 800;
	}
	ui->splash_status = text(scr, rm_font(16), text_color, 0, 0);
	lv_obj_set_width(ui->splash_status, LAUNCHER_WIDTH);
	lv_obj_set_style_text_align(ui->splash_status, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_y(ui->splash_status, LAUNCHER_HEIGHT - 52);
	lv_obj_set_style_text_letter_space(ui->splash_status, 2, 0);
	lv_label_set_text(ui->splash_status, "LOADING");
	// The launch arpeggio as the splash appears: after its first frame is
	// drawn (a theme's splash picture takes a moment to decode), plus the
	// platform's delay for a display that shows it late.
	static bool sound_pending, registered;
	sound_pending = true;
	if (!registered) {
		registered = true;
		lv_display_add_event_cb(
			lv_display_get_default(),
			[](lv_event_t*) {
				if (!sound_pending || !ui) return;
				sound_pending = false;
				lv_timer_t* tm = lv_timer_create(
					[](lv_timer_t*) {
						if (ui) ui_sound(RM_UI_SOUND_LAUNCH);
					},
					g_splash_sound_delay, nullptr);
				lv_timer_set_repeat_count(tm, 1);  // deletes itself after
			},
			LV_EVENT_REFR_READY, nullptr);
	}
}

void launcher_game_menu(const char* title) {
	if (!ui) return;
	ui->ingame_title = title ? title : "Paused";
	open_menu(M_INGAME);
	// Over the game, which the platform draws on the top layer.
	ui->ingame = true;
	lv_obj_set_parent(ui->menu_overlay, lv_layer_top());
	lv_obj_move_foreground(ui->menu_overlay);
	lv_obj_set_parent(ui->hints, lv_layer_top());
	lv_obj_set_pos(ui->hints, MARGIN, HINT_Y);
	lv_obj_move_foreground(ui->hints);
	render_menu();
}

bool launcher_game_menu_is_open(void) {
	return ui && ui->ingame && !ui->menu.empty();
}

void launcher_game_menu_close(void) {
	if (ui && ui->ingame) close_menu();
}

// ---- Box art cache (launcher_art.h) -------------------------------------------

// The boxes the pictures are shown in: the games view's cover, a system
// card's covers, and the marquee beside the cover.
void art_variant_box(ArtVariant v, int* w, int* h) {
	switch (v) {
		case ArtVariant::COVER:
			*w = COVER_W;
			*h = COVER_H;
			break;
		case ArtVariant::THUMB:
			*w = CARD_COVER_W;
			*h = CARD_COVER_H;
			break;
		case ArtVariant::BEZEL:
		case ArtVariant::BACKGROUND:
			*w = LAUNCHER_WIDTH;
			*h = LAUNCHER_HEIGHT;
			break;
		default:
			*w = COL2_W;
			*h = MARQUEE_H;
			break;
	}
}

namespace {
struct ArtJob {  // a picture, and the sizes it's needed at (decoded once for them all)
	std::string src;
	ArtVariant v[2];
	int n;
};
std::vector<ArtJob> g_art_jobs;
size_t g_art_next, g_art_built;
}  // namespace

static bool free_big_pictures();

void launcher_art_begin(const char* card_root) {
	art_cache_set_root(card_root && *card_root ? std::string(card_root) + "/retro_metro/cache/art" : "");
	g_art_jobs.clear();
	g_art_next = g_art_built = 0;
	if (!card_root || !*card_root) return;
	for (size_t i = 0; i < rm_catalog_system_count(); i++) {
		const rm_system_t* s = rm_catalog_system(i);
		for (uint32_t k = 0; k < s->entry_count; k++) {
			const rm_entry_t* e = &s->entries[k];
			if (e->is_folder) continue;
			if (*cover_of(e)) g_art_jobs.push_back({cover_of(e), {ArtVariant::COVER, ArtVariant::THUMB}, 2});
			if (e->marquee && *e->marquee) g_art_jobs.push_back({e->marquee, {ArtVariant::MARQUEE}, 1});
		}
	}
	// One read of each folder, not a search of the card per picture: with
	// ~700 pictures that was ~20 s at every start, with nothing to convert.
	std::vector<std::string> dirs;
	for (const ArtJob& j : g_art_jobs) {
		size_t slash = j.src.rfind('/');
		if (slash == std::string::npos || slash == 0) continue;
		if (std::find_if(dirs.begin(), dirs.end(), [&](const std::string& d) {
				return d.size() == slash && !j.src.compare(0, slash, d);
			}) == dirs.end())
			dirs.push_back(j.src.substr(0, slash));
	}
	launcher_splash_status("CHECKING BOX ART");
	art_cache_index_begin(dirs);
	rm_catalog_forget_pictures();
}

bool launcher_art_step(void) {
	// Skip what's already fresh (a stat each), then convert one picture.
	while (g_art_next < g_art_jobs.size()) {
		const ArtJob& j = g_art_jobs[g_art_next++];
		int missing = 0;
		for (int i = 0; i < j.n; i++) missing += art_cache_path(j.src, j.v[i]) == j.src;
		if (!missing || !file_exists(j.src.c_str())) continue;
		char status[64];
		snprintf(status, sizeof(status), "PREPARING BOX ART  %u / %u", (unsigned)g_art_next,
		         (unsigned)g_art_jobs.size());
		launcher_splash_status(status);
		if (ui && !ui->busy_note.empty() && ui->modal_body) {  // a rescan's box: which one, as it goes
			std::string name = j.src.substr(j.src.rfind('/') + 1);
			name = name.substr(0, name.rfind('.'));
			std::string text = ui->busy_note + "\n\nPreparing box art:\n" + name;
			lv_label_set_text(ui->modal_body, text.c_str());
			lv_refr_now(nullptr);
		}
		int before = j.n - missing;
		int ready = art_cache_build_fit(j.src, j.v, j.n, ui ? ui->art_prefix.c_str() : "A:");
		if (ready < j.n && free_big_pictures())  // out of memory, most likely: again, with room
			ready = art_cache_build_fit(j.src, j.v, j.n, ui->art_prefix.c_str());
		if (ready > before) g_art_built += (size_t)(ready - before);
		if (g_art_next < g_art_jobs.size()) return true;
	}
	// The index stays, for set_art(). A rescan, which also follows a scrape or
	// a web upload, makes a new one.
	return false;
}

size_t launcher_art_built(void) {
	return g_art_built;
}

void launcher_splash_status(const char* text_) {
	if (ui && ui->splash_status) lv_label_set_text(ui->splash_status, text_);
}

bool launcher_splash_ready(void) {
	return !ui || !ui->splash_status || lv_tick_get() - ui->splash_start >= ui->splash_min_ms;
}

int launcher_bezel_load_into(const char* png, uint16_t* dst) {
	if (!png || !*png || !dst) return 0;
	const char* prefix = ui ? ui->art_prefix.c_str() : "A:";
	if (!art_cache_build(png, ArtVariant::BEZEL, prefix)) return 0;  // not prepared, and couldn't be converted here
	std::string bin = art_cache_path(png, ArtVariant::BEZEL);
	if (bin == png) return 0;
	PictureFile f(bin.c_str());
	lv_image_header_t h;
	size_t n = (size_t)LAUNCHER_WIDTH * LAUNCHER_HEIGHT;
	bool ok = f.get(&h, sizeof(h)) && h.cf == LV_COLOR_FORMAT_RGB565 && h.w == LAUNCHER_WIDTH &&
	          h.h == LAUNCHER_HEIGHT && f.get(dst, n * 2);
	return ok ? 1 : -1;
}

void launcher_bezel_cache_file(const char* png, char* out, size_t cap) {
	snprintf(out, cap, "%s", art_cache_file(png ? png : "", ArtVariant::BEZEL).c_str());
}

uint16_t* launcher_bezel_load(const char* png) {
	uint16_t* px = (uint16_t*)malloc((size_t)LAUNCHER_WIDTH * LAUNCHER_HEIGHT * 2);
	if (px && launcher_bezel_load_into(png, px) != 1) {
		free(px);
		px = nullptr;
	}
	return px;
}

void launcher_set_flat_panorama(bool on) {
	g_flat_pano = on;
}
void launcher_set_jpeg(bool on) {
	g_jpeg = on;
}
void launcher_set_splash_sound_delay(uint32_t ms) {
	g_splash_sound_delay = ms;
}

void launcher_set_unavailable(const char* setting_id, const char* why) {
	for (auto it = g_unavailable.begin(); it != g_unavailable.end(); ++it)
		if (it->first == setting_id) {
			g_unavailable.erase(it);
			break;
		}
	if (why) g_unavailable.emplace_back(setting_id, why);
}

// The flattened city is the launcher's biggest picture (4.2 MB for the Desk
// of Ladyada's). A game covers the launcher, so its block goes to the game
// (the board loads the ROM into it) and the pixels come back from the card after.
static void pano_hide(std::vector<Ui::PanoLayer>& layers, bool hide) {
	for (auto& L : layers)
		for (lv_obj_t* o : {L.a, L.b})
			if (o) lv_obj_set_hidden(o, hide);
}

// The city's block and the background picture's buffer back to the heap,
// what shows them hidden first. For a rescan: a big cover (512x731 is 1.5 MB
// decoded) doesn't fit beside them, even with LVGL's image cache emptied,
// and launcher_reload() puts them back after. False if there was nothing.
static bool free_big_pictures() {
	if (!ui || g_flat.lent || (!g_flat.px && !g_bgpic.px)) return false;
	pano_hide(ui->pano, true);
	pano_hide(ui->gpano, true);
	for (lv_obj_t* o : {ui->sys_bg, ui->g_bg})
		if (o) lv_obj_set_hidden(o, true);
	bgpic_drop(true);  // (frees only its own buffer, not a borrowed city block)
	free(g_flat.px);
	g_flat.px = nullptr;
	g_flat.cap = 0;
	g_flat.path.clear();
	return true;
}

void* launcher_release_memory(size_t* size) {
	*size = 0;
	if (ui) art_mem_release();
	if (!ui || !g_flat.px) return nullptr;
	pano_hide(ui->pano, true);
	pano_hide(ui->gpano, true);
	g_flat.path.clear();  // the pixels are the borrower's now
	g_flat.lent = true;
	if (g_bgpic.borrowed && !g_bgpic.path.empty()) {  // the background picture was in it
		g_bgpic.reload = g_bgpic.path;
		g_bgpic.path.clear();
	}
	*size = g_flat.cap;
	return g_flat.px;
}

void launcher_restore_memory(void) {
	// Only after a loan: with no city (the built-in look, which has no theme)
	// this used to reload one anyway, through a null theme (a crash quitting
	// any game).
	if (ui) art_mem_restore();
	if (!ui || !g_flat.lent) return;
	g_flat.lent = false;
	if (!g_bgpic.reload.empty()) {  // the background picture back into the block
		const size_t n = (size_t)LAUNCHER_WIDTH * LAUNCHER_HEIGHT;
		PictureFile f(g_bgpic.reload.c_str());
		lv_image_header_t h;
		bool ok = f.get(&h, sizeof(h)) && f.get(g_bgpic.px, n * 2);
		if (ok) g_bgpic.path = g_bgpic.reload;
		g_bgpic.reload.clear();
		for (lv_obj_t* o : {ui->sys_bg, ui->g_bg})
			if (o) lv_obj_invalidate(o);
	}
	if (!flat_panorama()) return;  // stays hidden: the theme's background color shows
	for (auto* layers : {&ui->pano, &ui->gpano})
		for (auto& L : *layers)
			for (lv_obj_t* o : {L.a, L.b})
				if (o) lv_image_set_src(o, &g_flat.dsc);
	pano_hide(ui->pano, false);
	pano_hide(ui->gpano, false);
}

void launcher_create(const char* art_prefix, const launcher_platform_t* platform) {
	ensure_ui();
	ui->art_prefix = art_prefix ? art_prefix : "";
	if (platform) ui->platform = *platform;
	// The splash's frames are decoded in LVGL's image cache (2 MB each at
	// 800x600); they're done with. On the board they filled the cache, and
	// the panorama's layers then failed to decode on every other frame: the
	// launcher flickered.
	lv_image_cache_drop(nullptr);
	lv_image_cache_resize(LV_CACHE_MAX, true);
	build_all();
}

namespace {

// Home: close whatever is open and go back to the systems view, keeping the
// place in the game list as B does. In the in-game menu, back to the game:
// leaving a game is the menu's Quit, not a button. Mid-hop into a system,
// it stays on the systems view.
void go_home() {
	ui->repeat_btn = 0;
	if (ui->ingame) return close_menu();
	ui->jump_then_open = false;
	close_modal();
	if (!ui->menu.empty()) close_menu();
	if (ui->view == View::GAMES) {
		ui->remembered[ui->sys] = ui->stack;
		show_systems();
	}
}

}  // namespace

void launcher_rescan_prepare(void) {
	if (!ui) return;
	ui->reload_sys.clear();
	ui->reload_path.clear();
	ui->reload_games = ui->view == View::GAMES;
	if (ui->sys < rm_catalog_system_count()) ui->reload_sys = cur_sys()->info->id;
	if (const rm_entry_t* e = selected()) {
		const rm_system_t* s;
		uint32_t i;
		rm_catalog_resolve(cur_sys(), (uint32_t)(e - cur_sys()->entries), &s, &i);
		if (s == cur_sys()) ui->reload_path = e->path;  // (in Favorites: back to the system)
	}
	if (ui->rescan_note) launcher_message("Updating your games", ui->rescan_note);
	else launcher_message("Rescanning", "Looking for games on the SD card...");
	ui->busy_note = ui->rescan_note ? ui->rescan_note : "Looking for games on the SD card...";
	ui->rescan_note = nullptr;
	if (ui->modal_hint) lv_label_set_text(ui->modal_hint, "Please wait...");  // no button works until it's done
	lv_refr_now(nullptr);
}

void launcher_reload(void) {
	if (!ui) return;
	close_modal();  // the "Rescanning" / "Updating your games" box
	build_all();
	std::string sys_id = ui->reload_sys, path = ui->reload_path;
	bool games = ui->reload_games;
	ui->reload_sys.clear();
	ui->reload_path.clear();
	for (size_t i = 0; i < rm_catalog_system_count() && !sys_id.empty(); i++) {
		const rm_system_t* s = rm_catalog_system(i);
		if (sys_id != s->info->id) continue;
		if (!games) {
			ui->sys = i;
			ui->pano_steps = (int32_t)i;
			update_systems_view(false);
			break;
		}
		uint32_t entry = UINT32_MAX;
		for (uint32_t k = 0; k < s->entry_count && !path.empty(); k++)
			if (s->entries[k].path && path == s->entries[k].path) entry = k;
		if (entry != UINT32_MAX) {
			goto_game(i, entry);
		} else {
			ui->sys = i;
			ui->pano_steps = (int32_t)i;
			update_systems_view(false);
			show_games();
		}
		break;
	}
}

bool launcher_keyboard_open(void) {
	return ui && ui->kb.root;
}

void launcher_type(char c) {
	if (!ui || !ui->kb.root) return;
	auto& k = ui->kb;
	ui->last_input = ui->last_call;  // the screen saver's
	if (c == '\n') {
		ui_sound(RM_UI_SOUND_SELECT);
		return kb_finish();
	}
	if (c == 0x1b) {
		ui_sound(RM_UI_SOUND_BACK);
		return kb_close();
	}
	if (c == '\b') {
		if (!k.text.empty()) k.text.pop_back();
	} else if (c >= ' ' && c <= '~' && k.text.size() < KB_MAX) {
		k.text += c;
	}
	kb_render();
}

void launcher_system_changed(const char* id, const char* note) {
	if (!ui) return;
	ui->rescan_note = note;
	launcher_rescan_prepare();
	rm_catalog_rescan_system(id);
	launcher_reload();
}

void launcher_input(uint32_t held, uint32_t now) {
	if (!ui) return;
	const uint32_t repeatable = LAUNCHER_UP | LAUNCHER_DOWN | LAUNCHER_LEFT | LAUNCHER_RIGHT | LAUNCHER_L | LAUNCHER_R;
	uint32_t pressed = held & ~ui->prev_held;
	ui->prev_held = held;
	if (saver_input(held, pressed, now)) {
		ui->repeat_btn = 0;
		return;
	}
	if (pressed & LAUNCHER_HOME) {
		if (ui->kb.root) kb_close();
		return go_home();
	}
	if (ui->capture) {  // "Press a button...": the next one pressed is the answer
		const MenuItem* it = ui->capture;
		if (!ui->capture_until) ui->capture_until = (now + CAPTURE_MS) | 1;
		uint32_t any = 0;
		for (size_t k = 0; k < RM_CONTROLS_BUTTON_COUNT; k++) any |= RM_CONTROLS_BUTTONS[k];
		if (!ui->capture_armed) {
			ui->capture_armed = !(held & any);  // let go of A first
		} else if (pressed & any) {
			uint32_t b = pressed & any & (0u - (pressed & any));  // the lowest one, if several at once
			rm_controls_set(it->id, (size_t)it->sub, b);
			remap_changed(it->id, (size_t)it->sub);
			ui->capture = nullptr;
		}
		if (ui->capture && (int32_t)(now - ui->capture_until) >= 0) ui->capture = nullptr;  // gave up
		if (!ui->capture) {
			ui->repeat_btn = 0;
			render_menu();
		}
		return;
	}
	for (uint32_t b = 1; b && b <= LAUNCHER_SELECT; b <<= 1) {
		if (!(pressed & b)) continue;
		press(b, false);
		if (b & repeatable) {
			ui->repeat_btn = b;
			ui->hold_start = now;
			ui->next_repeat = now + REPEAT_FIRST_MS;
		}
	}
	if (ui->repeat_btn && !(held & ui->repeat_btn)) ui->repeat_btn = 0;
	if (ui->repeat_btn && (int32_t)(now - ui->next_repeat) >= 0) {
		press(ui->repeat_btn, true);
		if (ui->view == View::SYSTEMS && ui->menu.empty()) ui->next_repeat = now + SYSTEMS_REPEAT_MS;
		else ui->next_repeat = now + (now - ui->hold_start > REPEAT_FAST_AFTER_MS ? REPEAT_FAST_MS : REPEAT_MS);
	}
	// A new theme: rebuild everything, then put the player back where they were.
	if (ui->rebuild) {
		ui->rebuild = false;
		std::vector<MenuLevel> menu = ui->menu;
		size_t sys = ui->sys;
		View view = ui->view;
		std::vector<Level> stack = ui->stack;
		build_all();
		if (rm_catalog_system_count()) {
			ui->sys = sys < rm_catalog_system_count() ? sys : 0;
			ui->pano_steps = (int32_t)ui->sys;
			update_systems_view(false);
			if (view == View::GAMES) {
				ui->remembered[ui->sys] = stack;
				show_games();
			}
		}
		if (!menu.empty()) {
			open_menu(menu[0].menu);
			ui->menu = menu;
			render_menu();
		}
	}
	// A menu action for the platform runs last: it may rebuild the launcher.
	if (const MenuItem* it = ui->pending) {
		ui->pending = nullptr;
		bool done = ui->platform.action && ui->platform.action(it->id, ui->platform.ctx);
		if (!done) launcher_message(it->label, it->note ? it->note : NOT_YET);
		else if (!ui->menu.empty()) render_menu();  // info rows may have changed
	}
}

void launcher_message(const char* title, const char* body) {
	if (!ui) return;
	close_modal();
	// In a game the picture and the in-game menu are on the top layer, which
	// covers the screen: the box goes over them there. (On the screen, it was
	// hidden under the game: "Load state" on an empty slot looked like a hang,
	// waiting for an OK nobody could see.)
	lv_obj_t* parent = ui->ingame ? lv_layer_top() : lv_screen_active();
	lv_obj_t* m = ui->modal = box(parent, 0, 0, LAUNCHER_WIDTH, LAUNCHER_HEIGHT, 0x000000, LV_OPA_60);
	lv_obj_move_foreground(m);
	uint32_t acc = menu_accent();
	lv_obj_t* p = box(m, 0, 0, 680, LV_SIZE_CONTENT, COL_CARD);
	lv_obj_center(p);
	lv_obj_set_style_radius(p, 16, 0);
	lv_obj_set_style_border_width(p, 3, 0);
	lv_obj_set_style_border_color(p, hex(acc), 0);
	lv_obj_set_style_pad_all(p, 28, 0);
	lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(p, 14, 0);
	lv_obj_t* t = lv_label_create(p);
	lv_obj_set_style_text_font(t, rm_font(28), 0);
	lv_obj_set_style_text_color(t, hex(COL_TEXT), 0);
	lv_obj_set_width(t, LV_PCT(100));
	lv_label_set_text(t, title);
	lv_obj_t* b = lv_label_create(p);
	lv_obj_set_style_text_font(b, rm_font(20), 0);
	lv_obj_set_style_text_color(b, hex(COL_DIM), 0);
	lv_obj_set_width(b, LV_PCT(100));
	lv_label_set_long_mode(b, LV_LABEL_LONG_MODE_WRAP);
	lv_label_set_text(b, body);
	ui->modal_body = b;
	lv_obj_t* h = ui->modal_hint = lv_label_create(p);
	lv_obj_set_style_text_font(h, rm_font(16), 0);
	lv_obj_set_style_text_color(h, hex(acc), 0);
	lv_label_set_text(h, "A  OK");
}

#endif  // RM_LAUNCHER_HAS_LVGL
