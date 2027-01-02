// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "catalog/rm_catalog.h"

#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

#include "catalog/rm_gamelist.h"

namespace {

const int MAX_DEPTH = 4;               // subfolder levels below a system folder
const size_t ARENA_BLOCK = 32 * 1024;  // > 4 KB, so PSRAM on the P4 (see header)

// ---- String/array arena ------------------------------------------------------

struct Arena {
	std::vector<char*> blocks;
	char* cur = nullptr;
	size_t left = 0;
	size_t used = 0;
	bool oom = false;

	void* alloc(size_t n, size_t align) {
		size_t pad = (align - ((uintptr_t)cur & (align - 1))) & (align - 1);
		if (!cur || pad + n > left) {
			size_t sz = n + align > ARENA_BLOCK ? n + align : ARENA_BLOCK;
			char* b = (char*)malloc(sz);
			if (!b) {
				oom = true;
				return nullptr;
			}
			blocks.push_back(b);
			used += sz;
			cur = b;
			left = sz;
			pad = (align - ((uintptr_t)cur & (align - 1))) & (align - 1);
		}
		cur += pad;
		left -= pad;
		void* r = cur;
		cur += n;
		left -= n;
		return r;
	}

	const char* dup(const char* s, size_t n) {
		if (!s || n == 0) return "";
		char* d = (char*)alloc(n + 1, 1);
		if (!d) return "";
		memcpy(d, s, n);
		d[n] = 0;
		return d;
	}
	const char* dup(const char* s) { return s ? dup(s, strlen(s)) : ""; }
	const char* dup(const std::string& s) { return dup(s.data(), s.size()); }

	void clear() {
		for (char* b : blocks) free(b);
		blocks.clear();
		cur = nullptr;
		left = 0;
		used = 0;
		oom = false;
	}
};

Arena g_arena;
std::vector<rm_system_t> g_systems;

// The Favorites category (see the header): its entries are copies of the
// favorite games' (strings shared), g_fav_from[i] the (system, entry) each
// stands for. g_fav_changes: the player's changes, "nes/Foo.nes" -> on.
const rm_system_info_t FAVORITES_INFO = {RM_FAVORITES_ID, "", "", "Favorites", "Favorites", ""};
std::vector<rm_entry_t> g_fav;
std::vector<std::pair<uint32_t, uint32_t>> g_fav_from;
std::vector<std::pair<std::string, bool>> g_fav_changes;
std::string g_root;  // the card, as last scanned
std::string g_fav_file;
char g_error[128];
rm_catalog_log_fn g_log;

void logf(const char* fmt, ...) {
	if (!g_log) return;
	char line[256];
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

bool is_dir_entry(const std::string& parent, const struct dirent* de) {
#ifdef DT_DIR
	if (de->d_type == DT_DIR) return true;
	if (de->d_type != DT_UNKNOWN && de->d_type != DT_LNK) return false;  // links: follow (host tools)
#endif
	struct stat st;
	std::string p = parent + "/" + de->d_name;
	return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// Finds `name` inside `parent` ignoring case; FAT is case-insensitive on the
// board, but a host's filesystem may not be.
bool find_child(const std::string& parent, const char* name, bool want_dir, std::string* out) {
	DIR* d = opendir(parent.c_str());
	if (!d) return false;
	bool found = false;
	while (struct dirent* de = readdir(d)) {
		if (!strcasecmp(de->d_name, name) && is_dir_entry(parent, de) == want_dir) {
			*out = parent + "/" + de->d_name;
			found = true;
			break;
		}
	}
	closedir(d);
	return found;
}

// "ports/doom" -> the directory as spelled on the card, or false.
bool resolve_dir(const std::string& base, const char* rel, std::string* out) {
	std::string cur = base;
	const char* p = rel;
	while (*p) {
		const char* slash = strchr(p, '/');
		std::string comp = slash ? std::string(p, slash - p) : std::string(p);
		if (!find_child(cur, comp.c_str(), true, &cur)) return false;
		if (!slash) break;
		p = slash + 1;
	}
	*out = cur;
	return true;
}

bool path_less(const char* a, const char* b) {
	return strcasecmp(a, b) < 0;
}

// ---- Building one system --------------------------------------------------

struct PictureFolder {
	struct File {
		std::string name;
		struct stat st;
	};
	std::string dir;
	std::vector<File> files;
};
std::vector<PictureFolder> g_pictures;

struct Extra {  // per-entry scratch, parallel to Build::e
	bool hidden;
	bool named;   // name came from gamelist.xml
};

struct Build {
	std::string root;   // card root, "/sdcard"
	rm_system_t* sys;
	std::vector<rm_entry_t> e;
	std::vector<Extra> x;
	std::vector<uint32_t> by_path;  // entry indices sorted by path, for gamelist lookups
	uint32_t media_unresolved = 0;

	// What the system's folder has besides games, from the one time it is read; "" if it
	// isn't there. On the card, a search reads the whole folder, and so does opening
	// anything in its media folder if that comes last: 0.5 s each with 3300 games.
	std::string gamelist, media, scraped;
	enum { COVERS, SCREENSHOTS, MARQUEES, VIDEOS, KINDS };
	std::string kind_dir[KINDS];

	void add(const std::string& rel, const char* file, uint32_t parent, bool folder) {
		rm_entry_t en;
		memset(&en, 0, sizeof(en));
		en.path = g_arena.dup(rel);
		en.file = en.path + (rel.size() - strlen(file));
		en.name = en.desc = en.image = en.thumbnail = en.marquee = en.video = "";
		en.developer = en.publisher = en.genre = en.players = en.release = "";
		en.rating = -1.0f;
		en.parent = parent;
		en.is_folder = folder;
		e.push_back(en);
		x.push_back(Extra{false, false});
	}

	void scan(const std::string& abs, const std::string& rel, uint32_t parent, int depth) {
		DIR* d = opendir(abs.c_str());
		if (!d) {
			logf("  can't open %s", abs.c_str());
			return;
		}
		std::vector<std::pair<std::string, uint32_t>> subdirs;
		while (struct dirent* de = readdir(d)) {
			const char* n = de->d_name;
			if (n[0] == '.') continue;  // dotfiles, "._" AppleDouble, . and ..
			std::string r = rel.empty() ? std::string(n) : rel + "/" + n;
			const bool dir = is_dir_entry(abs, de);
			if (!depth && dir && media.empty() && !strcasecmp(n, "media")) media = abs + "/" + n;
			if (!depth && !dir && gamelist.empty() && !strcasecmp(n, "gamelist.xml")) gamelist = abs + "/" + n;
			if (dir) {
				if (!strcasecmp(n, "media") || !strcasecmp(n, "downloaded_images") ||
				    !strcasecmp(n, "downloaded_media"))
					continue;
				if (depth >= MAX_DEPTH) continue;
				add(r, n, parent, true);
				subdirs.push_back({n, (uint32_t)(e.size() - 1)});
			} else if (rm_system_accepts(sys->info, n)) {
				add(r, n, parent, false);
			} else if (strcasecmp(n, "gamelist.xml")) {
				sys->skipped_files++;
			}
		}
		closedir(d);
		// Recurse after closing, so only one directory is open at a time.
		for (auto& s : subdirs) {
			scan(abs + "/" + s.first, std::string(e[s.second].path), s.second, depth + 1);
		}
	}

	void look_into_media() {
		static const char* const names[KINDS] = {"covers", "screenshots", "marquees", "videos"};
		DIR* d = media.empty() ? nullptr : opendir(media.c_str());
		if (!d) return;
		while (struct dirent* de = readdir(d)) {
			const char* n = de->d_name;
			std::string* to = !strcasecmp(n, "scraped.xml") ? &scraped : nullptr;
			const bool want_dir = !to;
			for (int k = 0; k < KINDS && !to; k++)
				if (!strcasecmp(n, names[k])) to = &kind_dir[k];
			if (to && to->empty() && is_dir_entry(media, de) == want_dir) *to = media + "/" + n;
		}
		closedir(d);
	}

	// Gamelist path -> path relative to the system folder, or "" if it points
	// somewhere else. Handles "./x", "x", and absolute RetroPie paths such as
	// "/home/pi/RetroPie/roms/nes/x".
	std::string rel_path(const char* p) {
		std::string s(p);
		while (!s.empty() && s.back() == '/') s.pop_back();
		if (s.compare(0, 2, "./") == 0) return s.substr(2);
		if (s[0] != '/' && s[0] != '~') return s;
		// Absolute: take what follows "/<system folder name>/".
		const char* base = strrchr(sys->dir, '/');
		std::string key = std::string(base) + "/";
		for (size_t i = s.size(); i-- > 0;) {
			if (!strncasecmp(s.c_str() + i, key.c_str(), key.size())) return s.substr(i + key.size());
		}
		return "";
	}

	// Gamelist media path -> absolute path on this card, or "" if unknown.
	const char* media_path(const char* p) {
		if (!*p) return "";
		if (p[0] == '.' && p[1] == '/') return g_arena.dup(std::string(sys->dir) + "/" + (p + 2));
		if (p[0] != '/' && p[0] != '~') return g_arena.dup(std::string(sys->dir) + "/" + p);
		// Absolute: map ".../roms/<rest>" onto this card's /roms.
		const char* r = nullptr;
		for (const char* q = p; (q = strchr(q, '/')); q++) {
			if (!strncasecmp(q, "/roms/", 6)) r = q;
		}
		if (r) return g_arena.dup(root + r);
		media_unresolved++;
		return "";
	}

	int32_t find(const std::string& rel) {
		auto it = std::lower_bound(by_path.begin(), by_path.end(), rel.c_str(),
		                           [&](uint32_t i, const char* k) { return path_less(e[i].path, k); });
		if (it != by_path.end() && !strcasecmp(e[*it].path, rel.c_str())) return (int32_t)*it;
		return -1;
	}

	static bool on_entry(const rm_gamelist_entry_t* g, void* ctx) {
		Build* b = (Build*)ctx;
		int32_t i = b->find(b->rel_path(g->path));
		if (i < 0) {
			b->sys->gamelist_missing++;
			return true;
		}
		rm_entry_t& en = b->e[i];
		if (en.in_gamelist) return true;  // duplicate entry: first one wins, as in ES
		en.in_gamelist = 1;
		b->sys->gamelist_matched++;
		if (g->name[0]) {
			en.name = g_arena.dup(g->name);
			b->x[i].named = true;
		}
		en.desc = g_arena.dup(g->desc);
		en.image = b->media_path(g->image);
		en.thumbnail = b->media_path(g->thumbnail);
		en.marquee = b->media_path(g->marquee);
		en.video = b->media_path(g->video);
		en.developer = g_arena.dup(g->developer);
		en.publisher = g_arena.dup(g->publisher);
		en.genre = g_arena.dup(g->genre);
		en.players = g_arena.dup(g->players);
		en.release = g_arena.dup(g->releasedate);
		if (g->rating[0]) en.rating = (float)atof(g->rating);
		en.favorite = rm_gamelist_bool(g->favorite);
		b->x[i].hidden = rm_gamelist_bool(g->hidden);
		return true;
	}

	// media/scraped.xml (the on-board scraper's, src/net/rm_scrape.h): the
	// same format, but it only fills what gamelist.xml left empty.
	static void fill(const char** field, const char* v) {
		if (!**field && *v) *field = g_arena.dup(v);
	}
	static bool on_scraped(const rm_gamelist_entry_t* g, void* ctx) {
		Build* b = (Build*)ctx;
		int32_t i = b->find(b->rel_path(g->path));
		if (i < 0) return true;
		rm_entry_t& en = b->e[i];
		if (g->name[0] && !b->x[i].named) {
			en.name = g_arena.dup(g->name);
			b->x[i].named = true;
		}
		fill(&en.desc, g->desc);
		fill(&en.developer, g->developer);
		fill(&en.publisher, g->publisher);
		fill(&en.genre, g->genre);
		fill(&en.players, g->players);
		fill(&en.release, g->releasedate);
		return true;
	}

	// Arcade: the details Retro_Metro keeps for its sets (src/catalog/rm_systems.cpp),
	// where gamelist.xml left a field empty; before the scraper's.
	void merge_arcade() {
		if (strcmp(sys->info->id, "arcade")) return;
		for (rm_entry_t& en : e) {
			const rm_arcade_set_t* a = en.is_folder ? nullptr : rm_arcade_set(en.file);
			if (!a) continue;
			fill(&en.desc, a->desc);
			fill(&en.developer, a->developer);
			fill(&en.publisher, a->publisher);
			fill(&en.genre, a->genre);
			fill(&en.players, a->players);
			fill(&en.release, a->release);
		}
	}

	// The ST's desktop without a disk, once for each monitor, if there is a TOS,
	// and the STE's if there is one for it.
	void add_desktops(const std::string& bios) {
		bool have = false, have_ste = false;
		uint8_t header[RM_TOS_HEADER];
		if (DIR* d = opendir(bios.c_str())) {
			while (const dirent* de = have_ste ? nullptr : readdir(d)) {
				if (de->d_name[0] == '.' || !rm_read_tos_header((bios + "/" + de->d_name).c_str(), header)) continue;
				have = true;
				have_ste = rm_tos_for_ste(header);
			}
			closedir(d);
		}
		if (!have) return;
		static const struct {
			const char *file, *desc, *release;
		} DESKTOPS[] = {
			{RM_ST_COLOR,
		     "The Atari ST as a computer, with the color monitor. Use a USB mouse and keyboard. Your own disks and the "
		     "hard disk are in the in-game menu.",
		     "19850601T000000"},
			{RM_ST_MONO,
		     "The Atari ST as a computer, with the monochrome monitor: 640x400, for work. Use a USB mouse and "
		     "keyboard. Your own disks and the hard disk are in the in-game menu.",
		     "19850601T000000"},
			{RM_ST_STE,
		     "The Atari STE as a computer, with 4096 colors, sampled sound and the blitter. Use a USB mouse and "
		     "keyboard. Your own disks, the hard disk and the monitor are in the in-game menu.",
		     "19890101T000000"},
		};
		for (const auto& desktop : DESKTOPS) {
			const char* file = desktop.file;
			if (!have_ste && !strcmp(file, RM_ST_STE)) continue;
			add(file, file, RM_ENTRY_NONE, false);
			rm_entry_t& en = e.back();
			en.builtin = 1;
			en.desc = desktop.desc;
			en.developer = en.publisher = "Atari";
			en.genre = "Computer";
			en.release = desktop.release;
		}
	}

	// The Amiga without a game, if there is a Kickstart
	void add_workbench(const std::string& bios) {
		bool have = false;
		unsigned version, revision;
		if (DIR* d = opendir(bios.c_str())) {
			while (const dirent* de = have ? nullptr : readdir(d))
				have = de->d_name[0] != '.' && rm_kickstart_version((bios + "/" + de->d_name).c_str(), &version, &revision);
			closedir(d);
		}
		if (!have) return;
		add(RM_AMIGA_WORKBENCH, RM_AMIGA_WORKBENCH, RM_ENTRY_NONE, false);
		rm_entry_t& en = e.back();
		en.builtin = 1;
		en.desc = "The Amiga as a computer, for Workbench and the programs on the hard disk. Needs your own Workbench, as disks "
		          "in the folder bios or on the hard disk. Use a USB mouse and keyboard. The hard disk and the Kickstart are in "
		          "the in-game menu.";
		en.developer = en.publisher = "Commodore";
		en.genre = "Computer";
		en.release = "19870101T000000";
	}

	// A computer by itself: started without a file, if its ROM is there.
	void add_basic() {
		std::string bios, rom;
		const bool st = !strcmp(sys->info->id, "atarist");
		const bool amiga = !strcmp(sys->info->id, "amiga");
		if ((!st && !amiga && strcmp(sys->info->id, "zxspectrum")) || !find_child(root, "bios", true, &bios)) return;
		if (st) return add_desktops(bios);
		if (amiga) return add_workbench(bios);
		for (bool is128 : {false, true}) {
			bool have = false;
			for (const char* const* n = rm_spectrum_rom_names(is128); *n && !have; n++)
				have = find_child(bios, *n, false, &rom);
			if (!have) continue;
			const char* file = is128 ? "128K BASIC" RM_BASIC_EXT : "48K BASIC" RM_BASIC_EXT;
			add(file, file, RM_ENTRY_NONE, false);
			rm_entry_t& en = e.back();
			en.builtin = 1;
			en.desc = is128 ? "The Spectrum 128 as a computer, with its start menu. Needs a USB keyboard. To keep a "
			                  "program, open the in-game menu and choose Save as program."
			                : "The Spectrum as a computer. Needs a USB keyboard; one key types a whole command. To keep "
			                  "a program, open the in-game menu and choose Save as program.";
			en.developer = en.publisher = "Sinclair Research";
			en.genre = "Computer";
			en.release = is128 ? "19850101T000000" : "19820101T000000";
		}
	}

	void merge_scraped() {
		if (scraped.empty()) return;
		if (rm_gamelist_parse(scraped.c_str(), on_scraped, this) < 0) logf("  %s: could not read", scraped.c_str());
	}

	void merge_gamelist() {
		by_path.resize(e.size());
		for (uint32_t i = 0; i < e.size(); i++) by_path[i] = i;
		std::sort(by_path.begin(), by_path.end(),
		          [&](uint32_t a, uint32_t b) { return path_less(e[a].path, e[b].path); });
		if (gamelist.empty()) {
			sys->gamelist_entries = -1;
			return;
		}
		sys->gamelist_entries = rm_gamelist_parse(gamelist.c_str(), on_entry, this);
		if (sys->gamelist_entries < 0) logf("  %s: could not read", gamelist.c_str());
	}

	// media/<kind>/<rom file name minus extension>.<anything>
	void media_by_name() {
		static const size_t fields[KINDS] = {offsetof(rm_entry_t, thumbnail), offsetof(rm_entry_t, image),
		                                     offsetof(rm_entry_t, marquee), offsetof(rm_entry_t, video)};
		std::vector<bool> got(e.size(), false);
		for (int k = 0; k < KINDS; k++) {
			const std::string& kdir = kind_dir[k];
			if (kdir.empty()) continue;
			// stem -> file name, sorted by stem
			std::vector<std::pair<std::string, std::string>> files;
			DIR* d = opendir(kdir.c_str());
			if (!d) continue;
			PictureFolder pictures{kdir, {}};
			while (struct dirent* de = readdir(d)) {
				if (de->d_name[0] == '.') continue;
				const char* dot = strrchr(de->d_name, '.');
				if (!dot) continue;
				files.push_back({std::string(de->d_name, dot - de->d_name), de->d_name});
				// Straight after readdir(), the board's FAT driver has it in memory
				struct stat st;
				if (k != VIDEOS && !stat((kdir + "/" + de->d_name).c_str(), &st) && S_ISREG(st.st_mode))
					pictures.files.push_back({de->d_name, st});
			}
			closedir(d);
			if (k != VIDEOS) g_pictures.push_back(std::move(pictures));
			std::sort(files.begin(), files.end(),
			          [](const auto& a, const auto& b) { return strcasecmp(a.first.c_str(), b.first.c_str()) < 0; });
			for (size_t i = 0; i < e.size(); i++) {
				rm_entry_t& en = e[i];
				const char** field = (const char**)((char*)&en + fields[k]);
				if (en.is_folder || **field) continue;
				const char* dot = strrchr(en.file, '.');
				std::string stem(en.file, dot ? (size_t)(dot - en.file) : strlen(en.file));
				auto it = std::lower_bound(files.begin(), files.end(), stem, [](const auto& a, const std::string& s) {
					return strcasecmp(a.first.c_str(), s.c_str()) < 0;
				});
				if (it != files.end() && !strcasecmp(it->first.c_str(), stem.c_str())) {
					*field = g_arena.dup(kdir + "/" + it->second);
					if (!got[i]) {
						got[i] = true;
						sys->media_by_name++;
					}
				}
			}
		}
	}

	// All of it. False: out of memory.
	bool run(const std::string& dir) {
		scan(dir, "", RM_ENTRY_NONE, 0);
		look_into_media();
		add_basic();
		merge_gamelist();
		merge_arcade();
		merge_scraped();
		media_by_name();
		return finish();
	}

	// Hidden/empty pruning, default names, sorting, child ranges.
	bool finish() {
		const uint32_t n = (uint32_t)e.size();
		// Hiding a folder hides everything in it. Parents precede children.
		for (uint32_t i = 0; i < n; i++) {
			if (e[i].parent != RM_ENTRY_NONE && x[e[i].parent].hidden) x[i].hidden = true;
		}
		for (uint32_t i = 0; i < n; i++) {
			if (x[i].hidden && !e[i].is_folder) sys->hidden++;
		}
		// Count games per folder, bottom-up (children come after their parent).
		for (uint32_t i = n; i-- > 0;) {
			if (x[i].hidden) continue;
			uint32_t add = e[i].is_folder ? e[i].game_count : 1;
			if (e[i].parent == RM_ENTRY_NONE) sys->game_count += add;
			else e[e[i].parent].game_count += add;
		}
		std::vector<uint32_t> keep;
		for (uint32_t i = 0; i < n; i++) {
			if (!x[i].hidden && (!e[i].is_folder || e[i].game_count > 0)) keep.push_back(i);
		}
		// Default names.
		char title[256];
		for (uint32_t i : keep) {
			if (x[i].named) continue;
			if (e[i].is_folder) {
				e[i].name = e[i].file;
			} else if (const char* t = !strcmp(sys->info->id, "arcade") ? rm_arcade_title(e[i].file) : nullptr) {
				e[i].name = t;  // a set name ("pacman") says little; the table has the title
			} else {
				rm_title_from_file(e[i].file, title, sizeof(title));
				e[i].name = g_arena.dup(title);
			}
		}
		auto group_less = [&](uint32_t a, uint32_t b) {
			// Top level first, then grouped by parent; folders before games; by name.
			uint64_t pa = e[a].parent == RM_ENTRY_NONE ? 0 : (uint64_t)e[a].parent + 1;
			uint64_t pb = e[b].parent == RM_ENTRY_NONE ? 0 : (uint64_t)e[b].parent + 1;
			if (pa != pb) return pa < pb;
			if (e[a].is_folder != e[b].is_folder) return e[a].is_folder > e[b].is_folder;
			int c = strcasecmp(e[a].name, e[b].name);
			if (c) return c < 0;
			return strcasecmp(e[a].file, e[b].file) < 0;
		};
		// Two games whose cleaned names collide ("Tetris (USA)", "Tetris (Japan)")
		// keep their full file names so they can be told apart.
		std::sort(keep.begin(), keep.end(), group_less);
		for (size_t k = 0; k + 1 < keep.size();) {
			size_t j = k + 1;
			while (j < keep.size() && e[keep[j]].parent == e[keep[k]].parent && !e[keep[j]].is_folder &&
			       !e[keep[k]].is_folder && !strcasecmp(e[keep[j]].name, e[keep[k]].name))
				j++;
			if (j - k > 1) {
				for (size_t m = k; m < j; m++) {
					uint32_t i = keep[m];
					if (x[i].named) continue;
					const char* dot = strrchr(e[i].file, '.');
					e[i].name = g_arena.dup(e[i].file, dot ? (size_t)(dot - e[i].file) : strlen(e[i].file));
				}
			}
			k = j;
		}
		std::sort(keep.begin(), keep.end(), group_less);

		// Copy into the arena in sorted order and re-link.
		const uint32_t m = (uint32_t)keep.size();
		rm_entry_t* out = m ? (rm_entry_t*)g_arena.alloc(m * sizeof(rm_entry_t), alignof(rm_entry_t)) : nullptr;
		if (m && !out) return false;
		std::vector<uint32_t> new_index(n, RM_ENTRY_NONE);
		for (uint32_t k = 0; k < m; k++) new_index[keep[k]] = k;
		uint32_t top = 0;
		for (uint32_t k = 0; k < m; k++) {
			out[k] = e[keep[k]];
			out[k].first_child = 0;
			out[k].child_count = 0;
			if (out[k].parent != RM_ENTRY_NONE) out[k].parent = new_index[out[k].parent];
		}
		for (uint32_t k = 0; k < m; k++) {
			uint32_t p = out[k].parent;
			if (p == RM_ENTRY_NONE) {
				top++;
			} else {
				if (out[p].child_count == 0) out[p].first_child = k;
				out[p].child_count++;
			}
		}
		sys->entries = out;
		sys->entry_count = m;
		sys->top_count = top;
		return !g_arena.oom;
	}
};

}  // namespace

// ---- Public API -----------------------------------------------------------

bool rm_catalog_pictures(const char* dir, void (*fn)(void* ctx, const char* name, const struct stat* st), void* ctx) {
	for (const PictureFolder& p : g_pictures) {
		if (p.dir != dir) continue;
		for (const PictureFolder::File& f : p.files) fn(ctx, f.name.c_str(), &f.st);
		return true;
	}
	return false;
}

void rm_catalog_forget_pictures(void) {
	std::vector<PictureFolder>().swap(g_pictures);
}

void rm_catalog_free(void) {
	rm_catalog_forget_pictures();
	g_systems.clear();
	g_systems.shrink_to_fit();
	g_fav.clear();
	g_fav.shrink_to_fit();
	g_fav_from.clear();
	g_fav_changes.clear();
	g_arena.clear();
}

namespace {

bool is_fav_sys(const rm_system_t* s) {
	return s && s->info == &FAVORITES_INFO;
}

// The Favorites category from the systems' favorite flags; the last system.
void rebuild_favorites() {
	if (!g_systems.empty() && is_fav_sys(&g_systems.back())) g_systems.pop_back();
	g_fav.clear();
	g_fav_from.clear();
	if (g_systems.empty()) return;
	for (uint32_t si = 0; si < g_systems.size(); si++) {
		const rm_system_t& s = g_systems[si];
		for (uint32_t i = 0; i < s.entry_count; i++) {
			const rm_entry_t& e = s.entries[i];
			if (e.is_folder || !e.favorite) continue;
			rm_entry_t f = e;
			f.parent = RM_ENTRY_NONE;
			f.first_child = f.child_count = f.game_count = 0;
			g_fav.push_back(f);
			g_fav_from.push_back({si, i});
		}
	}
	rm_system_t fav;
	memset(&fav, 0, sizeof(fav));
	fav.info = &FAVORITES_INFO;
	fav.dir = "";
	fav.entries = g_fav.data();
	fav.entry_count = fav.top_count = fav.game_count = (uint32_t)g_fav.size();
	fav.gamelist_entries = -1;
	g_systems.push_back(fav);
}

std::string fav_key(const rm_system_t& s, const rm_entry_t& e) {
	return std::string(s.info->id) + "/" + e.path;
}

// Applies one change ("nes/Foo.nes" -> on) to the catalog, if that game is on the card.
void apply_fav_change(const std::string& key, bool on) {
	size_t slash = key.find('/');
	if (slash == std::string::npos) return;
	for (rm_system_t& s : g_systems) {
		if (is_fav_sys(&s) || key.compare(0, slash, s.info->id) != 0 || strlen(s.info->id) != slash) continue;
		for (uint32_t i = 0; i < s.entry_count; i++)
			if (!s.entries[i].is_folder && !strcmp(s.entries[i].path, key.c_str() + slash + 1))
				s.entries[i].favorite = on;
	}
}

void load_favorites() {
	// A power cut between the two last steps of save_favorites() leaves only the new file.
	struct stat st;
	if (stat(g_fav_file.c_str(), &st) != 0) rename((g_fav_file + ".tmp").c_str(), g_fav_file.c_str());
	FILE* f = fopen(g_fav_file.c_str(), "r");
	if (!f) return;
	char line[600];
	while (fgets(line, sizeof(line), f)) {
		size_t n = strcspn(line, "\r\n");
		line[n] = 0;
		if (line[0] != '+' && line[0] != '-') continue;  // comments, blank lines
		g_fav_changes.push_back({line + 1, line[0] == '+'});
		apply_fav_change(line + 1, line[0] == '+');
	}
	fclose(f);
}

bool save_favorites() {
	std::string dir = g_fav_file.substr(0, g_fav_file.rfind('/'));
	mkdir(dir.c_str(), 0777);  // usually there already (settings.json)
	// A new file, then a rename: truncating the old one makes the next save on
	// the card slow (see save() in rm_net.cpp).
	const std::string tmp = g_fav_file + ".tmp";
	FILE* f = fopen(tmp.c_str(), "w");
	if (!f) return false;
	fputs("# Retro_Metro favorites marked on the board: + a favorite, - not (over gamelist.xml)\n", f);
	for (const auto& c : g_fav_changes) fprintf(f, "%c%s\n", c.second ? '+' : '-', c.first.c_str());
	if (fclose(f) != 0) return false;
	remove(g_fav_file.c_str());  // FAT's rename won't overwrite
	return rename(tmp.c_str(), g_fav_file.c_str()) == 0;
}

}  // namespace

bool rm_catalog_is_favorites(const rm_system_t* sys) {
	return is_fav_sys(sys);
}

void rm_catalog_resolve(const rm_system_t* sys, uint32_t entry, const rm_system_t** out_sys, uint32_t* out_entry) {
	*out_sys = sys;
	*out_entry = entry;
	if (!is_fav_sys(sys) || entry >= g_fav_from.size()) return;
	*out_sys = &g_systems[g_fav_from[entry].first];
	*out_entry = g_fav_from[entry].second;
}

bool rm_catalog_set_favorite(const rm_system_t* sys, uint32_t entry, bool on) {
	const rm_system_t* rs;
	uint32_t ri;
	rm_catalog_resolve(sys, entry, &rs, &ri);
	if (!rs || is_fav_sys(rs) || ri >= rs->entry_count) return false;
	rm_system_t& s = g_systems[(size_t)(rs - g_systems.data())];
	s.entries[ri].favorite = on;
	std::string key = fav_key(s, s.entries[ri]);
	bool found = false;
	for (auto& c : g_fav_changes)
		if (c.first == key) c.second = on, found = true;
	if (!found) g_fav_changes.push_back({key, on});
	rebuild_favorites();
	return save_favorites();
}

size_t rm_catalog_scan(const char* root, rm_catalog_log_fn log) {
	rm_catalog_free();
	g_error[0] = 0;
	g_log = log;
	uint32_t t_all = now_ms();

	std::string roms;
	if (!find_child(root, "roms", true, &roms)) {
		snprintf(g_error, sizeof(g_error), "no roms folder in %s", root);
		return 0;
	}

	for (size_t s = 0; s < RM_SYSTEM_COUNT; s++) {
		const rm_system_info_t* info = &RM_SYSTEMS[s];
		std::string dir;
		bool found = resolve_dir(roms, info->folder, &dir);
		for (const char* a = info->aliases; !found && *a;) {
			while (*a == ' ') a++;
			const char* end = a;
			while (*end && *end != ' ') end++;
			if (end > a) found = resolve_dir(roms, std::string(a, end - a).c_str(), &dir);
			a = end;
		}
		if (!found) continue;

		uint32_t t0 = now_ms();
		rm_system_t sys;
		memset(&sys, 0, sizeof(sys));
		sys.info = info;
		sys.dir = g_arena.dup(dir);
		Build b;
		b.root = root;
		b.sys = &sys;
		if (!b.run(dir)) {
			snprintf(g_error, sizeof(g_error), "out of memory scanning %s", info->id);
			rm_catalog_free();
			return 0;
		}
		sys.scan_ms = now_ms() - t0;

		if (!sys.game_count) {
			if (sys.skipped_files)
				logf("%-12s    0 games: none of its %u files end in %s", info->id, (unsigned)sys.skipped_files,
				     info->exts);
			continue;
		}
		char gl[48];
		if (sys.gamelist_entries < 0) snprintf(gl, sizeof(gl), "no gamelist");
		else
			snprintf(gl, sizeof(gl), "gamelist %u/%d matched", (unsigned)sys.gamelist_matched,
			         (int)sys.gamelist_entries);
		logf("%-12s %4u games  %s, %u skipped files, %u ms", info->id, (unsigned)sys.game_count, gl,
		     (unsigned)sys.skipped_files, (unsigned)sys.scan_ms);
		if (sys.gamelist_missing)
			logf("  %u gamelist entries name files not on the card", (unsigned)sys.gamelist_missing);
		if (sys.hidden) logf("  %u hidden by gamelist", (unsigned)sys.hidden);
		if (b.media_unresolved) logf("  %u media paths point outside /roms; ignored", (unsigned)b.media_unresolved);
		g_systems.push_back(sys);
	}

	// Folders in /roms that aren't a system we run.
	if (DIR* d = opendir(roms.c_str())) {
		while (struct dirent* de = readdir(d)) {
			if (de->d_name[0] == '.' || !is_dir_entry(roms, de)) continue;
			bool known = false;
			for (size_t s = 0; s < RM_SYSTEM_COUNT && !known; s++) {
				const char* f = RM_SYSTEMS[s].folder;
				size_t n = strcspn(f, "/");
				known = strlen(de->d_name) == n && !strncasecmp(de->d_name, f, n);
				for (const char* a = RM_SYSTEMS[s].aliases; !known && *a;) {
					while (*a == ' ') a++;
					size_t len = strcspn(a, " ");
					known = len && strlen(de->d_name) == len && !strncasecmp(de->d_name, a, len);
					a += len;
				}
			}
			if (!known) logf("ignored %s/%s: not a system Retro_Metro runs", roms.c_str(), de->d_name);
		}
		closedir(d);
	}

	g_root = root;
	g_fav_file = std::string(root) + "/retro_metro/favorites.txt";
	load_favorites();
	rebuild_favorites();

	logf("catalog: %u systems, %u KB, %u ms", (unsigned)g_systems.size(), (unsigned)(g_arena.used / 1024),
	     (unsigned)(now_ms() - t_all));
	g_log = nullptr;
	return g_systems.size();
}

bool rm_catalog_rescan_system(const char* id) {
	for (rm_system_t& s : g_systems) {
		if (is_fav_sys(&s) || strcmp(s.info->id, id)) continue;
		rm_system_t sys;
		memset(&sys, 0, sizeof(sys));
		sys.info = s.info;
		sys.dir = s.dir;
		Build b;
		b.root = g_root;
		b.sys = &sys;
		const bool ok = b.run(s.dir);
		rm_catalog_forget_pictures();
		if (!ok || !sys.game_count) return false;
		s = sys;
		for (const auto& c : g_fav_changes) apply_fav_change(c.first, c.second);
		rebuild_favorites();
		return true;
	}
	return false;
}

const char* rm_catalog_error(void) {
	return g_error;
}
size_t rm_catalog_system_count(void) {
	return g_systems.size();
}
const rm_system_t* rm_catalog_system(size_t i) {
	return i < g_systems.size() ? &g_systems[i] : nullptr;
}
size_t rm_catalog_memory_used(void) {
	return g_arena.used;
}

bool rm_catalog_entry_path(const rm_system_t* sys, const rm_entry_t* e, char* out, size_t cap) {
	int n = snprintf(out, cap, "%s/%s", sys->dir, e->path);
	return n > 0 && (size_t)n < cap;
}

int rm_release_year(const char* r) {
	if (!r || strlen(r) < 4) return 0;
	int y = 0;
	for (int i = 0; i < 4; i++) {
		if (r[i] < '0' || r[i] > '9') return 0;
		y = y * 10 + (r[i] - '0');
	}
	return y;
}

void rm_title_from_file(const char* file, char* out, size_t cap) {
	if (!cap) return;
	const char* dot = strrchr(file, '.');
	size_t n = dot && dot != file ? (size_t)(dot - file) : strlen(file);
	if (n >= cap) n = cap - 1;
	memcpy(out, file, n);
	out[n] = 0;
	size_t stem = n;
	// Strip trailing "(...)" and "[...]" groups: No-Intro/GoodTools tags.
	for (;;) {
		while (n > 0 && out[n - 1] == ' ') n--;
		if (n == 0 || (out[n - 1] != ')' && out[n - 1] != ']')) break;
		char close = out[n - 1], open = close == ')' ? '(' : '[';
		size_t i = n - 1;
		int depth = 0;
		for (;;) {
			if (out[i] == close) depth++;
			else if (out[i] == open && --depth == 0) break;
			if (i == 0) break;
			i--;
		}
		if (depth != 0 || i == 0) break;  // unbalanced, or the whole name is a tag
		n = i;
	}
	while (n > 0 && out[n - 1] == ' ') n--;
	if (n == 0) n = stem;  // never strip a name to nothing
	out[n] = 0;
}
