// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// Game host harness: any system with a core (src/machines/rm_machine.h: NES,
// Game Boy, Game Boy Color) run headless on a computer, through the same ROM
// loader and video scaler as the board.
//
//   game_host <rom (or .zip)> [options]
//     --system id           nes, gb, gbc, gba, mastersystem, gamegear, pcengine (default: the ROM's folder name)
//     --frames N            frames to run (default 600 = 10 s)
//     --input "start@120:6,right@200:90,a@260:8"
//     --set map.nes.start=Y   remap a button (src/input/rm_controls)
//                           hold buttons from frame F for D frames
//                           (a b x y l r select start up down left right; "+" joins: right+a@300:20)
//     --shot F:file.png     the 1280x720 screen after frame F (repeatable)
//     --wav file.wav        the audio
//     --record file.mp4     video of the screen at the system's frame rate, with sound (needs ffmpeg)
//     --aspect original|pixelperfect|stretch   --nocrop
//     --set key=value       a setting the core uses, by number or choice name
//                           (--set "game.gb_palette=Original green")
//     --save file.sav       battery save path (read at start, written at end)
//     --restart-test        run 600 frames, stop the core, start the same game
//                           again in this process and run 600 more: every
//                           frame must match the first run's (exit 1 if not).
//                           Catches state a core keeps between games.
//     --state-test          save a state at frame 400, play on to 600, load it,
//                           replay 400-600 with the same input: the pictures must
//                           match (exit 1 if not)
//   Prints the machine info, frame time and audio stats.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <chrono>
#include <string>
#include <vector>

#include "input/rm_controls.h"
#include "machines/rm_machine.h"
#include "catalog/rm_systems.h"
#include "settings/rm_settings.h"
#include "miniz.h"
#include "rom/rm_rom_loader.h"
#include "video/rm_video_scale.h"

static const uint32_t RATE = 32000;

struct Hold {
  uint32_t bits;
  int from, len;
};

static const rm_machine_t *M;
static std::string sys;

// This frame's picture: size (the frame's pitch is w) and shape to scale with.
static rm_video_format_t frame_format() {
  if (M->video_format) return *M->video_format();
  rm_video_format_t f = *rm_video_system_format(sys.c_str());
  return f;
}

static uint32_t button_bits(const std::string &names) {
  uint32_t b = 0;
  size_t p = 0;
  while (p <= names.size()) {
    size_t q = names.find('+', p);
    std::string n = names.substr(p, q == std::string::npos ? std::string::npos : q - p);
    if (n == "a") b |= RM_BTN_A;
    else if (n == "b") b |= RM_BTN_B;
    else if (n == "select") b |= RM_BTN_SELECT;
    else if (n == "x") b |= RM_BTN_X;
    else if (n == "y") b |= RM_BTN_Y;
    else if (n == "l") b |= RM_BTN_L;
    else if (n == "r") b |= RM_BTN_R;
    else if (n == "start") b |= RM_BTN_START;
    else if (n == "up") b |= RM_BTN_UP;
    else if (n == "down") b |= RM_BTN_DOWN;
    else if (n == "left") b |= RM_BTN_LEFT;
    else if (n == "right") b |= RM_BTN_RIGHT;
    else fprintf(stderr, "unknown button \"%s\"\n", n.c_str());
    if (q == std::string::npos) break;
    p = q + 1;
  }
  return b;
}

static std::vector<Hold> parse_input(const std::string &s) {
  std::vector<Hold> v;
  size_t p = 0;
  while (p < s.size()) {
    size_t c = s.find(',', p);
    std::string item = s.substr(p, c == std::string::npos ? std::string::npos : c - p);
    size_t at = item.find('@'), colon = item.find(':');
    if (at != std::string::npos) {
      Hold h{button_bits(item.substr(0, at)), atoi(item.c_str() + at + 1),
             colon == std::string::npos ? 1 : atoi(item.c_str() + colon + 1)};
      v.push_back(h);
    }
    if (c == std::string::npos) break;
    p = c + 1;
  }
  return v;
}

static void to_rgb(const std::vector<uint16_t> &screen, std::vector<uint8_t> &rgb) {
  rgb.resize(screen.size() * 3);
  for (size_t i = 0; i < screen.size(); i++) {
    uint16_t p = screen[i];
    int r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
    rgb[i * 3] = (uint8_t)((r << 3) | (r >> 2));
    rgb[i * 3 + 1] = (uint8_t)((g << 2) | (g >> 4));
    rgb[i * 3 + 2] = (uint8_t)((b << 3) | (b >> 2));
  }
}

static void write_png(const std::string &file, const std::vector<uint16_t> &screen) {
  std::vector<uint8_t> rgb;
  to_rgb(screen, rgb);
  size_t len = 0;
  void *png = tdefl_write_image_to_png_file_in_memory_ex(rgb.data(), RM_SCREEN_W, RM_SCREEN_H, 3, &len, 6, MZ_FALSE);
  if (FILE *f = fopen(file.c_str(), "wb")) {
    fwrite(png, 1, len, f);
    fclose(f);
  }
  mz_free(png);
  printf("shot: %s\n", file.c_str());
}

static void write_wav(const std::string &file, const std::vector<int16_t> &s) {
  FILE *f = fopen(file.c_str(), "wb");
  if (!f) return;
  uint32_t data = (uint32_t)(s.size() * 2), riff = 36 + data, rate = RATE, byte_rate = RATE * 2;
  uint16_t fmt = 1, ch = 1, align = 2, bits = 16;
  uint32_t fmt_len = 16;
  fwrite("RIFF", 1, 4, f);
  fwrite(&riff, 4, 1, f);
  fwrite("WAVEfmt ", 1, 8, f);
  fwrite(&fmt_len, 4, 1, f);
  fwrite(&fmt, 2, 1, f);
  fwrite(&ch, 2, 1, f);
  fwrite(&rate, 4, 1, f);
  fwrite(&byte_rate, 4, 1, f);
  fwrite(&align, 2, 1, f);
  fwrite(&bits, 2, 1, f);
  fwrite("data", 1, 4, f);
  fwrite(&data, 4, 1, f);
  fwrite(s.data(), 2, s.size(), f);
  fclose(f);
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <rom> [--system id] [--frames N] [--input ...] [--shot F:file.png] [--wav f] [--record f.mp4] "
                    "[--aspect original|pixelperfect|stretch] [--nocrop] [--save f.sav]\n", argv[0]);
    return 2;
  }
  int frames = 600;
  std::vector<Hold> input;
  std::vector<std::pair<int, std::string>> shots;
  std::string wav, record, save;
  rm_aspect_mode_t aspect = RM_ASPECT_ORIGINAL;
  bool crop = true, state_test = false, restart_test = false;
  for (int i = 2; i < argc; i++) {
    std::string a = argv[i];
    auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
    if (a == "--frames") frames = atoi(next().c_str());
    else if (a == "--input") input = parse_input(next());
    else if (a == "--shot") {
      std::string v = next();
      size_t c = v.find(':');
      if (c != std::string::npos) shots.push_back({atoi(v.c_str()), v.substr(c + 1)});
    } else if (a == "--wav") wav = next();
    else if (a == "--record") record = next();
    else if (a == "--save") save = next();
    else if (a == "--system") sys = next();
    else if (a == "--set") {
      std::string kv = next();
      size_t eq = kv.find('=');
      std::string key = kv.substr(0, eq), val = eq == std::string::npos ? "" : kv.substr(eq + 1);
      const rm_setting_def_t *d = rm_settings_def(key.c_str());
      int v = atoi(val.c_str());
      if (d && d->type == RM_SET_CHOICE)
        for (int k = 0; d->choices[k]; k++)
          if (val == d->choices[k]) v = k;
      if (key.compare(0, 4, "map.") == 0) {  // a button remap: map.<system>.<button>=<controller button>
        if (!rm_settings_set_text(key.c_str(), val.c_str())) fprintf(stderr, "--set %s: bad remap\n", kv.c_str());
      } else if (!d) {
        fprintf(stderr, "--set %s: unknown setting\n", kv.c_str());
      } else {
        rm_settings_set(key.c_str(), v);  // returns whether it changed: setting the default is no error
      }
    }
    else if (a == "--nocrop") crop = false;
    else if (a == "--state-test") state_test = true;
    else if (a == "--restart-test") restart_test = true;
    else if (a == "--aspect") {
      std::string m = next();
      aspect = m == "pixelperfect" ? RM_ASPECT_PIXEL_PERFECT : m == "stretch" ? RM_ASPECT_STRETCH : RM_ASPECT_ORIGINAL;
    }
  }

  if (sys.empty()) {  // .../roms/<system>/<rom>
    std::string p = argv[1];
    size_t e = p.rfind('/');
    size_t s = e == std::string::npos || e == 0 ? std::string::npos : p.rfind('/', e - 1);
    if (e != std::string::npos) sys = p.substr(s == std::string::npos ? 0 : s + 1, e - (s == std::string::npos ? 0 : s + 1));
  }
  M = rm_machine_for(sys.c_str());
  if (!M) {
    fprintf(stderr, "no core for system \"%s\" (use --system nes|gb|gbc|gba|mastersystem|gamegear|pcengine|megadrive|snes|atari2600|zxspectrum|atarist|amiga|arcade)\n", sys.c_str());
    return 2;
  }
  rm_rom_t rom = {};
  char err[128];
  if (M->start_file) {  // arcade: the machine reads its ROM set itself
    if (!M->start_file(argv[1], RATE, save.empty() ? nullptr : save.c_str(), err, sizeof(err))) {
      fprintf(stderr, "%s: %s\n", argv[1], err);
      return 1;
    }
    const char *b = strrchr(argv[1], '/');
    snprintf(rom.name, sizeof(rom.name), "%s", b ? b + 1 : argv[1]);
  } else {
    rm_rom_status_t st = rm_rom_load(argv[1], rm_system_by_id(sys.c_str()), 8 * 1024 * 1024, &rom);
    if (st != RM_ROM_OK) {
      fprintf(stderr, "%s: %s\n", argv[1], rm_rom_status_str(st));
      return 1;
    }
  }
  if (!M->start_file && !M->start(rom.data, rom.size, RATE, save.empty() ? nullptr : save.c_str(), err, sizeof(err))) {
    fprintf(stderr, "%s: %s\n", rom.name, err);
    return 1;
  }
  M->configure(sys.c_str());
  printf("%s [%s]: %zu KB, CRC %08X, %s%s\n", rom.name, sys.c_str(), rom.size / 1024, (unsigned)rom.crc32, M->info(),
         M->has_battery() ? ", battery save" : "");

  if (restart_test) {
    auto pad_at = [&](int f) {
      uint32_t pad = 0;
      for (const Hold &h : input)
        if (f >= h.from && f < h.from + h.len) pad |= h.bits;
      return pad;
    };
    static int16_t ab[RM_MACHINE_AUDIO_MAX];
    auto run = [&](std::vector<uint32_t> *crcs) {
      for (int f = 0; f < 600; f++) {
        M->set_buttons(rm_controls_apply(sys.c_str(), pad_at(f)));
        M->run_frame();
        M->audio(ab, RM_MACHINE_AUDIO_MAX);
        rm_video_format_t ff = frame_format();
        crcs->push_back(rm_crc32(0, M->frame(), (size_t)ff.w * ff.h * 2));
      }
    };
    std::vector<uint32_t> a1, a2;
    run(&a1);
    M->stop();
    // The same start as above, from the top.
    rm_rom_t rom2 = {};
    bool ok;
    if (M->start_file) {
      ok = M->start_file(argv[1], RATE, save.empty() ? nullptr : save.c_str(), err, sizeof(err));
    } else {
      ok = rm_rom_load(argv[1], rm_system_by_id(sys.c_str()), 8 * 1024 * 1024, &rom2) == RM_ROM_OK &&
           M->start(rom2.data, rom2.size, RATE, save.empty() ? nullptr : save.c_str(), err, sizeof(err));
    }
    if (!ok) {
      fprintf(stderr, "restart failed: %s\n", err);
      return 1;
    }
    M->configure(sys.c_str());
    run(&a2);
    int same = 0, firstdiff = -1;
    for (size_t i = 0; i < a1.size(); i++) {
      if (a1[i] == a2[i]) same++;
      else if (firstdiff < 0) firstdiff = (int)i;
    }
    printf("restart test: %d/600 frames match the first run%s", same, firstdiff >= 0 ? "" : "\n");
    if (firstdiff >= 0) printf(", first difference at frame %d\n", firstdiff);
    M->stop();
    rm_rom_free(&rom2);
    return firstdiff >= 0 ? 1 : 0;
  }
  if (state_test) {
    auto pad_at = [&](int f) {
      uint32_t pad = 0;
      for (const Hold &h : input)
        if (f >= h.from && f < h.from + h.len) pad |= h.bits;
      return pad;
    };
    auto frame_crc = []() {
      rm_video_format_t f = frame_format();
      return rm_crc32(0, M->frame(), (size_t)f.w * f.h * 2);
    };
    static int16_t ab[RM_MACHINE_AUDIO_MAX];
    std::string state = std::string(getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp") + "/game_state_test.state";
    for (int f = 0; f < 400; f++) {
      M->set_buttons(rm_controls_apply(sys.c_str(), pad_at(f)));
      M->run_frame();
      M->audio(ab, RM_MACHINE_AUDIO_MAX);
    }
    bool saved = M->state_save(state.c_str());
    std::vector<uint32_t> first;
    std::vector<uint16_t> last_a;
    for (int f = 400; f < 600; f++) {
      M->set_buttons(rm_controls_apply(sys.c_str(), pad_at(f)));
      M->run_frame();
      M->audio(ab, RM_MACHINE_AUDIO_MAX);
      first.push_back(frame_crc());
    }
    rm_video_format_t fa = frame_format();
    last_a.assign(M->frame(), M->frame() + fa.w * fa.h);
    bool loaded = M->state_load(state.c_str());
    int same = 0, firstdiff = -1;
    for (int f = 400; f < 600; f++) {
      M->set_buttons(rm_controls_apply(sys.c_str(), pad_at(f)));
      M->run_frame();
      M->audio(ab, RM_MACHINE_AUDIO_MAX);
      if (frame_crc() == first[f - 400]) same++;
      else if (firstdiff < 0) firstdiff = f;
    }
    struct stat st;
    long size = stat(state.c_str(), &st) == 0 ? (long)st.st_size : -1;
    int diff_px = 0;
    rm_video_format_t fb = frame_format();
    const uint16_t* now = M->frame();  // once: some systems make the picture in it
    for (int i = 0; i < fb.w * fb.h && i < (int)last_a.size(); i++) diff_px += last_a[i] != now[i];
    if (!shots.empty()) {  // --shot F:prefix -> prefix_uninterrupted.png / prefix_after_load.png
      rm_video_rect_t r1;
      rm_video_fit(&fb, aspect, crop, RM_SCREEN_W, RM_SCREEN_H, &r1);
      std::vector<uint16_t> sc((size_t)RM_SCREEN_W * RM_SCREEN_H, 0);
      rm_video_blit_rgb565(last_a.data(), fb.w, sc.data(), RM_SCREEN_W, &r1);
      write_png(shots[0].second + "_uninterrupted.png", sc);
      rm_video_blit_rgb565(M->frame(), fb.w, sc.data(), RM_SCREEN_W, &r1);
      write_png(shots[0].second + "_after_load.png", sc);
    }
    printf("state test: saved %s (%ld bytes), loaded %s, replay matched %d/200 frames, last frame %d px differ%s\n",
           saved ? "ok" : "FAILED", size, loaded ? "ok" : "FAILED", same, diff_px, firstdiff >= 0 ? "" : " -- PASS");
    if (firstdiff >= 0) printf("  first different frame: %d\n", firstdiff);
    remove(state.c_str());
    M->stop();
    rm_rom_free(&rom);
    return saved && loaded && firstdiff < 0 ? 0 : 1;
  }

  rm_video_rect_t rect;
  rm_video_format_t fmt = frame_format();
  rm_video_fit(&fmt, aspect, crop, RM_SCREEN_W, RM_SCREEN_H, &rect);
  std::vector<uint16_t> screen((size_t)RM_SCREEN_W * RM_SCREEN_H, 0);
  std::vector<int16_t> audio;
  static int16_t buf[RM_MACHINE_AUDIO_MAX];

  FILE *video = nullptr;
  std::string vtmp = record + ".video.mp4", atmp = record + ".audio.wav";
  if (!record.empty()) {
    char fps[16];
    snprintf(fps, sizeof(fps), "%.4f", M->fps);
    std::string cmd = std::string("ffmpeg -v error -y -f rawvideo -pix_fmt rgb24 -s 1280x720 -r ") + fps + " -i - "
                      "-c:v libx264 -preset slow -crf 18 -pix_fmt yuv420p '" + vtmp + "'";
    video = popen(cmd.c_str(), "w");
  }

  double emu_ms = 0, worst = 0;
  std::vector<uint8_t> rgb;
  for (int f = 0; f < frames; f++) {
    uint32_t pad = 0;
    for (const Hold &h : input)
      if (f >= h.from && f < h.from + h.len) pad |= h.bits;
    M->set_buttons(rm_controls_apply(sys.c_str(), pad));
    auto t0 = std::chrono::steady_clock::now();
    M->run_frame();
    uint32_t n = M->audio(buf, RM_MACHINE_AUDIO_MAX);
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    emu_ms += ms;
    if (ms > worst) worst = ms;
    audio.insert(audio.end(), buf, buf + n);
    bool need_screen = video;
    for (auto &s : shots) need_screen |= s.first == f;
    rm_video_format_t now = frame_format();
    if (memcmp(&now, &fmt, sizeof(fmt))) {  // the game changed video mode: refit
      fmt = now;
      rm_video_fit(&fmt, aspect, crop, RM_SCREEN_W, RM_SCREEN_H, &rect);
      std::fill(screen.begin(), screen.end(), 0);
      printf("frame %d: picture now %ux%u\n", f, fmt.w, fmt.h);
    }
    if (need_screen) {
      rm_video_blit_rgb565(M->frame(), fmt.w, screen.data(), RM_SCREEN_W, &rect);
      for (auto &s : shots)
        if (s.first == f) write_png(s.second, screen);
      if (video) {
        to_rgb(screen, rgb);
        fwrite(rgb.data(), 1, rgb.size(), video);
      }
    }
  }
  printf("%d frames: %.3f ms/frame average, %.3f worst (on this computer; a frame lasts %.2f ms)\n", frames,
         emu_ms / frames, worst, 1000.0 / M->fps);
  int peak = 0;
  for (int16_t s : audio) peak = abs(s) > peak ? abs(s) : peak;
  printf("audio: %zu samples (%.2f s at %u Hz), peak %d\n", audio.size(), audio.size() / (double)RATE, RATE, peak);
  if (!wav.empty()) write_wav(wav, audio);
  if (video) {
    pclose(video);
    write_wav(atmp, audio);
    std::string mux = "ffmpeg -v error -y -i '" + vtmp + "' -i '" + atmp + "' -c:v copy -c:a aac -b:a 128k -shortest '" +
                      record + "' && rm -f '" + vtmp + "' '" + atmp + "'";
    if (system(mux.c_str()) == 0) printf("recorded: %s\n", record.c_str());
  }
  if (M->has_battery()) printf("save: %s\n", M->save() ? "written" : "unchanged");
  M->stop();
  rm_rom_free(&rom);
  return 0;
}
