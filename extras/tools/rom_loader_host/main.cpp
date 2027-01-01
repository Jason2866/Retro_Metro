// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Host harness for src/rom/rm_rom_loader: the board's ROM/zip loader,
// compiled natively against the vendored miniz (the board uses the copy in
// the P4's mask ROM instead).
//
//   rom_loader_host --test                 build zips with /usr/bin/zip in a temp
//                                          dir and check every case; exit 1 on failure
//   rom_loader_host <file> [system]        load one file, print size/CRC/time
//   rom_loader_host --card <root>          load every game the catalog finds
//                                          on a card (read-only) and report

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "catalog/rm_catalog.h"
#include "miniz.h"
#include "rom/rm_rom_loader.h"

static int g_fail, g_pass;

#define CHECK(cond)                                          \
  do {                                                       \
    if (cond) g_pass++;                                      \
    else {                                                   \
      g_fail++;                                              \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

#define CHECK_STATUS(got, want)                                                       \
  do {                                                                                \
    rm_rom_status_t g_ = (got), w_ = (want);                                          \
    if (g_ == w_) g_pass++;                                                           \
    else {                                                                            \
      g_fail++;                                                                       \
      printf("FAIL %s:%d: %s\n  got:  %s\n  want: %s\n", __FILE__, __LINE__, #got,    \
             rm_rom_status_str(g_), rm_rom_status_str(w_));                           \
    }                                                                                 \
  } while (0)

static std::string g_dir;

static std::string at(const std::string &name) { return g_dir + "/" + name; }

static void write_file(const std::string &name, const std::vector<uint8_t> &data) {
  std::string p = at(name);
  for (size_t i = g_dir.size() + 1; (i = p.find('/', i)) != std::string::npos; i++) mkdir(p.substr(0, i).c_str(), 0755);
  FILE *f = fopen(p.c_str(), "wb");
  if (!f) {
    perror(p.c_str());
    exit(2);
  }
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}

static void sh(const std::string &cmd) {
  std::string full = "cd '" + g_dir + "' && " + cmd + " >/dev/null 2>&1";
  if (system(full.c_str()) != 0) {
    printf("command failed: %s\n", cmd.c_str());
    exit(2);
  }
}

// ROM-like data: compressible runs mixed with noise, so deflate does real work.
static std::vector<uint8_t> make_rom(size_t n, uint32_t seed) {
  std::vector<uint8_t> v(n);
  uint32_t x = seed;
  for (size_t i = 0; i < n; i++) {
    x = x * 1664525u + 1013904223u;
    v[i] = (i / 4096) % 3 == 0 ? (uint8_t)(x >> 24) : (uint8_t)(i * 7 + (i >> 9));
  }
  return v;
}

static bool same(const rm_rom_t &r, const std::vector<uint8_t> &v) {
  return r.data && r.size == v.size() && !memcmp(r.data, v.data(), v.size());
}

static void run_cases() {
  const rm_system_info_t *gb = rm_system_by_id("gb");
  const rm_system_info_t *nes = rm_system_by_id("nes");
  rm_rom_t r;

  // CRC-32 agrees with miniz's.
  std::vector<uint8_t> big = make_rom(3 * 1024 * 1024 + 123, 1);
  CHECK(rm_crc32(0, big.data(), big.size()) == (uint32_t)mz_crc32(MZ_CRC32_INIT, big.data(), big.size()));
  CHECK(rm_crc32(0, "123456789", 9) == 0xCBF43926u);
  uint32_t c = rm_crc32(0, big.data(), 1000);
  CHECK(rm_crc32(c, big.data() + 1000, big.size() - 1000) == rm_crc32(0, big.data(), big.size()));

  // Plain file.
  write_file("plain/Game.nes", big);
  CHECK_STATUS(rm_rom_load(at("plain/Game.nes").c_str(), nes, 0, &r), RM_ROM_OK);
  CHECK(same(r, big) && !r.from_zip && !strcmp(r.name, "Game.nes"));
  CHECK(r.crc32 == rm_crc32(0, big.data(), big.size()));
  rm_rom_free(&r);
  CHECK(r.data == nullptr);
  CHECK_STATUS(rm_rom_load(at("plain/Game.nes").c_str(), nes, 1024 * 1024, &r), RM_ROM_TOO_BIG);
  CHECK(r.data == nullptr);
  write_file("plain/Empty.nes", {});
  CHECK_STATUS(rm_rom_load(at("plain/Empty.nes").c_str(), nes, 0, &r), RM_ROM_EMPTY);
  CHECK_STATUS(rm_rom_load(at("nope.nes").c_str(), nes, 0, &r), RM_ROM_OPEN_FAILED);

  // Deflated, one file, as most ROM sets are zipped.
  std::vector<uint8_t> tetris = make_rom(64 * 1024, 2);
  write_file("src/Tetris (World).gb", tetris);
  sh("cd src && zip -q -9 '../Tetris.zip' 'Tetris (World).gb'");
  CHECK_STATUS(rm_rom_load(at("Tetris.zip").c_str(), gb, 0, &r), RM_ROM_OK);
  CHECK(same(r, tetris) && r.from_zip && !strcmp(r.name, "Tetris (World).gb"));
  rm_rom_free(&r);
  CHECK_STATUS(rm_rom_load(at("Tetris.zip").c_str(), nullptr, 0, &r), RM_ROM_OK);  // no system: the only file
  rm_rom_free(&r);
  CHECK_STATUS(rm_rom_load(at("Tetris.zip").c_str(), gb, 1000, &r), RM_ROM_TOO_BIG);

  // A big one, deflated, crossing many 32 KB input chunks.
  write_file("src/Big.gb", big);
  sh("cd src && zip -q -6 ../Big.zip Big.gb");
  CHECK_STATUS(rm_rom_load(at("Big.zip").c_str(), gb, 0, &r), RM_ROM_OK);
  CHECK(same(r, big));
  printf("  3 MB deflate: %u ms\n", (unsigned)r.load_ms);
  rm_rom_free(&r);

  // Stored (no compression), with an archive comment after the directory.
  sh("cd src && zip -q -0 ../Stored.zip Big.gb && cd .. && echo 'a comment' | zip -q -z Stored.zip");
  CHECK_STATUS(rm_rom_load(at("Stored.zip").c_str(), gb, 0, &r), RM_ROM_OK);
  CHECK(same(r, big));
  rm_rom_free(&r);

  // Several files, a subfolder, macOS junk: pick the one the system runs.
  write_file("multi/readme.txt", std::vector<uint8_t>(500, 'x'));
  write_file("multi/Set/Mario (USA).gb", tetris);
  write_file("multi/__MACOSX/Set/._Mario (USA).gb", std::vector<uint8_t>(80, 1));
  write_file("multi/Set/.hidden.gb", std::vector<uint8_t>(80, 2));
  sh("cd multi && zip -q -r ../Multi.zip readme.txt __MACOSX Set");
  CHECK_STATUS(rm_rom_load(at("Multi.zip").c_str(), gb, 0, &r), RM_ROM_OK);
  CHECK(same(r, tetris) && !strcmp(r.name, "Mario (USA).gb"));
  rm_rom_free(&r);
  CHECK_STATUS(rm_rom_load(at("Multi.zip").c_str(), nes, 0, &r), RM_ROM_ZIP_NO_ROM);  // no .nes inside
  CHECK_STATUS(rm_rom_load(at("Multi.zip").c_str(), nullptr, 0, &r), RM_ROM_ZIP_NO_ROM);  // 2 real files, no hint

  // gbc takes .gb too; a single wrongly-named file is still used.
  sh("cd src && cp 'Tetris (World).gb' game.bin && zip -q ../Odd.zip game.bin");
  CHECK_STATUS(rm_rom_load(at("Odd.zip").c_str(), gb, 0, &r), RM_ROM_OK);
  CHECK(same(r, tetris));
  rm_rom_free(&r);

  // Refused cleanly.
  sh("cd src && zip -q -P secret ../Locked.zip 'Tetris (World).gb'");
  CHECK_STATUS(rm_rom_load(at("Locked.zip").c_str(), gb, 0, &r), RM_ROM_ZIP_UNSUPPORTED);
  {
    int rc = system(("cd '" + g_dir + "/src' && zip -q -Z bzip2 ../Bzip.zip Big.gb >/dev/null 2>&1").c_str());
    if (rc == 0) CHECK_STATUS(rm_rom_load(at("Bzip.zip").c_str(), gb, 0, &r), RM_ROM_ZIP_UNSUPPORTED);
    else printf("  (this zip can't write bzip2; skipped that case)\n");
    // Either way: mark Tetris.zip's entry as method 12 (bzip2) by hand.
    FILE *f = fopen(at("Tetris.zip").c_str(), "rb");
    std::vector<uint8_t> z;
    int ch;
    while ((ch = fgetc(f)) != EOF) z.push_back((uint8_t)ch);
    fclose(f);
    for (size_t i = 0; i + 46 < z.size(); i++) {
      if (z[i] == 0x50 && z[i + 1] == 0x4b && z[i + 2] == 0x01 && z[i + 3] == 0x02) {
        z[i + 10] = 12;
        z[i + 11] = 0;
        break;
      }
    }
    write_file("Method12.zip", z);
    CHECK_STATUS(rm_rom_load(at("Method12.zip").c_str(), gb, 0, &r), RM_ROM_ZIP_UNSUPPORTED);
  }
  write_file("NotAZip.zip", std::vector<uint8_t>(5000, 0x55));
  CHECK_STATUS(rm_rom_load(at("NotAZip.zip").c_str(), gb, 0, &r), RM_ROM_ZIP_CORRUPT);
  write_file("Tiny.zip", std::vector<uint8_t>(10, 0));
  CHECK_STATUS(rm_rom_load(at("Tiny.zip").c_str(), gb, 0, &r), RM_ROM_ZIP_CORRUPT);

  // Damage: flip bytes in the middle of the compressed data.
  {
    FILE *f = fopen(at("Big.zip").c_str(), "rb");
    std::vector<uint8_t> z;
    int ch;
    while ((ch = fgetc(f)) != EOF) z.push_back((uint8_t)ch);
    fclose(f);
    std::vector<uint8_t> bad = z;
    for (size_t i = bad.size() / 2; i < bad.size() / 2 + 16; i++) bad[i] ^= 0xA5;
    write_file("Damaged.zip", bad);
    rm_rom_status_t s = rm_rom_load(at("Damaged.zip").c_str(), gb, 0, &r);
    CHECK(s == RM_ROM_ZIP_CORRUPT || s == RM_ROM_CRC_MISMATCH);
    CHECK(r.data == nullptr);
    // Truncate: cut the archive in half (the directory at the end is gone).
    write_file("Half.zip", std::vector<uint8_t>(z.begin(), z.begin() + z.size() / 2));
    CHECK_STATUS(rm_rom_load(at("Half.zip").c_str(), gb, 0, &r), RM_ROM_ZIP_CORRUPT);
  }
}

// gzip (.adz): gzip's own headers, then damaged files.
static void run_gzip_cases() {
  const rm_system_info_t *amiga = rm_system_by_id("amiga");
  const std::vector<uint8_t> disk = make_rom(901120, 77);
  const uint32_t crc = rm_crc32(0, disk.data(), disk.size());
  rm_rom_t r;
  write_file("src/Disk.adf", disk);
  auto load = [&](const char *name, size_t max) {
    CHECK_STATUS(rm_rom_load(at(name).c_str(), amiga, 0, &r), RM_ROM_OK);
    return rm_rom_gunzip(&r, max);
  };
  auto good = [&](const char *name) {
    CHECK_STATUS(load(name, disk.size()), RM_ROM_OK);
    CHECK(same(r, disk) && r.crc32 == crc);
    rm_rom_free(&r);
  };
  good("src/Disk.adf");  // not gzip: stays as it is
  sh("cd src && (gzip -9 -c Disk.adf > ../Name.adz; gzip -1 -n -c < Disk.adf > ../NoName.adz)");
  good("Name.adz");
  good("NoName.adz");
  sh("zip -q -0 Adz.zip Name.adz");
  good("Adz.zip");

  std::vector<uint8_t> z;
  FILE *f = fopen(at("NoName.adz").c_str(), "rb");
  for (int c; f && (c = fgetc(f)) != EOF;) z.push_back((uint8_t)c);
  if (f) fclose(f);
  CHECK(z.size() > 18 && z[3] == 0);
  auto with = [&](uint8_t flags, const std::vector<uint8_t> &fields) {
    std::vector<uint8_t> v = z;
    v[3] = flags;
    v.insert(v.begin() + 10, fields.begin(), fields.end());
    return v;
  };
  // Extra field, name, comment and the header's CRC, all at once
  write_file("All.adz", with(0x1e, {3, 0, 1, 2, 3, 'a', 0, 'b', 'c', 0, 9, 9}));
  good("All.adz");

  auto bad = [&](const std::vector<uint8_t> &v, size_t max, rm_rom_status_t want) {
    write_file("Bad.adz", v);
    CHECK_STATUS(load("Bad.adz", max), want);
    CHECK(!r.data && !r.size);
  };
  bad(z, disk.size() - 1, RM_ROM_TOO_BIG);
  bad(with(0x04, {0xff, 0xff}), 0, RM_ROM_ZIP_CORRUPT);  // an extra field of 64 KB
  bad(with(0x20, {}), 0, RM_ROM_ZIP_CORRUPT);            // reserved flag
  for (size_t n : {2, 10, 17}) bad(std::vector<uint8_t>(z.begin(), z.begin() + n), 0, RM_ROM_ZIP_CORRUPT);
  write_file("Bad.adz", std::vector<uint8_t>(z.begin(), z.begin() + z.size() / 2));
  CHECK(load("Bad.adz", disk.size()) != RM_ROM_OK && !r.data);
  std::vector<uint8_t> v = z;
  v[v.size() - 8] ^= 1;
  bad(v, 0, RM_ROM_CRC_MISMATCH);
  v = z;
  v[v.size() - 4] ^= 1;  // the size
  bad(v, 0, RM_ROM_ZIP_CORRUPT);
  v = std::vector<uint8_t>(20, 0);
  v[0] = 0x1f, v[1] = 0x8b, v[2] = 8;
  bad(v, 0, RM_ROM_EMPTY);
  // Any damage has to end in an error or the right data, never in a crash
  uint32_t seed = 1;
  for (int i = 0; i < 60; i++) {
    v = z;
    if (i % 3 == 0) v.resize(seed % z.size());
    for (int k = 0; k < 3 && v.size() > 2; k++) {
      seed = seed * 1103515245u + 12345u;
      v[2 + (seed >> 4) % (i % 2 ? v.size() - 2 : (v.size() < 40 ? v.size() - 2 : 38))] ^= (uint8_t)(1 + seed % 255);
    }
    if (v.empty()) continue;
    write_file("Bad.adz", v);
    if (load("Bad.adz", disk.size()) == RM_ROM_OK) CHECK(v.size() < 2 || same(r, disk));
    rm_rom_free(&r);
  }
}

static int run_tests() {
  const char *tmp = getenv("TMPDIR");
  std::string t = std::string(tmp && *tmp ? tmp : "/tmp") + "/rom_loader_host_XXXXXX";
  std::vector<char> tmpl(t.begin(), t.end());
  tmpl.push_back(0);
  if (!mkdtemp(tmpl.data())) {
    perror("mkdtemp");
    return 2;
  }
  g_dir = tmpl.data();
  while (g_dir.find("//") != std::string::npos) g_dir.replace(g_dir.find("//"), 2, "/");
  printf("test dir: %s\n", g_dir.c_str());
  run_cases();
  run_gzip_cases();
  if (system(("rm -rf '" + g_dir + "'").c_str()) != 0) printf("(could not remove %s)\n", g_dir.c_str());
  printf("\n%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

static int load_one(const char *path, const char *sys_id) {
  const rm_system_info_t *sys = sys_id ? rm_system_by_id(sys_id) : nullptr;
  rm_rom_t r;
  rm_rom_status_t s = rm_rom_load(path, sys, 0, &r);
  if (s != RM_ROM_OK) {
    printf("%s: %s\n", path, rm_rom_status_str(s));
    return 1;
  }
  printf("%s: %s%s, %zu bytes, CRC %08X, %u ms\n", path, r.name, r.from_zip ? " (from zip)" : "", r.size,
         (unsigned)r.crc32, (unsigned)r.load_ms);
  rm_rom_free(&r);
  return 0;
}

static void load_tree(const rm_system_t *s, uint32_t first, uint32_t count, unsigned *ok, unsigned *bad,
                      size_t *bytes, unsigned *zips) {
  for (uint32_t i = first; i < first + count; i++) {
    const rm_entry_t *e = &s->entries[i];
    if (e->is_folder) {
      load_tree(s, e->first_child, e->child_count, ok, bad, bytes, zips);
      continue;
    }
    char path[1024];
    rm_catalog_entry_path(s, e, path, sizeof(path));
    rm_rom_t r;
    rm_rom_status_t st = rm_rom_load(path, s->info, 0, &r);
    if (st != RM_ROM_OK) {
      printf("  FAILED %s: %s\n", path, rm_rom_status_str(st));
      (*bad)++;
      continue;
    }
    if (r.from_zip) {
      printf("  %s -> %s, %zu bytes, CRC %08X\n", e->file, r.name, r.size, (unsigned)r.crc32);
      (*zips)++;
    }
    (*ok)++;
    *bytes += r.size;
    rm_rom_free(&r);
  }
}

static int load_card(const char *root) {
  size_t n = rm_catalog_scan(root, nullptr);
  if (!n) {
    printf("FAILED: %s\n", rm_catalog_error());
    return 1;
  }
  unsigned total_bad = 0;
  for (size_t i = 0; i < n; i++) {
    const rm_system_t *s = rm_catalog_system(i);
    unsigned ok = 0, bad = 0, zips = 0;
    size_t bytes = 0;
    load_tree(s, 0, s->top_count, &ok, &bad, &bytes, &zips);
    printf("%-12s %4u loaded (%u from zips), %u failed, %.1f MB\n", s->info->id, ok, zips, bad, bytes / 1048576.0);
    total_bad += bad;
  }
  return total_bad ? 1 : 0;
}

int main(int argc, char **argv) {
  if (argc >= 2 && !strcmp(argv[1], "--test")) return run_tests();
  if (argc >= 3 && !strcmp(argv[1], "--card")) return load_card(argv[2]);
  if (argc >= 2) return load_one(argv[1], argc >= 3 ? argv[2] : nullptr);
  fprintf(stderr, "usage: %s --test | --card <root> | <file> [system]\n", argv[0]);
  return 2;
}
