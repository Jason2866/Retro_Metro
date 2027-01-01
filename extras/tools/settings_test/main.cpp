// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// src/settings checks: defaults, stepping, the tolerant file reader, save and
// load, per-system overrides ("game.aspect@nes"), and controller remaps
// (src/input/rm_controls, "map.snes.b").
//   ./build.sh && ./settings_test

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "input/rm_controls.h"
#include "input/usb_gamepad_decode.h"
#include "machines/rm_machine.h"
#include "settings/rm_settings.h"

static int g_fail, g_pass;
#define CHECK(c)                                                       \
  do {                                                                 \
    if (c) g_pass++;                                                   \
    else {                                                             \
      g_fail++;                                                        \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);              \
    }                                                                  \
  } while (0)

static std::string g_dir;

static std::string write(const char *name, const char *text) {
  std::string p = g_dir + "/" + name;
  FILE *f = fopen(p.c_str(), "w");
  fputs(text, f);
  fclose(f);
  return p;
}

static std::string read(const std::string &p) {
  std::string s;
  FILE *f = fopen(p.c_str(), "r");
  char b[512];
  size_t n;
  while (f && (n = fread(b, 1, sizeof(b), f)) > 0) s.append(b, n);
  if (f) fclose(f);
  return s;
}

int main() {
  const char *tmp = getenv("TMPDIR");
  std::string t = std::string(tmp && *tmp ? tmp : "/tmp") + "/settings_test_XXXXXX";
  std::vector<char> tm(t.begin(), t.end());
  tm.push_back(0);
  g_dir = mkdtemp(tm.data());

  // Defaults (decided: Original, sharp pixels, overscan cropped).
  rm_settings_reset();
  CHECK(rm_settings_get("game.aspect") == 0);
  CHECK(rm_settings_get("game.overscan") == 1);
  CHECK(rm_settings_get("game.gb_palette") == 0);
  CHECK(rm_settings_overridable("game.gb_palette"));
  CHECK(rm_settings_get("sound.volume") == 70);

  // A hand-edited, slightly broken file.
  std::string p = write("in.json",
                        "{ \"sound.volume\": 250, \"game.aspect\": \"stretch\", \"ui.hints\": false,\n"
                        "  \"bogus.key\": 7, \"input.layout\": \"Never\", \"system.brightness\": 40, "
                        "\"net.wifi\": 1, \"game.aspect@nes\": \"pixel perfect\", \"game.overscan@gba\": false,\n"
                        "  \"game.aspect@gb\": \"Wobbly\", \"sound.volume@nes\": 5, \"game.overscan@\": false ");
  CHECK(rm_settings_load(p.c_str()));
  CHECK(rm_settings_get("sound.volume") == 100);     // clamped
  CHECK(rm_settings_get("game.aspect") == 2);        // by text, any case
  CHECK(rm_settings_get("ui.hints") == 0);
  CHECK(rm_settings_get("input.layout") == 0);       // bad choice: default kept
  CHECK(rm_settings_get("system.brightness") == 40);
  CHECK(rm_settings_get("net.wifi") == 1);
  CHECK(rm_settings_override("game.aspect", "nes") == 1);
  CHECK(rm_settings_override("game.overscan", "gba") == 0);
  CHECK(rm_settings_override("game.aspect", "gb") == -1);       // bad value: no override
  CHECK(rm_settings_override("sound.volume", "nes") == -1);     // not overridable
  CHECK(rm_settings_get_for("game.aspect", "nes") == 1);        // override
  CHECK(rm_settings_get_for("game.aspect", "snes") == 2);       // falls back to global
  CHECK(rm_settings_get_for("game.aspect", nullptr) == 2);

  // Stepping an override: Default -> Original -> Pixel perfect -> Stretch -> Default.
  rm_settings_reset();
  CHECK(rm_settings_step_override("game.aspect", "nes", 1, true) == 0);
  CHECK(rm_settings_step_override("game.aspect", "nes", 1, true) == 1);
  CHECK(rm_settings_step_override("game.aspect", "nes", 1, true) == 2);
  CHECK(rm_settings_step_override("game.aspect", "nes", 1, true) == -1);  // wrapped to Default
  CHECK(rm_settings_step_override("game.aspect", "nes", -1, false) == -1); // no wrap: stays
  CHECK(rm_settings_step_override("game.overscan", "gb", -1, true) == 1); // Default <- On (wrap)
  CHECK(rm_settings_step_override("game.overscan", "nes", 1, true) == 0); // Default -> Off
  CHECK(!rm_settings_set_override("sound.volume", "nes", 3));
  CHECK(!rm_settings_set_override("game.aspect", "nes", 9));             // out of range
  CHECK(rm_settings_set_override("game.aspect", "nes", 1));
  CHECK(!rm_settings_set_override("game.aspect", "nes", 1));             // unchanged
  CHECK(rm_settings_set_override("game.aspect", "nes", -1));             // cleared
  CHECK(rm_settings_override("game.aspect", "nes") == -1);

  // Save and load round trip, overrides included, in a new folder.
  rm_settings_reset();
  std::string out = g_dir + "/sub/settings.json";
  CHECK(!rm_settings_load(out.c_str()));  // missing: defaults
  rm_settings_set("game.aspect", 1);
  rm_settings_set_override("game.aspect", "gba", 0);
  rm_settings_set_override("game.aspect", "megadrive", 2);
  rm_settings_set_override("game.overscan", "nes", 0);
  rm_settings_set_override("game.gb_palette", "gb", 1);  // Original green
  CHECK(rm_settings_save());
  std::string file = read(out);
  CHECK(file.find("\"game.aspect@gba\": \"Original\"") != std::string::npos);
  CHECK(file.find("\"game.overscan@nes\": false") != std::string::npos);
  CHECK(file.find("\"game.gb_palette@gb\": \"Original green\"") != std::string::npos);
  CHECK(file.find(",\n}") == std::string::npos);  // valid JSON: no trailing comma
  rm_settings_reset();
  CHECK(rm_settings_override("game.aspect", "gba") == -1);
  CHECK(rm_settings_load(out.c_str()));
  CHECK(rm_settings_get("game.aspect") == 1);
  CHECK(rm_settings_get_for("game.aspect", "gba") == 0);
  CHECK(rm_settings_get_for("game.aspect", "megadrive") == 2);
  CHECK(rm_settings_get_for("game.overscan", "nes") == 0);
  CHECK(rm_settings_get_for("game.overscan", "snes") == 1);
  CHECK(rm_settings_get_for("game.gb_palette", "gb") == 1);
  CHECK(rm_settings_get_for("game.gb_palette", "gbc") == 0);  // default: Game Boy Color
  // Reset clears overrides too.
  rm_settings_reset();
  CHECK(rm_settings_override("game.aspect", "megadrive") == -1);

  // ---- The board's own settings, kept elsewhere ----
  static std::string store;
  static int writes;
  writes = 0;
  auto store_read = []() -> char * { return store.empty() ? nullptr : strdup(store.c_str()); };
  auto store_write = [](const char *text) { store = text; writes++; return true; };
  rm_settings_reset();
  rm_settings_set("sound.volume", 35);
  rm_settings_set("game.aspect", 1);
  CHECK(rm_settings_save());  // as an older firmware: all in the file
  rm_settings_set_store(store_read, store_write);
  CHECK(rm_settings_load(out.c_str()));  // the first start: taken over
  CHECK(rm_settings_get("sound.volume") == 35 && writes == 1);
  CHECK(store.find("\"sound.volume\": 35") != std::string::npos);
  CHECK(store.find("game.aspect") == std::string::npos);
  CHECK(rm_settings_save() && writes == 1);  // nothing new
  CHECK(read(out).find("sound.volume") == std::string::npos);
  CHECK(read(out).find("\"game.aspect\": \"Pixel perfect\"") != std::string::npos);
  CHECK(read(out).find(",\n}") == std::string::npos && store.find(",\n}") == std::string::npos);
  rm_settings_set("sound.volume", 50);
  CHECK(rm_settings_save() && writes == 2);
  {  // another card, with values of its own
    FILE *f = fopen(out.c_str(), "w");
    fputs("{\"sound.volume\": 5, \"net.web\": true, \"ui.hints\": false}", f);
    fclose(f);
  }
  CHECK(rm_settings_load(out.c_str()));
  CHECK(rm_settings_get("sound.volume") == 50 && !rm_settings_get("net.web") && !rm_settings_get("ui.hints"));
  CHECK(rm_settings_get("game.aspect") == 0 && writes == 2);
  remove(out.c_str());
  CHECK(!rm_settings_load(out.c_str()) && rm_settings_get("sound.volume") == 50);  // no file at all
  rm_settings_set_store(nullptr, [](const char *) { return false; });  // it doesn't work: the file has them
  CHECK(rm_settings_save() && read(out).find("\"sound.volume\": 50") != std::string::npos);
  rm_settings_set_store(nullptr, nullptr);

  // ---- Controller remaps ----
  rm_settings_reset();
  // Each table: every control's bit is a single
  // RM_BTN bit, distinct within its system, and its default isn't empty.
  for (size_t li = 0; li < rm_controls_layout_count(); li++) {
    const rm_control_layout_t *l = rm_controls_layout(li);
    CHECK(rm_controls_for(l->system) == l);
    uint32_t seen = 0;
    for (size_t i = 0; i < l->count; i++) {
      uint32_t b = l->controls[i].bit;
      CHECK(b && !(b & (b - 1)) && !(seen & b) && b != RM_BTN_MENU);
      CHECK(l->controls[i].def != 0);
      seen |= b;
    }
  }
  CHECK(rm_controls_for("gba") == nullptr);
  CHECK(rm_controls_apply("gba", RM_BTN_A | RM_BTN_X) == (RM_BTN_A | RM_BTN_X));  // no table: unchanged
  // Defaults: the NES passes its buttons through, drops the ones it lacks.
  CHECK(rm_controls_apply("nes", RM_BTN_A | RM_BTN_UP | RM_BTN_X | RM_BTN_L) == (RM_BTN_A | RM_BTN_UP));
  // Genesis: Y/L press A (bit Y), A/R press C (bit A); Select does nothing.
  CHECK(rm_controls_apply("megadrive", RM_BTN_L) == RM_BTN_Y);
  CHECK(rm_controls_apply("megadrive", RM_BTN_R | RM_BTN_B) == (RM_BTN_A | RM_BTN_B));
  CHECK(rm_controls_apply("megadrive", RM_BTN_SELECT) == 0);
  CHECK(rm_controls_apply("atari2600", RM_BTN_B) == RM_BTN_A);  // either face button fires
  char f[64];
  rm_controls_format("megadrive", 4, f, sizeof f);
  CHECK(!strcmp(f, "Default (Y, L)"));
  // Remap SNES B to Y and Y to B (a common swap); A to nothing.
  CHECK(rm_controls_set("snes", 5, RM_BTN_Y));
  CHECK(!rm_controls_set("snes", 5, RM_BTN_Y));                // unchanged
  CHECK(!rm_controls_set("snes", 5, RM_BTN_Y | RM_BTN_B));     // one button only
  CHECK(rm_controls_set("snes", 7, RM_BTN_B));
  CHECK(rm_controls_set("snes", 4, 0));
  CHECK(rm_controls_apply("snes", RM_BTN_Y) == RM_BTN_B);
  CHECK(rm_controls_apply("snes", RM_BTN_B) == RM_BTN_Y);
  CHECK(rm_controls_apply("snes", RM_BTN_A) == 0);
  CHECK(rm_controls_apply("nes", RM_BTN_B) == RM_BTN_B);       // other systems untouched
  rm_controls_format("snes", 5, f, sizeof f);
  CHECK(!strcmp(f, "Y"));
  rm_controls_format("snes", 4, f, sizeof f);
  CHECK(!strcmp(f, "None"));
  CHECK(!rm_controls_is_default("snes", 4) && rm_controls_is_default("snes", 6));
  // Stepping: Default -> Up -> Down ... -> Select -> None -> Default.
  rm_controls_step("nes", 4, 1);
  CHECK(!rm_controls_is_default("nes", 4) && rm_controls_source("nes", 4) == RM_BTN_UP);
  rm_controls_step("nes", 4, -1);
  CHECK(rm_controls_is_default("nes", 4) && rm_controls_source("nes", 4) == RM_BTN_A);
  rm_controls_step("nes", 4, -1);
  CHECK(!rm_controls_is_default("nes", 4) && rm_controls_source("nes", 4) == 0);
  rm_controls_step("nes", 4, -1);
  CHECK(rm_controls_source("nes", 4) == RM_BTN_SELECT);
  CHECK(rm_controls_reset("nes"));
  CHECK(rm_controls_is_default("nes", 4) && !rm_controls_reset("nes"));
  // Saved and loaded with the other settings; junk entries ignored.
  CHECK(rm_settings_save());
  file = read(out);
  CHECK(file.find("\"map.snes.b\": \"Y\"") != std::string::npos);
  CHECK(file.find("\"map.snes.a\": \"None\"") != std::string::npos);
  CHECK(file.find(",\n}") == std::string::npos);
  rm_settings_reset();
  CHECK(rm_controls_apply("snes", RM_BTN_Y) == RM_BTN_Y);
  CHECK(rm_settings_load(out.c_str()));
  CHECK(rm_controls_apply("snes", RM_BTN_Y) == RM_BTN_B);
  CHECK(rm_controls_apply("snes", RM_BTN_A) == 0);
  p = write("junk.json", "{ \"map.snes.b\": \"Turbo\", \"map.nes.a\": \"x\", \"map.\": \"A\", \"map.snes.zz\": \"A\" }");
  CHECK(rm_settings_load(p.c_str()));
  CHECK(rm_controls_is_default("snes", 5) == false);            // kept as text...
  CHECK(rm_controls_source("snes", 5) == RM_BTN_B);              // ...but not a button: default used
  CHECK(rm_controls_apply("nes", RM_BTN_X) == RM_BTN_A);         // names in any case
  rm_settings_reset();
  // USB positions -> buttons, by layout.
  CHECK(rm_controls_from_pad(USB_PAD_EAST | USB_PAD_SOUTH, 0) == (RM_BTN_A | RM_BTN_B));
  CHECK(rm_controls_from_pad(USB_PAD_SOUTH, 0) == RM_BTN_B);
  CHECK(rm_controls_from_pad(USB_PAD_SOUTH, 1) == RM_BTN_A);
  CHECK(rm_controls_from_pad(USB_PAD_WEST, 0) == RM_BTN_Y && rm_controls_from_pad(USB_PAD_WEST, 1) == RM_BTN_X);
  CHECK(rm_controls_from_pad(USB_PAD_L2 | USB_PAD_HOME, 0) == (RM_BTN_L | RM_BTN_MENU));

  std::string rm = "rm -rf '" + g_dir + "'";
  if (system(rm.c_str())) printf("(could not remove %s)\n", g_dir.c_str());
  printf("%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
