// Desktop simulator: renders the real include/ui.h screens into PNGs, no hardware needed.
// Built once per board size by render.sh (UI_W / UI_H / UI_NO_GRAPH / HAS_BATTERY come from -D flags).
//
//   ./sim <out_dir>   -> <out_dir>/<scenario>.png for every scenario below
#include <lvgl.h>
#include <zlib.h>
#include <string>
#include <vector>
#include "glucose.h"
#include "ui.h"

#ifndef BOARD_NAME
#define BOARD_NAME "board"
#endif

static uint32_t fake_ms = 0;
uint32_t millis() { return fake_ms; }

static const uint32_t NOW = 1764000000;   // fixed "now" so ages are repeatable
static uint32_t sim_clock() { return NOW; }

static uint16_t fb[UI_W * UI_H];

static void flush_cb(lv_display_t *disp, const lv_area_t *a, uint8_t *px) {
  const uint16_t *src = (const uint16_t *)px;
  const int w = a->x2 - a->x1 + 1;
  for (int y = a->y1; y <= a->y2; y++)
    memcpy(&fb[y * UI_W + a->x1], &src[(y - a->y1) * w], w * 2);
  lv_display_flush_ready(disp);
}

// ---------- PNG writer (RGB8, zlib) ----------
static void put32(std::vector<uint8_t> &v, uint32_t x) {
  for (int i = 3; i >= 0; i--) v.push_back((x >> (i * 8)) & 0xFF);
}
static void chunk(FILE *f, const char *type, const std::vector<uint8_t> &data) {
  std::vector<uint8_t> c;
  put32(c, data.size());
  c.insert(c.end(), type, type + 4);
  c.insert(c.end(), data.begin(), data.end());
  uLong crc = crc32(0, c.data() + 4, c.size() - 4);
  put32(c, crc);
  fwrite(c.data(), 1, c.size(), f);
}
static bool write_png(const std::string &path) {
  std::vector<uint8_t> raw;
  raw.reserve((UI_W * 3 + 1) * UI_H);
  for (int y = 0; y < UI_H; y++) {
    raw.push_back(0);   // filter: none
    for (int x = 0; x < UI_W; x++) {
      uint16_t p = fb[y * UI_W + x];
      uint8_t r = (p >> 11) & 0x1F, g = (p >> 5) & 0x3F, b = p & 0x1F;
      raw.push_back((r << 3) | (r >> 2));
      raw.push_back((g << 2) | (g >> 4));
      raw.push_back((b << 3) | (b >> 2));
    }
  }
  uLongf zlen = compressBound(raw.size());
  std::vector<uint8_t> z(zlen);
  if (compress2(z.data(), &zlen, raw.data(), raw.size(), 9) != Z_OK) return false;
  z.resize(zlen);
  FILE *f = fopen(path.c_str(), "wb");
  if (!f) return false;
  static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  fwrite(sig, 1, 8, f);
  std::vector<uint8_t> ihdr;
  put32(ihdr, UI_W);
  put32(ihdr, UI_H);
  ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});   // 8-bit, RGB
  chunk(f, "IHDR", ihdr);
  chunk(f, "IDAT", z);
  chunk(f, "IEND", {});
  fclose(f);
  return true;
}

// ---------- fake data ----------
// 24 h of 5-minute readings ending `age_min` ago at `end_value`: a gentle wave plus a ramp over
// the last hour that matches the trend, so the graph screen looks like a real day.
static void make_history(int end_value, int slope_per_5min, int age_min, Trend t) {
  glucose::clear();
  uint32_t last = NOW - age_min * 60;
  for (int i = 288; i >= 0; i--) {
    float base = end_value - slope_per_5min * (i < 12 ? i : 12);
    auto w = [](int k) { return 35 * sinf(k / 30.0f) + 15 * sinf(k / 7.0f); };
    float wave = (i >= 12) ? w(i) - w(12) : 0;   // starts at 0 where the ramp begins: no step
    int v = (int)lroundf(base + wave);
    if (v < 40) v = 40;
    if (v > 400) v = 400;
    glucose::push(last - i * READING_INTERVAL_S, v);
  }
  glucose::current_trend = t;
}

static void reset_screen() {
  ui::show_overlay(nullptr);
  ui::set_status("");
  ui::set_indicators(true, 1, true);
#ifdef HAS_BATTERY
  ui::set_battery(76, false);
#endif
  lv_screen_load(ui::scr_big);
}

static std::string out_dir;
static void snap(const char *name) {
  fake_ms += 20000;   // let timers (age text) run
  lv_tick_inc(20000);
  lv_timer_handler();
  lv_obj_invalidate(lv_screen_active());
  lv_refr_now(nullptr);
  std::string p = out_dir + "/" + name + ".png";
  printf("  %s\n", write_png(p) ? p.c_str() : ("FAILED " + p).c_str());
}

static void scenario(const char *name, int value, int slope, int age_min, Trend t, bool graph = false) {
  reset_screen();
  make_history(value, slope, age_min, t);
  ui::on_new_reading();
  if (graph) lv_screen_load(ui::scr_graph);
  snap(name);
}

int main(int argc, char **argv) {
  out_dir = argc > 1 ? argv[1] : ".";
  lv_init();
  lv_tick_set_cb(millis);
  lv_display_t *disp = lv_display_create(UI_W, UI_H);
  lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
  static uint16_t draw_buf[UI_W * UI_H];
  lv_display_set_buffers(disp, draw_buf, nullptr, sizeof draw_buf, LV_DISPLAY_RENDER_MODE_FULL);
  lv_display_set_flush_cb(disp, flush_cb);

  glucose::now_fn = sim_clock;
  ui::init();
  printf("%s (%dx%d)\n", BOARD_NAME, UI_W, UI_H);

  scenario("in_range_steady", 118, 0, 2, TREND_FLAT);
  scenario("high_rising", 246, 10, 3, TREND_SINGLE_UP);
  scenario("high_rising_fast", 312, 16, 1, TREND_DOUBLE_UP);
  scenario("low_falling", 64, -10, 4, TREND_SINGLE_DOWN);
  scenario("urgent_low_falling_fast", 48, -15, 1, TREND_DOUBLE_DOWN);
  scenario("slightly_up", 165, 5, 6, TREND_45_UP);
  scenario("slightly_down", 92, -5, 6, TREND_45_DOWN);
  scenario("stale_25min", 140, 0, 25, TREND_FLAT);

  reset_screen();
  glucose::clear();
  glucose::current_trend = TREND_UNKNOWN;
  ui::on_new_reading();
  snap("no_data");

  reset_screen();
  make_history(131, 0, 2, TREND_FLAT);
  ui::on_new_reading();
  ui::set_status("HA: HTTP -1");
  ui::set_indicators(true, 0, false);
  snap("ha_offline");

#if !UI_NO_GRAPH
  scenario("graph_in_range", 118, 0, 2, TREND_FLAT, true);
  scenario("graph_high_rising", 246, 10, 3, TREND_SINGLE_UP, true);
  scenario("graph_low_falling", 64, -10, 4, TREND_SINGLE_DOWN, true);
  ui::next_window(); ui::next_window(); ui::next_window();   // 3h -> 24h
  snap("graph_24h");
#endif

#ifdef HAS_BATTERY
  reset_screen();
  make_history(118, 0, 2, TREND_FLAT);
  ui::on_new_reading();
  ui::set_battery(9, false);
  snap("battery_low");
  ui::set_battery(64, true);
  snap("battery_charging");
#endif

  reset_screen();
  make_history(118, 0, 2, TREND_FLAT);
  ui::on_new_reading();
  ui::show_overlay("WiFi setup", "Join  Glucose-A1B2", "on your phone, then pick a network");
  snap("wifi_setup_overlay");
  ui::show_overlay("Couldn't connect", "HomeWiFi: wrong password", "try again on the setup page");
  snap("wifi_failed_overlay");
  return 0;
}
