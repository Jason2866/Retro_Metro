// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

#include "launcher/launcher.h"

// Built with the launcher only (see launcher.cpp).
#if defined(__has_include)
#if __has_include("lvgl.h")
#define RM_LAUNCHER_HAS_LVGL 1
#endif
#endif

#ifdef RM_LAUNCHER_HAS_LVGL

#include "launcher/launcher_art.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <algorithm>
#include <new>
#include <utility>
#include <vector>

#include "lvgl.h"
#include "lvgl_private.h"  // lv_image_decoder_dsc_t's fields
#include "catalog/rm_catalog.h"
#include "rom/rm_rom_loader.h"  // rm_crc32

namespace {

std::string g_root;  // ".../retro_metro/cache/art", or "" (off)

const char* variant_dir(ArtVariant v) {
	switch (v) {
		case ArtVariant::COVER: return "cover";
		case ArtVariant::THUMB: return "thumb";
		case ArtVariant::BEZEL: return "bezel";
		case ArtVariant::BACKGROUND: return "background";
		default: return "marquee";
	}
}

// The card's root, from the cache's: "<card>/retro_metro/cache/art".
std::string card_root() {
	static const char kTail[] = "/retro_metro/cache/art";
	size_t n = sizeof(kTail) - 1;
	if (g_root.size() >= n && g_root.compare(g_root.size() - n, n, kTail) == 0)
		return g_root.substr(0, g_root.size() - n);
	return "";
}

// While art_cache_index_begin()'s index is up: the key of each source in the
// folders it listed, by a CRC of the source's path, and the keys the cache
// has a (non-empty) file for. Each sorted, for a binary search.
struct Index {
	bool on = false;
	std::vector<std::pair<uint32_t, uint32_t>> sources;  // (CRC of the path, source_key)
	std::vector<uint32_t> cached[3];                     // COVER, THUMB, MARQUEE
};
Index g_index;

int indexed_slot(ArtVariant v) {
	switch (v) {
		case ArtVariant::COVER: return 0;
		case ArtVariant::THUMB: return 1;
		case ArtVariant::MARQUEE: return 2;
		default: return -1;
	}
}

uint32_t path_crc(const std::string& path) {
	return rm_crc32(0, path.data(), path.size());
}

uint32_t source_key_stat(const std::string& src);
uint32_t source_key_of(const std::string& src, const struct stat* st);

uint32_t source_key(const std::string& src) {
	if (g_index.on) {
		uint32_t c = path_crc(src);
		auto it = std::lower_bound(g_index.sources.begin(), g_index.sources.end(), std::make_pair(c, 0u));
		if (it != g_index.sources.end() && it->first == c) return it->second;
	}
	return source_key_stat(src);
}

// What names a source in the cache, the same on a computer and on the
// board, so a card prepared on a computer (launcher_host --prepare) needs no
// converting on the board:
//   * its path within the card ("/bezels/x/systems/nes.png"), not the
//     mount point ("/Volumes/RETMET1" there, "/sdcard" here);
//   * its size;
//   * its modification time, in a form both agree on. FAT keeps local time
//     with no zone (exFAT adds an offset the board's FatFS ignores), so the
//     two can read times hours apart; zones differ by multiples of 15
//     minutes, so the time is taken modulo 900 s, and in 2 s steps (FAT's
//     resolution as the board reads it). An edit still changes it, except
//     one exactly a multiple of 15 minutes later.
// A changed source gets a new name, so a cached file is fresh when it
// exists. (Comparing file times instead needed a clock: the board has none,
// so everything it wrote was dated 1980, and the art was rebuilt at every
// start.)
//
// `st`: the source's stat(), or null if it couldn't be read.
uint32_t source_key_of(const std::string& src, const struct stat* st) {
	std::string root = card_root(), rel = src;
	if (!root.empty() && src.compare(0, root.size(), root) == 0) rel = src.substr(root.size());
	uint32_t key = rm_crc32(0, rel.data(), rel.size());
	if (st) {
		int64_t t = (int64_t)st->st_mtime;
		uint32_t facts[2] = {(uint32_t)st->st_size, (uint32_t)((((t % 900) + 900) % 900) / 2)};
		key = rm_crc32(key, facts, sizeof(facts));
	}
	return key;
}

uint32_t source_key_stat(const std::string& src) {
	struct stat s;
	return source_key_of(src, stat(src.c_str(), &s) == 0 ? &s : nullptr);
}

std::string cache_file(const std::string& src, ArtVariant v) {
	char name[16];
	snprintf(name, sizeof(name), "%08x.bin", (unsigned)source_key(src));
	return g_root + "/" + variant_dir(v) + "/" + name;
}

bool fresh(const std::string& cached) {
	struct stat c;
	return stat(cached.c_str(), &c) == 0 && c.st_size > 0;
}

// Whether `src` is cached as `v`: from the index while it's up.
bool fresh_for(const std::string& src, ArtVariant v) {
	int slot = indexed_slot(v);
	if (g_index.on && slot >= 0) {
		const std::vector<uint32_t>& k = g_index.cached[slot];
		return std::binary_search(k.begin(), k.end(), source_key(src));
	}
	return fresh(cache_file(src, v));
}

// Every file in `dir`, each stat()ed straight after readdir() returned it.
// ESP-IDF's FAT driver keeps what readdir() read and answers a stat() of
// that same path from it; otherwise each stat() searches the folder on the
// card (~14 ms in a folder of ~450 pictures). Only the first stat() of it:
// the driver forgets it then, so `fn` gets that one. Elsewhere it's a plain
// stat().
template <typename Fn>
void list_dir(const std::string& dir, Fn fn) {
	DIR* d = opendir(dir.c_str());
	if (!d) return;
	while (struct dirent* de = readdir(d)) {
		if (de->d_name[0] == '.') continue;
		std::string path = dir + "/" + de->d_name;
		struct stat st;
		if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) fn(path, de->d_name, st);
	}
	closedir(d);
}

void mkdirs_for(const std::string& file) {
	for (size_t i = 1; (i = file.find('/', i)) != std::string::npos; i++) mkdir(file.substr(0, i).c_str(), 0755);
}

// A decoded picture as straight (not premultiplied) 8-bit RGBA.
struct Rgba {
	int w = 0, h = 0;
	std::vector<uint8_t> px;  // w * h * 4: r, g, b, a
};

// LVGL's decoded buffer -> RGBA. The decoders hand back ARGB8888 (PNG),
// RGB888/XRGB8888 (JPEG) or RGB565; anything else is refused.
bool to_rgba(const lv_draw_buf_t* buf, Rgba* out) {
	const lv_image_header_t& h = buf->header;
	out->w = h.w;
	out->h = h.h;
	try {
		out->px.resize((size_t)h.w * h.h * 4);
	} catch (const std::bad_alloc&) {  // decode_rgba() makes room and tries again
		out->px.clear();
		out->px.shrink_to_fit();
		return false;
	}
	uint8_t* o = out->px.data();
	for (uint32_t y = 0; y < h.h; y++) {
		const uint8_t* row = buf->data + (size_t)y * h.stride;
		for (uint32_t x = 0; x < h.w; x++, o += 4) {
			switch (h.cf) {
				case LV_COLOR_FORMAT_ARGB8888: {  // memory order B, G, R, A
					const uint8_t* p = row + x * 4;
					o[0] = p[2];
					o[1] = p[1];
					o[2] = p[0];
					o[3] = p[3];
					break;
				}
				case LV_COLOR_FORMAT_XRGB8888: {
					const uint8_t* p = row + x * 4;
					o[0] = p[2];
					o[1] = p[1];
					o[2] = p[0];
					o[3] = 255;
					break;
				}
				case LV_COLOR_FORMAT_RGB888: {  // B, G, R
					const uint8_t* p = row + x * 3;
					o[0] = p[2];
					o[1] = p[1];
					o[2] = p[0];
					o[3] = 255;
					break;
				}
				case LV_COLOR_FORMAT_RGB565: {
					uint16_t c = (uint16_t)(row[x * 2] | row[x * 2 + 1] << 8);
					uint8_t r = c >> 11 & 31, g = c >> 5 & 63, b = c & 31;
					o[0] = (uint8_t)(r << 3 | r >> 2);
					o[1] = (uint8_t)(g << 2 | g >> 4);
					o[2] = (uint8_t)(b << 3 | b >> 2);
					o[3] = 255;
					break;
				}
				default: return false;
			}
		}
	}
	return true;
}

// A picture to read from: RGBA (an Rgba), or LVGL's ARGB8888 straight from
// its PNG decoder (memory order B, G, R, A), so a cover isn't copied first.
struct View {
	const uint8_t* px;
	int w, h;
	size_t stride;  // bytes per row
	bool bgra;
};

View view_of(const Rgba& img) {
	return {img.px.data(), img.w, img.h, (size_t)img.w * 4, false};
}

inline void read_px(const View& in, int x, int y, int* r, int* g, int* b, int* a) {
	const uint8_t* p = in.px + (size_t)y * in.stride + (size_t)x * 4;
	*r = in.bgra ? p[2] : p[0];
	*g = p[1];
	*b = in.bgra ? p[0] : p[2];
	*a = p[3];
}

// One axis of a shrink: which source pixels each output pixel covers, and
// how much of each (weights summing to 1).
struct Axis {
	std::vector<int> first, count;
	std::vector<float> w;  // count[o] weights for output o, one after another
	std::vector<int> at;   // where output o's weights start in w
};

Axis shrink_axis(int in_n, int out_n) {
	Axis a;
	a.first.resize(out_n);
	a.count.resize(out_n);
	a.at.resize(out_n);
	double s = (double)in_n / out_n;  // once per pixel of the axis, not per pixel of the picture
	for (int o = 0; o < out_n; o++) {
		double x0 = o * s, x1 = x0 + s;
		int i0 = (int)x0, i1 = (int)ceil(x1);
		if (i1 > in_n) i1 = in_n;
		if (i1 <= i0) i1 = i0 + 1;
		a.first[o] = i0;
		a.count[o] = i1 - i0;
		a.at[o] = (int)a.w.size();
		double sum = 0;
		for (int i = i0; i < i1; i++) sum += fmin(x1, i + 1.0) - fmax(x0, (double)i);
		for (int i = i0; i < i1; i++)
			a.w.push_back((float)((fmin(x1, i + 1.0) - fmax(x0, (double)i)) / (sum > 0 ? sum : 1)));
	}
	return a;
}

inline uint8_t to_byte(float v) {
	return v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)(v + 0.5f);
}

// Resizes to tw x th: an area average when shrinking (every source pixel
// counts, so no shimmer or lost detail), bilinear when growing. Colors are
// weighted by alpha so transparent edges don't darken.
//
// Single-precision math: the board's FPU does floats only (doubles were
// done in software, seconds a cover). A shrink goes an output row at a
// time: the source rows it covers are summed into one row (`acc`), which is
// then summed across.
Rgba resize(const View& in, int tw, int th) {
	Rgba out;
	out.w = tw;
	out.h = th;
	out.px.resize((size_t)tw * th * 4);
	if (in.w >= tw && in.h >= th) {
		Axis ax = shrink_axis(in.w, tw), ay = shrink_axis(in.h, th);
		std::vector<float> acc((size_t)in.w * 4);
		for (int y = 0; y < th; y++) {
			std::fill(acc.begin(), acc.end(), 0.0f);
			for (int k = 0; k < ay.count[y]; k++) {
				int sy = ay.first[y] + k;
				float wy = ay.w[ay.at[y] + k];
				float* o = acc.data();
				for (int x = 0; x < in.w; x++, o += 4) {
					int r, g, b, a;
					read_px(in, x, sy, &r, &g, &b, &a);
					if (!a) continue;
					float wa = wy * a;
					o[0] += wa * r;
					o[1] += wa * g;
					o[2] += wa * b;
					o[3] += wa;
				}
			}
			uint8_t* o = &out.px[(size_t)y * tw * 4];
			for (int x = 0; x < tw; x++, o += 4) {
				float r = 0, g = 0, b = 0, a = 0;
				const float* wx = &ax.w[ax.at[x]];
				const float* p = &acc[(size_t)ax.first[x] * 4];
				for (int k = 0; k < ax.count[x]; k++, p += 4) {
					r += wx[k] * p[0];
					g += wx[k] * p[1];
					b += wx[k] * p[2];
					a += wx[k] * p[3];
				}
				if (a > 0) {
					o[0] = to_byte(r / a);
					o[1] = to_byte(g / a);
					o[2] = to_byte(b / a);
				} else {
					o[0] = o[1] = o[2] = 0;
				}
				o[3] = to_byte(a);
			}
		}
		return out;
	}
	float sx = (float)in.w / tw, sy = (float)in.h / th;  // grow: bilinear
	for (int y = 0; y < th; y++) {
		float fy = (y + 0.5f) * sy - 0.5f;
		int iy = (int)floorf(fy);
		float dy = fy - iy;
		for (int x = 0; x < tw; x++) {
			float fx = (x + 0.5f) * sx - 0.5f;
			int ix = (int)floorf(fx);
			float dx = fx - ix;
			float r = 0, g = 0, b = 0, a = 0;
			for (int k = 0; k < 4; k++) {
				int cx = ix + (k & 1), cy = iy + (k >> 1);
				cx = cx < 0 ? 0 : cx >= in.w ? in.w - 1 : cx;
				cy = cy < 0 ? 0 : cy >= in.h ? in.h - 1 : cy;
				float w = ((k & 1) ? dx : 1 - dx) * ((k >> 1) ? dy : 1 - dy);
				int pr, pg, pb, pa;
				read_px(in, cx, cy, &pr, &pg, &pb, &pa);
				float wa = w * pa;
				r += wa * pr;
				g += wa * pg;
				b += wa * pb;
				a += wa;
			}
			uint8_t* o = &out.px[((size_t)y * tw + x) * 4];
			if (a > 0) {
				o[0] = to_byte(r / a);
				o[1] = to_byte(g / a);
				o[2] = to_byte(b / a);
			} else {
				o[0] = o[1] = o[2] = 0;
			}
			o[3] = to_byte(a);
		}
	}
	return out;
}

Rgba resize(const Rgba& in, int tw, int th) {
	return resize(view_of(in), tw, th);
}

// A picture, decoded out of LVGL's image cache, to read from: PNGs straight
// from the decoder's buffer, anything else (JPEG, ...) copied to RGBA. A
// full-size decode needs w x h x 4 bytes in one block (a 480x680 cover:
// 1.3 MB). If that fails, LVGL's image cache is emptied (it can hold
// megabytes: the pictures on screen, some of them big PNGs shown as they
// are because they weren't converted yet) and it tries once more.
struct Decoded {
	lv_image_decoder_dsc_t dsc;
	bool open = false;
	Rgba copy;  // when it isn't ARGB8888
	View view = {};

	bool load(const std::string& lv_src) {
		for (int attempt = 0; attempt < 2; attempt++) {
			if (attempt) lv_image_cache_drop(nullptr);
			lv_image_decoder_args_t args;
			memset(&args, 0, sizeof(args));
			args.no_cache = true;  // a one-off decode: keep it out of LVGL's image cache
			memset(&dsc, 0, sizeof(dsc));
			if (lv_image_decoder_open(&dsc, lv_src.c_str(), &args) != LV_RESULT_OK) continue;
			open = true;
			const lv_draw_buf_t* buf = dsc.decoded;
			if (buf && buf->header.w > 0 && buf->header.h > 0) {
				if (buf->header.cf == LV_COLOR_FORMAT_ARGB8888) {
					view = {buf->data, (int)buf->header.w, (int)buf->header.h, buf->header.stride, true};
					return true;
				}
				if (to_rgba(buf, &copy)) {
					close();  // the copy is all that's needed
					view = view_of(copy);
					return true;
				}
			}
			close();
		}
		return false;
	}
	void close() {
		if (open) lv_image_decoder_close(&dsc);
		open = false;
	}
	~Decoded() { close(); }
};

// Decodes a picture to RGBA (a copy: for the pictures that are changed in place).
bool decode_rgba(const std::string& lv_src, Rgba* img) {
	Decoded d;
	if (!d.load(lv_src)) return false;
	if (!d.view.bgra) {
		*img = std::move(d.copy);
		return true;
	}
	try {
		img->w = d.view.w;
		img->h = d.view.h;
		img->px.resize((size_t)img->w * img->h * 4);
	} catch (const std::bad_alloc&) {
		return false;
	}
	for (int y = 0; y < img->h; y++)
		for (int x = 0; x < img->w; x++) {
			int r, g, b, a;
			read_px(d.view, x, y, &r, &g, &b, &a);
			uint8_t* o = &img->px[((size_t)y * img->w + x) * 4];
			o[0] = (uint8_t)r;
			o[1] = (uint8_t)g;
			o[2] = (uint8_t)b;
			o[3] = (uint8_t)a;
		}
	return true;
}

// The size a picture is shown at in `v`'s box: fitted, keeping its shape.
void fit_size(int w, int h, ArtVariant v, int* tw, int* th) {
	int bw, bh;
	art_variant_box(v, &bw, &bh);
	double s = fmin((double)bw / w, (double)bh / h);
	*tw = (int)lround(w * s);
	*th = (int)lround(h * s);
	if (*tw < 1) *tw = 1;
	if (*th < 1) *th = 1;
}

// Writes an LVGL .bin: the image header, then RGB565 (and, for RGB565A8,
// an alpha plane of w x h bytes after it). Through a temp file, then rename.
bool write_bin(const std::string& path, const Rgba& img) {
	bool alpha = false;
	for (size_t i = 3; i < img.px.size() && !alpha; i += 4) alpha = img.px[i] < 255;
	lv_image_header_t h;
	memset(&h, 0, sizeof(h));
	h.magic = LV_IMAGE_HEADER_MAGIC;
	h.cf = alpha ? LV_COLOR_FORMAT_RGB565A8 : LV_COLOR_FORMAT_RGB565;
	h.w = (uint32_t)img.w;
	h.h = (uint32_t)img.h;
	h.stride = (uint32_t)img.w * 2;
	std::vector<uint8_t> data((size_t)img.w * img.h * (alpha ? 3 : 2));
	for (size_t i = 0, n = (size_t)img.w * img.h; i < n; i++) {
		const uint8_t* p = &img.px[i * 4];
		uint16_t c = (uint16_t)((p[0] >> 3) << 11 | (p[1] >> 2) << 5 | p[2] >> 3);
		data[i * 2] = (uint8_t)c;
		data[i * 2 + 1] = (uint8_t)(c >> 8);
		if (alpha) data[n * 2 + i] = p[3];
	}
	mkdirs_for(path);
	std::string tmp = path + ".tmp";
	FILE* f = fopen(tmp.c_str(), "wb");
	if (!f) return false;
	bool ok = fwrite(&h, sizeof(h), 1, f) == 1 && fwrite(data.data(), 1, data.size(), f) == data.size();
	ok = fclose(f) == 0 && ok;
	if (!ok) return remove(tmp.c_str()), false;
	remove(path.c_str());  // FAT's rename won't overwrite
	return rename(tmp.c_str(), path.c_str()) == 0;
}

}  // namespace

void art_cache_set_root(const std::string& dir) {
	g_root = dir;
}

std::string art_cache_file(const std::string& src, ArtVariant v) {
	return cache_file(src, v);
}

std::string art_cache_path(const std::string& src, ArtVariant v) {
	if (g_root.empty() || src.empty() || v == ArtVariant::NONE) return src;
	if (g_index.on && indexed_slot(v) >= 0) return fresh_for(src, v) ? cache_file(src, v) : src;
	std::string c = cache_file(src, v);
	return fresh(c) ? c : src;
}

void art_cache_index_begin(const std::vector<std::string>& dirs) {
	art_cache_index_end();
	if (g_root.empty()) return;
	const auto add = [](const std::string& path, const char*, const struct stat& st) {
		g_index.sources.push_back({path_crc(path), source_key_of(path, &st)});
	};
	for (const std::string& dir : dirs) {
		// Most of them were read for the catalog a moment ago
		std::pair<const std::string&, decltype(add)&> ctx{dir, add};
		const bool known = rm_catalog_pictures(
			dir.c_str(),
			[](void* p, const char* name, const struct stat* st) {
				auto& c = *(decltype(ctx)*)p;
				c.second(c.first + "/" + name, name, *st);
			},
			&ctx);
		if (!known) list_dir(dir, add);
	}
	std::sort(g_index.sources.begin(), g_index.sources.end());
	// Two paths with the same CRC would show each other's picture: both are
	// left out, and looked up on the card instead.
	std::vector<std::pair<uint32_t, uint32_t>>& src = g_index.sources;
	size_t kept = 0;
	for (size_t i = 0, next; i < src.size(); i = next) {
		for (next = i + 1; next < src.size() && src[next].first == src[i].first;) next++;
		if (next == i + 1) src[kept++] = src[i];
	}
	src.resize(kept);

	const ArtVariant kinds[3] = {ArtVariant::COVER, ArtVariant::THUMB, ArtVariant::MARQUEE};
	for (int i = 0; i < 3; i++) {
		std::vector<uint32_t>& k = g_index.cached[i];
		list_dir(g_root + "/" + variant_dir(kinds[i]),
		         [&k](const std::string&, const char* name, const struct stat& st) {
					 char* end = nullptr;
					 unsigned long key = strtoul(name, &end, 16);
					 if (st.st_size > 0 && end == name + 8 && !strcmp(end, ".bin")) k.push_back((uint32_t)key);
				 });
		std::sort(k.begin(), k.end());
	}
	g_index.on = true;
}

void art_cache_index_end(void) {
	g_index.on = false;
	std::vector<std::pair<uint32_t, uint32_t>>().swap(g_index.sources);
	for (auto& k : g_index.cached) std::vector<uint32_t>().swap(k);
}

bool art_cache_build(const std::string& src, ArtVariant v, const char* lv_prefix) {
	if (g_root.empty() || src.empty() || v == ArtVariant::NONE) return false;
	std::string out = cache_file(src, v);
	if (fresh(out)) return true;
	if (v != ArtVariant::BEZEL && v != ArtVariant::BACKGROUND) return art_cache_build_fit(src, &v, 1, lv_prefix) == 1;

	Rgba img;
	if (!decode_rgba(std::string(lv_prefix ? lv_prefix : "") + src, &img)) return false;

	// A bezel covers the screen, opaque: stretched to it exactly (they're
	// 16:9 already), over black, so the game shows through the window only.
	if (v == ArtVariant::BEZEL) {
		for (size_t i = 0; i < img.px.size(); i += 4) {
			uint32_t a = img.px[i + 3];
			for (int c = 0; c < 3; c++) img.px[i + c] = (uint8_t)(img.px[i + c] * a / 255);
			img.px[i + 3] = 255;
		}
		int bw, bh;
		art_variant_box(v, &bw, &bh);
		return write_bin(out, (bw == img.w && bh == img.h) ? img : resize(img, bw, bh));
	}

	// A background covers the screen like the launcher's COVER alignment:
	// scaled until both sides fill it, the middle kept, over black.
	if (v == ArtVariant::BACKGROUND) {
		for (size_t i = 0; i < img.px.size(); i += 4) {
			uint32_t a = img.px[i + 3];
			for (int c = 0; c < 3; c++) img.px[i + c] = (uint8_t)(img.px[i + c] * a / 255);
			img.px[i + 3] = 255;
		}
		int bw, bh;
		art_variant_box(v, &bw, &bh);
		double s = fmax((double)bw / img.w, (double)bh / img.h);
		int tw = (int)lround(img.w * s), th = (int)lround(img.h * s);
		if (tw < bw) tw = bw;
		if (th < bh) th = bh;
		Rgba big = (tw == img.w && th == img.h) ? img : resize(img, tw, th);
		Rgba crop;
		crop.w = bw;
		crop.h = bh;
		crop.px.resize((size_t)bw * bh * 4);
		int x0 = (tw - bw) / 2, y0 = (th - bh) / 2;
		for (int y = 0; y < bh; y++)
			memcpy(&crop.px[(size_t)y * bw * 4], &big.px[((size_t)(y + y0) * tw + x0) * 4], (size_t)bw * 4);
		return write_bin(out, crop);
	}

	return false;
}

int art_cache_build_fit(const std::string& src, const ArtVariant* vs, int n, const char* lv_prefix) {
	if (g_root.empty() || src.empty()) return 0;
	std::vector<ArtVariant> todo;
	int ready = 0;
	for (int i = 0; i < n; i++) {
		if (fresh_for(src, vs[i])) ready++;
		else todo.push_back(vs[i]);
	}
	if (todo.empty()) return ready;
	Decoded d;
	if (!d.load(std::string(lv_prefix ? lv_prefix : "") + src)) return ready;
	for (ArtVariant v : todo) {
		int tw, th;
		fit_size(d.view.w, d.view.h, v, &tw, &th);
		// (The same size: a 1:1 "resize" is a straight copy, area weights of 1.)
		if (!write_bin(cache_file(src, v), resize(d.view, tw, th))) continue;
		ready++;
		int slot = indexed_slot(v);
		if (g_index.on && slot >= 0) {  // the index has it now too
			std::vector<uint32_t>& k = g_index.cached[slot];
			uint32_t key = source_key(src);
			k.insert(std::upper_bound(k.begin(), k.end(), key), key);
		}
	}
	return ready;
}

std::string art_flat_panorama(const std::vector<std::string>& layers, int scale, uint32_t background,
                              const char* lv_prefix) {
	if (g_root.empty() || layers.empty() || scale < 1) return "";
	// The name: every layer's path, size and time, and the scale.
	uint32_t key = (uint32_t)scale;
	for (const std::string& l : layers) {
		uint32_t k = source_key(l);  // the same on a computer and the board
		key = rm_crc32(key, &k, sizeof(k));
	}
	char name[24];
	snprintf(name, sizeof(name), "%08x.bin", (unsigned)key);
	std::string out = g_root + "/pano/" + name;
	if (fresh(out)) return out;

	// Composite at the layers' own size: background, then far .. near.
	int w = 0, h = 0;
	std::vector<uint8_t> rgb;
	for (const std::string& l : layers) {
		Rgba img;
		if (!decode_rgba(std::string(lv_prefix ? lv_prefix : "") + l, &img)) return "";
		if (rgb.empty()) {
			w = img.w;
			h = img.h;
			rgb.resize((size_t)w * h * 3);
			for (size_t i = 0; i < (size_t)w * h; i++) {
				rgb[i * 3] = (uint8_t)(background >> 16);
				rgb[i * 3 + 1] = (uint8_t)(background >> 8);
				rgb[i * 3 + 2] = (uint8_t)background;
			}
		}
		if (img.w != w || img.h != h) return "";  // the layers must line up
		for (size_t i = 0; i < (size_t)w * h; i++) {
			const uint8_t* s = &img.px[i * 4];
			uint32_t a = s[3];
			for (int c = 0; c < 3; c++) rgb[i * 3 + c] = (uint8_t)((s[c] * a + rgb[i * 3 + c] * (255 - a)) / 255);
		}
	}

	// Scaled, a row at a time, straight to the file (the whole picture at 3x
	// would be 4 MB of RGB565 in memory, and more as RGBA).
	lv_image_header_t hd;
	memset(&hd, 0, sizeof(hd));
	hd.magic = LV_IMAGE_HEADER_MAGIC;
	hd.cf = LV_COLOR_FORMAT_RGB565;
	hd.w = (uint32_t)(w * scale);
	hd.h = (uint32_t)(h * scale);
	hd.stride = hd.w * 2;
	mkdirs_for(out);
	std::string tmp = out + ".tmp";
	FILE* f = fopen(tmp.c_str(), "wb");
	if (!f) return "";
	bool ok = fwrite(&hd, sizeof(hd), 1, f) == 1;
	std::vector<uint16_t> row(hd.w);
	for (int y = 0; y < h && ok; y++) {
		for (int x = 0; x < w; x++) {
			const uint8_t* p = &rgb[((size_t)y * w + x) * 3];
			uint16_t c = (uint16_t)((p[0] >> 3) << 11 | (p[1] >> 2) << 5 | p[2] >> 3);
			for (int k = 0; k < scale; k++) row[(size_t)x * scale + k] = c;
		}
		for (int k = 0; k < scale && ok; k++) ok = fwrite(row.data(), 2, row.size(), f) == row.size();
	}
	ok = fclose(f) == 0 && ok;
	if (!ok) return remove(tmp.c_str()), "";
	remove(out.c_str());
	if (rename(tmp.c_str(), out.c_str()) != 0) return "";
	return out;
}

#endif  // RM_LAUNCHER_HAS_LVGL
