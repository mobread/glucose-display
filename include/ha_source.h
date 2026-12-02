// Home Assistant data source: WiFi + NTP + REST polling in a background task.
// Readings are handed to the main loop via ha::take().
#pragma once

#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <time.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include "glucose.h"
#include "secrets.h"
#include "wg_tunnel.h"
#include "wifi_mgr.h"

namespace ha {

static const uint32_t POLL_MS = 60 * 1000;       // check for a new reading every minute
#ifndef HISTORY_HOURS
#define HISTORY_HOURS 24   // boards without a graph only need enough for the trend fallback
#endif
static const int MAX_BATCH = 320;

struct Batch {
  Reading r[MAX_BATCH];
  int n = 0;
  bool replace = false;   // true = history backfill (replace buffer), false = append
  Trend trend = TREND_UNKNOWN;
  bool ready = false;
};

static Batch batch;
static SemaphoreHandle_t mtx;
static char status[48] = "";
static uint32_t latest_ts_seen = 0;

static void set_status(const char *s) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  strncpy(status, s, sizeof status - 1);
  xSemaphoreGive(mtx);
}

static void get_status(char *out, size_t n) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  strncpy(out, status, n - 1); out[n - 1] = 0;
  xSemaphoreGive(mtx);
}

// ---------- time helpers ----------
static uint32_t days_from_civil(int y, int m, int d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (uint32_t)(era * 146097 + (int)doe - 719468);
}

// Parses "2026-09-24T19:30:00.123456+00:00" / "...Z" -> epoch seconds (0 on failure)
static uint32_t parse_iso8601(const char *s) {
  int Y, M, D, h, m, sec;
  if (!s || sscanf(s, "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6) return 0;
  int32_t off = 0;
  const char *p = strpbrk(s + 19, "+-Z");
  if (p && *p != 'Z') {
    int oh = 0, om = 0;
    sscanf(p + 1, "%d:%d", &oh, &om);
    off = (oh * 3600 + om * 60) * (*p == '-' ? -1 : 1);
  }
  return days_from_civil(Y, M, D) * 86400u + h * 3600 + m * 60 + sec - off;
}

static Trend parse_trend(const char *t) {
  if (!t) return TREND_UNKNOWN;
  // HA enum sensor states use underscores (e.g. "falling_slightly")
  if (!strcmp(t, "rising_quickly"))   return TREND_DOUBLE_UP;
  if (!strcmp(t, "rising"))           return TREND_SINGLE_UP;
  if (!strcmp(t, "rising_slightly"))  return TREND_45_UP;
  if (!strcmp(t, "steady"))           return TREND_FLAT;
  if (!strcmp(t, "falling_slightly")) return TREND_45_DOWN;
  if (!strcmp(t, "falling"))          return TREND_SINGLE_DOWN;
  if (!strcmp(t, "falling_quickly"))  return TREND_DOUBLE_DOWN;
  // Medtronic CareLink (lastSGTrend): 1/2/3 arrows = >=1/2/3 mg/dL/min, which lines up with
  // Dexcom's 45-degree / single / double arrows. NONE = no arrows on the pump = steady.
  if (!strcmp(t, "NONE") || !strcmp(t, "FLAT")) return TREND_FLAT;
  if (!strcmp(t, "UP"))          return TREND_45_UP;
  if (!strcmp(t, "UP_DOUBLE"))   return TREND_SINGLE_UP;
  if (!strcmp(t, "UP_TRIPLE"))   return TREND_DOUBLE_UP;
  if (!strcmp(t, "DOWN"))        return TREND_45_DOWN;
  if (!strcmp(t, "DOWN_DOUBLE")) return TREND_SINGLE_DOWN;
  if (!strcmp(t, "DOWN_TRIPLE")) return TREND_DOUBLE_DOWN;
  Serial.printf("[ha] unknown trend '%s'\n", t);
  return TREND_UNKNOWN;
}

static bool valid_state(const char *s) {
  return s && *s && strcmp(s, "unknown") && strcmp(s, "unavailable");
}

// ---------- settings from HA ----------
static int http_get(const String &path, String &body);
#ifndef HA_ENTITY_BRIGHTNESS
#define HA_ENTITY_BRIGHTNESS "input_number.glucose_panel_brightness"
#endif
static const uint32_t SETTINGS_POLL_MS = 15 * 1000;
static int applied_brightness = -1;
static void (*on_brightness)(int pct) = nullptr;

static void fetch_settings() {
  String body;
  if (http_get(String("/api/states/") + HA_ENTITY_BRIGHTNESS, body) != 200) return;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return;
  const char *state = doc["state"];
  if (!valid_state(state)) return;
  int pct = (int)(atof(state) + 0.5f);
  if (pct != applied_brightness) {
    applied_brightness = pct;
    Serial.printf("[ha] brightness -> %d%%\n", pct);
    if (on_brightness) on_brightness(pct);
  }
}

// ---------- HTTP ----------
static volatile bool ha_ok = false;   // last HA request succeeded (status icon)
static int http_get(const String &path, String &body) {
  HTTPClient http;
  http.setTimeout(10000);
  http.begin(String(HA_BASE_URL) + path);
  http.addHeader("Authorization", String("Bearer ") + HA_TOKEN);
  int code = http.GET();
  ha_ok = code == 200;   // anything else (timeout, 401, 5xx) shows the HA icon red
  if (code == 200) body = http.getString();
  http.end();
  return code;
}

static bool sensor_unavailable = false;   // last fetch reached HA but the Dexcom sensor had no value

static bool fetch_current(Reading &out, Trend &trend) {
  sensor_unavailable = false;
  String body;
  int code = http_get(String("/api/states/") + HA_ENTITY_VALUE, body);
  if (code != 200) { Serial.printf("[ha] states value HTTP %d\n", code); return false; }
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  const char *state = doc["state"];
  if (!valid_state(state)) {
    Serial.printf("[ha] glucose value %s\n", state ? state : "missing");
    sensor_unavailable = true;   // HA is fine; Dexcom Share / the phone isn't delivering readings
    return false;
  }
  out.value = atoi(state);
  out.ts = parse_iso8601(doc["last_changed"]);
#ifdef HA_ENTITY_TIMESTAMP
  // Some integrations (CareLink) poll a cloud API: the value's last_changed doesn't move when two
  // readings in a row are equal. HA_ENTITY_TIMESTAMP is a "reading time" entity that changes with
  // every new reading; use when HA saw it change. Not its state: CareLink converts the pump's local
  // time with HA's timezone, so the state is off by the timezone difference between the two.
  body = "";
  if (http_get(String("/api/states/") + HA_ENTITY_TIMESTAMP, body) == 200 && !deserializeJson(doc, body)) {
    uint32_t t = parse_iso8601(doc["last_changed"]);
    if (t) out.ts = t;
  }
#endif

  body = "";
  if (http_get(String("/api/states/") + HA_ENTITY_TREND, body) == 200 && !deserializeJson(doc, body)) {
    trend = parse_trend(doc["state"]);
  }
  return out.ts != 0;
}

static void history_start(char *out, size_t n) {
  time_t start = time(nullptr) - HISTORY_HOURS * 3600;
  struct tm tmv; gmtime_r(&start, &tmv);
  strftime(out, n, "%Y-%m-%dT%H:%M:%S+00:00", &tmv);
}

#ifdef HA_ENTITY_TIMESTAMP
// CareLink-style sources: the value's history only has an entry when the number *changed*, so on
// its own it has gaps wherever two readings in a row were equal. The timestamp entity changes on
// every reading, so its history gives the reading times; each reading's value is whatever the value
// entity held at that moment (both are updated by the same poll, so allow a little slack).
static bool fetch_history_timestamped(Batch &b) {
  char ts[32];
  history_start(ts, sizeof ts);
  String path = String("/api/history/period/") + ts + "?filter_entity_id=" + HA_ENTITY_VALUE + "," +
                HA_ENTITY_TIMESTAMP + "&minimal_response&no_attributes";
  String body;
  int code = http_get(path, body);
  if (code != 200) { Serial.printf("[ha] history HTTP %d\n", code); return false; }
  JsonDocument doc;
  if (deserializeJson(doc, body)) { Serial.println("[ha] history parse failed"); return false; }
  body = String();   // free it before building the lists

  // value changes, oldest first; v = -1 while the sensor was unavailable
  // sized for the history window (the M5StickC Plus only asks for 2 h and has little RAM)
  static const int HMAX = HISTORY_HOURS * 12 + 24 < MAX_BATCH ? HISTORY_HOURS * 12 + 24 : MAX_BATCH;
  static struct { uint32_t t; int16_t v; } vals[HMAX * 2];
  static uint32_t times[HMAX];
  int nv = 0, nt = 0;
  for (JsonArray entity : doc.as<JsonArray>()) {
    const char *id = entity[0]["entity_id"];   // minimal_response: only the first entry has it
    bool is_value = id && !strcmp(id, HA_ENTITY_VALUE);
    const char *prev_reading = "";
    for (JsonObject st : entity) {
      const char *s = st["state"];
      uint32_t t = parse_iso8601(st["last_changed"]);
      if (!t) continue;
      if (is_value) {
        if (nv < (int)(sizeof vals / sizeof vals[0])) vals[nv++] = {t, (int16_t)(valid_state(s) ? atoi(s) : -1)};
      } else if (valid_state(s) && strcmp(s, prev_reading)) {   // a new reading (not an unavailable blip)
        prev_reading = s;
        if (nt < HMAX) times[nt++] = t;
      }
    }
  }

  b.n = 0;
  b.replace = true;
  int vi = 0;
  for (int i = 0; i < nt; i++) {
    uint32_t t = times[i];
    while (vi + 1 < nv && vals[vi + 1].t <= t + 30) vi++;   // value as of this reading
    if (!nv || vals[vi].t > t + 30 || vals[vi].v <= 0) continue;
    b.r[b.n++] = {t, vals[vi].v};
  }
  Serial.printf("[ha] history: %d readings (%d value changes, %d reading times)\n", b.n, nv, nt);
  if (b.n == 0) {   // nothing usable yet: start from the current reading
    Reading cur; Trend tr;
    if (fetch_current(cur, tr)) b.r[b.n++] = cur;
    return b.n || sensor_unavailable;
  }
  return true;
}
#endif

static bool fetch_history(Batch &b) {
#ifdef HA_ENTITY_TIMESTAMP
  return fetch_history_timestamped(b);
#endif
  char ts[32];
  history_start(ts, sizeof ts);
  String path = String("/api/history/period/") + ts +
                "?filter_entity_id=" + HA_ENTITY_VALUE + "&minimal_response&no_attributes";
  String body;
  int code = http_get(path, body);
  if (code != 200) { Serial.printf("[ha] history HTTP %d\n", code); return false; }
  JsonDocument doc;
  if (deserializeJson(doc, body)) { Serial.println("[ha] history parse failed"); return false; }
  JsonArray entity = doc[0].as<JsonArray>();
  b.n = 0;
  int16_t last_v = -1;
  for (JsonObject st : entity) {
    const char *s = st["state"];
    if (!valid_state(s)) continue;
    uint32_t t = parse_iso8601(st["last_changed"]);
    int16_t v = atoi(s);
    if (!t || v <= 0 || v == last_v) continue;   // HA only logs state changes; dedupe
    last_v = v;
    if (b.n < MAX_BATCH) b.r[b.n++] = {t, v};
  }
  b.replace = true;
  Serial.printf("[ha] history: %d readings\n", b.n);
  return true;   // HTTP + parse ok; n may be 0 if the sensor has no data yet
}

// ---------- background task ----------
// Waits (servicing WiFi setup requests) for `cond`, polling every 250 ms
#define WAIT_WHILE(cond) while (cond) { net::service(); vTaskDelay(pdMS_TO_TICKS(250)); }

static void wifi_status_text() {
  char ssid[33], reason[32], buf[48];
  net::State st = net::get_state(ssid, sizeof ssid, reason, sizeof reason);
  // ASCII-only font: each multi-byte UTF-8 char (e.g. ’ in iPhone hotspot names) becomes one '
  char *w = ssid;
  for (const char *r = ssid; *r; r++) {
    unsigned char c = *r;
    if (c < 0x80) *w++ = c;
    else if (c >= 0xC0) *w++ = '\'';   // lead byte; continuation bytes (0x80-0xBF) are dropped
  }
  *w = 0;
  switch (st) {
    case net::NO_CONFIG:  set_status("WiFi not set up"); break;
    case net::CONNECTING: snprintf(buf, sizeof buf, "WiFi: joining %s", ssid); set_status(buf); break;
    case net::FAILED:     snprintf(buf, sizeof buf, "WiFi: %s", reason); set_status(buf); break;
    default: break;
  }
}

static void task(void *) {
  net::begin();
  while (!net::service()) { wifi_status_text(); vTaskDelay(pdMS_TO_TICKS(250)); }
  vTaskDelay(pdMS_TO_TICKS(1500));   // let DHCP/DNS settle before the first request

  set_status("");
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  WAIT_WHILE(time(nullptr) < 1700000000);

  // optional WireGuard tunnel home (after NTP: handshakes are rejected if the clock is wrong)
  if (wg::enabled) {
    set_status("VPN connecting");
    while (!wg::start()) {
      set_status("VPN down");
      uint32_t t0 = millis();
      WAIT_WHILE(millis() - t0 < 10000);
    }
    set_status("");
  }

  bool have_history = false;
  uint32_t last_poll = 0, last_settings = 0, last_wg_check = 0;
  bool offline = false;
  for (;;) {
    if (wg::enabled && millis() - last_wg_check >= 10000) {
      last_wg_check = millis();
      wg::maintain();
    }
    if (!net::service()) {
      wifi_status_text();
      offline = true;
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    if (offline) {
      // back online (possibly on a different network): restore tunnel routing before the next request
      offline = false;
      set_status("");
      vTaskDelay(pdMS_TO_TICKS(1000));   // let DHCP/esp-netif finish (it resets route + DNS)
      if (wg::enabled) {
        set_status("VPN connecting");
        wg::on_network_change();
        last_wg_check = millis();
        set_status(wg::up() ? "" : "VPN down");
      }
    }
    if (!have_history) {
      set_status("");
      Batch tmp;
      if (fetch_history(tmp)) {
        Reading cur; Trend tr = TREND_UNKNOWN;
        if (fetch_current(cur, tr)) tmp.trend = tr;
        xSemaphoreTake(mtx, portMAX_DELAY);
        batch = tmp; batch.ready = true;
        latest_ts_seen = tmp.n ? tmp.r[tmp.n - 1].ts : 0;
        xSemaphoreGive(mtx);
        have_history = true;
        set_status("");
        last_poll = millis();
        fetch_settings();
        last_settings = millis();
      } else {
        set_status(wg::up() ? "HA unreachable" : "VPN down");
        uint32_t t0 = millis();
        WAIT_WHILE(millis() - t0 < 10000);
      }
      continue;
    }
    if (millis() - last_poll >= POLL_MS) {
      last_poll = millis();
      Reading cur; Trend tr = TREND_UNKNOWN;
      if (fetch_current(cur, tr)) {
        set_status("");
        xSemaphoreTake(mtx, portMAX_DELAY);
        if (cur.ts > latest_ts_seen) {
          batch.n = 0; batch.replace = false;
          batch.r[batch.n++] = cur;
          batch.trend = tr; batch.ready = true;
          latest_ts_seen = cur.ts;
          Serial.printf("[ha] new reading %d @ %lu trend=%d\n", cur.value, (unsigned long)cur.ts, (int)tr);
        } else if (batch.trend != tr && !batch.ready) {
          batch.n = 0; batch.replace = false; batch.trend = tr; batch.ready = true;  // trend-only update
        }
        xSemaphoreGive(mtx);
      } else {
        set_status(sensor_unavailable ? "Dexcom: no data" : wg::up() ? "HA unreachable" : "VPN down");
      }
    }
    if (millis() - last_settings >= SETTINGS_POLL_MS) {
      last_settings = millis();
      fetch_settings();
    }
    vTaskDelay(pdMS_TO_TICKS(500));
  }
}

static uint32_t clock_now() { return (uint32_t)time(nullptr); }

static void begin() {
  mtx = xSemaphoreCreateMutex();
  net::init();
  glucose::now_fn = clock_now;
  xTaskCreatePinnedToCore(task, "ha", 12288, nullptr, 1, nullptr, 0);
}

// Called from loop(). Applies any pending batch to the glucose buffer. Returns true if data changed.
static bool take() {
  if (!batch.ready) return false;
  xSemaphoreTake(mtx, portMAX_DELAY);
  if (batch.replace) glucose::clear();
  for (int i = 0; i < batch.n; i++) glucose::push(batch.r[i].ts, batch.r[i].value);
  glucose::current_trend = batch.trend != TREND_UNKNOWN ? batch.trend : glucose::compute_trend();
  batch.n = 0; batch.ready = false;
  xSemaphoreGive(mtx);
  return true;
}

}  // namespace ha
