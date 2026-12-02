// Settings screen (Waveshare P4 build): brightness for this panel, WiFi, connection status.
// Opened from the gear button on the graph screen.
//
// Brightness: the slider sets this panel only and is kept in NVS across reboots. The HA helper
// (HA_ENTITY_BRIGHTNESS, shared by every display) still works: when its value *changes*, that
// wins until the slider is moved again. So a night-dim automation still dims this panel, but a
// value set here isn't undone by the helper just sitting at its old value (or by a reboot).
#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <lvgl.h>
#include "ui.h"
#include "ui_wifi.h"
#include "wifi_mgr.h"
#include "ha_source.h"
#include "wg_tunnel.h"

namespace ui_settings {

static const int MIN_PCT = 3;   // never let the slider black the panel out completely

// ---------- brightness policy (main loop only) ----------
static int local_pct = -1;   // set on this panel; -1 = following HA
static int ha_seen = -1;     // HA helper value when local_pct was set (or last applied)
static int current_pct = BACKLIGHT_PCT;

static void save() {
  Preferences p;
  if (!p.begin("display", false)) return;
  p.putInt("bright", local_pct);
  p.putInt("ha_seen", ha_seen);
  p.end();
}

static void load() {
  Preferences p;
  if (!p.begin("display", true)) return;   // first boot: namespace doesn't exist yet
  local_pct = p.getInt("bright", -1);
  ha_seen = p.getInt("ha_seen", -1);
  p.end();
}

static void apply(int pct) {
  current_pct = pct;
  board::set_brightness(pct);
}

static void refresh_brightness_ui();

// The HA helper reported a value (first fetch after boot, or it changed).
static void on_ha_brightness(int pct) {
  if (local_pct >= 0 && (ha_seen < 0 || pct == ha_seen)) {
    ha_seen = pct;   // helper hasn't moved since the slider was set: keep the panel's own value
    save();
    Serial.printf("[settings] HA brightness %d%%, keeping this panel's %d%%\n", pct, local_pct);
    return;
  }
  if (local_pct >= 0) Serial.printf("[settings] HA brightness changed to %d%%, overrides this panel's %d%%\n", pct, local_pct);
  local_pct = -1;
  ha_seen = pct;
  save();
  apply(pct);
  refresh_brightness_ui();
}

// ---------- screen ----------
static lv_obj_t *scr = nullptr, *slider, *pct_label, *source_label, *wifi_label, *conn_label;
static lv_obj_t *prev_screen = nullptr;

static void refresh_brightness_ui() {
  if (!scr) return;
  lv_slider_set_value(slider, current_pct, LV_ANIM_OFF);
  lv_label_set_text_fmt(pct_label, "%d%%", current_pct);
  if (local_pct >= 0)
    lv_label_set_text(source_label, "Set on this panel. Changing the Home Assistant brightness helper overrides it.");
  else
    lv_label_set_text(source_label, "Following Home Assistant (" HA_ENTITY_BRIGHTNESS ").");
}

static void set_local(int pct, bool persist) {
  if (pct < MIN_PCT) pct = MIN_PCT;
  if (pct > 100) pct = 100;
  apply(pct);
  if (persist) {
    local_pct = pct;
    ha_seen = ha::applied_brightness;   // the helper's value right now (-1 if not fetched yet)
    save();
    Serial.printf("[settings] brightness %d%% set on the panel\n", pct);
  }
  refresh_brightness_ui();
}

static void refresh_status() {
  char raw[33], shown[33];
  net::State st = net::get_state(raw, sizeof raw);
  ui_wifi::display_text(shown, sizeof shown, raw);
  if (st == net::CONNECTED)
    lv_label_set_text_fmt(wifi_label, "Connected to %s  (%s)", shown, WiFi.localIP().toString().c_str());
  else if (st == net::NO_CONFIG)
    lv_label_set_text(wifi_label, "No network set up");
  else
    lv_label_set_text_fmt(wifi_label, "Not connected%s%s", shown[0] ? " - trying " : "", shown);

  char vpn[48];
  if (!wg::enabled) strlcpy(vpn, "off", sizeof vpn);
  else snprintf(vpn, sizeof vpn, "%s (%s)", wg::last_up ? "up" : "down", WG_ADDRESS);
  lv_label_set_text_fmt(conn_label, "VPN: %s      Home Assistant: %s", vpn, ha::ha_ok ? "connected" : "not reachable");
}

static void close_screen() {
  lv_screen_load(prev_screen ? prev_screen : ui::scr_big);
}

static void open_screen() {
  if (lv_screen_active() == scr) return;
  prev_screen = lv_screen_active();
  refresh_brightness_ui();
  refresh_status();
  lv_screen_load(scr);
}

static lv_obj_t *make_label(const char *txt, int x, int y, const lv_font_t *f, lv_color_t c) {
  lv_obj_t *l = lv_label_create(scr);
  lv_label_set_text(l, txt);
  lv_obj_set_style_text_font(l, f, 0);
  lv_obj_set_style_text_color(l, c, 0);
  lv_obj_set_pos(l, x, y);
  return l;
}

static void build() {
  scr = lv_obj_create(nullptr);
  lv_obj_set_style_bg_color(scr, ui::C_BG, 0);
  lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  make_label(LV_SYMBOL_SETTINGS "  Settings", 24, 22, FONT_28, ui::C_TEXT);

  // ----- brightness: [-] [======slider======] [+]  45% -----
  const int X = 48, Y = 120;
  make_label("Brightness", X, Y, FONT_24, ui::C_TEXT);
  lv_obj_t *minus = ui::make_btn(scr, LV_SYMBOL_MINUS, [](lv_event_t *) { set_local(current_pct - 5, true); }, nullptr, 84);
  lv_obj_set_pos(minus, X, Y + 56);
  slider = lv_slider_create(scr);
  lv_slider_set_range(slider, MIN_PCT, 100);
  lv_obj_set_pos(slider, X + 84 + 40, Y + 56 + 18);
  lv_obj_set_size(slider, 820, 48 - 28);
  lv_obj_set_style_bg_color(slider, ui::C_PANEL, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_color(slider, ui::C_ACCENT, LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(slider, ui::C_TEXT, LV_PART_KNOB);
  lv_obj_set_style_pad_all(slider, 12, LV_PART_KNOB);
  lv_obj_set_ext_click_area(slider, 24);   // easier to grab
  lv_obj_add_event_cb(slider, [](lv_event_t *) { set_local(lv_slider_get_value(slider), false); }, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(slider, [](lv_event_t *) { set_local(lv_slider_get_value(slider), true); }, LV_EVENT_RELEASED, nullptr);
  lv_obj_t *plus = ui::make_btn(scr, LV_SYMBOL_PLUS, [](lv_event_t *) { set_local(current_pct + 5, true); }, nullptr, 84);
  lv_obj_set_pos(plus, X + 84 + 40 + 820 + 40, Y + 56);
  pct_label = make_label("", X + 84 + 40 + 820 + 40 + 84 + 28, Y + 64, FONT_28, ui::C_TEXT);
  source_label = make_label("", X, Y + 136, FONT_20, ui::C_MUTED);

  // ----- WiFi -----
  const int WY = 340;
  make_label("WiFi", X, WY, FONT_24, ui::C_TEXT);
  wifi_label = make_label("", X, WY + 44, FONT_20, ui::C_MUTED);
  lv_obj_t *wb = ui::make_btn(scr, LV_SYMBOL_WIFI "  Change WiFi", [](lv_event_t *) { ui_wifi::open_screen(); }, nullptr, 300);
  lv_obj_set_pos(wb, UI_W - 48 - 300, WY + 10);

  // ----- connection -----
  const int CY = 480;
  make_label("Connection", X, CY, FONT_24, ui::C_TEXT);
  conn_label = make_label("", X, CY + 44, FONT_20, ui::C_MUTED);

  lv_obj_t *bb = ui::make_btn(scr, LV_SYMBOL_LEFT "  Back", [](lv_event_t *) { close_screen(); }, nullptr, S(140));
  lv_obj_align(bb, LV_ALIGN_BOTTOM_LEFT, S(20), S(-14));
}

// gear button on the graph screen, next to Back (where the WiFi button used to be)
static void add_graph_button() {
  lv_obj_t *b = ui::make_btn(ui::scr_graph, LV_SYMBOL_SETTINGS, [](lv_event_t *) { open_screen(); }, nullptr, S(70));
  lv_obj_align(b, LV_ALIGN_BOTTOM_LEFT, S(20) + S(140) + S(12), S(-14));
}

static void init() {
  load();
  if (local_pct >= 0) {
    apply(local_pct);
    Serial.printf("[settings] brightness %d%% (set on this panel)\n", local_pct);
  }
  build();
  add_graph_button();
}

// call from loop(); cheap
static void poll() {
  static uint32_t last = 0;
  if (lv_screen_active() != scr || millis() - last < 1000) return;
  last = millis();
  refresh_status();
}

}  // namespace ui_settings
