// SPDX-License-Identifier: GPL-3.0-or-later
// smalltv-cgm-display - https://github.com/danielsmithsd/smalltv-cgm-display
//
// CGM display for GeekMagic SmallTV-Ultra (ESP8266, ST7789 240x240)
// Pulls the latest glucose reading from LibreLinkUp (unofficial API) and shows it.
//
// Pins (from community reverse engineering of the Ultra):
//   SPI CLK=GPIO14, MOSI=GPIO13 (hardware SPI), DC=GPIO0, RST=GPIO2,
//   backlight PWM=GPIO5 (active-low on this board), no chip-select.
//
// Firmware can ALWAYS be replaced over WiFi at /update:
//   - normal mode:   http://<ip>/update  or  http://cgm-display.local/update
//   - setup portal:  WiFi "CGM-Setup",    http://192.168.4.1/update
//   - recovery mode: WiFi "CGM-Recovery", http://192.168.4.1/update
// Recovery mode starts after 3 quick power-cycles (each boot < 10 s) or after
// 4 crash-reboots in a row. It runs no glucose code at all.

#include <Arduino.h>
#include <vector>
#include <algorithm>
#include <functional>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266HTTPUpdateServer.h>
#include <ESP8266mDNS.h>
#include <WiFiClientSecureBearSSL.h>
#include <bearssl/bearssl_hash.h>
#include <EEPROM.h>
#include <DNSServer.h>
#include <ArduinoJson.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <Fonts/FreeSansBold24pt7b.h>
#include <Fonts/FreeSans12pt7b.h>
#include <Fonts/FreeSans9pt7b.h>
#include <time.h>

#ifndef RX_BUF
#define RX_BUF 8192
#endif

#define FW_VERSION "3.6.0"
#ifndef FW_BUILD
#define FW_BUILD __DATE__ " " __TIME__  // build.sh passes a unique stamp instead
#endif
#define HOSTNAME "cgm-display"

#define PIN_DC 0
#define PIN_RST 2
#define PIN_BL 5

#define MGDL_PER_MMOL 18.0182f
#define STALE_MIN 15                    // reading older than this is "stale"
#define STUCK_MS (30UL * 60000UL)       // no successful fetch this long -> restart
#define HOLD_MS (180000UL)              // pause polling this long after an /update request
#define RECOVERY_IDLE_MS (5UL * 60000UL)    // recovery mode exits after 5 min with no web requests

Adafruit_ST7789 tft(-1, PIN_DC, PIN_RST);
ESP8266WebServer server(80);
ESP8266HTTPUpdateServer httpUpdater;

// ---------------------------------------------------------------- config
struct Cfg {
  String email, pass;
  String wssid, wpass;                   // WiFi credentials (stored by us, not the SDK)
  String region = "us";
  String ver = "4.16.0";
  String tz = "CST6CDT,M3.2.0,M11.1.0";  // US Central; POSIX TZ string (used when tzAuto is off)
  bool tzAuto = true;                    // find the time zone from the internet location
  int interval = 60;                     // seconds between polls
  int brtDay = 80, brtNight = 10;        // percent
  int below = 0;                         // under the number: 0 trend+change, 1 sparkline, 2 alternate
  int nightColor = 40;                   // percent: how bright colors are drawn at night
  int nightStart = 22, nightEnd = 7;     // hours (local)
  int low = 70, high = 180, urgLow = 55; // always stored in mg/dL
  int rotation = 0;                      // 0..3
  bool swapRB = true;                    // swap red/blue if colors look wrong
  bool blInvert = true;                  // backlight is active-low on the Ultra
  bool mmol = false;                     // show mmol/L instead of mg/dL
  bool alUrgLow = true, alLow = true, alHigh = true, alStale = true;
  bool alNightFlash = true;              // urgent low flashes the backlight even at night
} cfg;

// EEPROM layout: [0]=0xC7 [1..2]=len [3..]=config JSON (max 1021 bytes)
//                [1024]=guard magic [1025]=quick power-cycles [1026]=crash boots
#define EE_SIZE 1088
#define CFG_MAX 1021
#define GUARD_OFF 1024
#define GUARD_MAGIC 0xB7

void loadCfg() {
  if (EEPROM.read(0) != 0xC7) return;
  uint16_t len = EEPROM.read(1) | (EEPROM.read(2) << 8);
  if (len == 0 || len > CFG_MAX) return;
  String j; j.reserve(len);
  for (uint16_t i = 0; i < len; i++) j += (char)EEPROM.read(3 + i);
  JsonDocument d;
  if (deserializeJson(d, j)) return;
  cfg.email = d["email"] | "";
  cfg.pass = d["pass"] | "";
  cfg.wssid = d["wssid"] | "";
  cfg.wpass = d["wpass"] | "";
  cfg.region = d["region"] | "us";
  cfg.ver = d["ver"] | "4.16.0";
  cfg.tz = d["tz"] | "CST6CDT,M3.2.0,M11.1.0";
  cfg.tzAuto = d["tzAuto"] | false;  // older settings had no Automatic option
  cfg.interval = d["interval"] | 60;
  cfg.brtDay = constrain((int)(d["brtDay"] | 80), 1, 100);
  cfg.brtNight = constrain((int)(d["brtNight"] | 10), 1, 100);
  cfg.nightColor = constrain((int)(d["nightColor"] | 40), 5, 100);
  cfg.nightStart = d["nightStart"] | 22;
  cfg.nightEnd = d["nightEnd"] | 7;
  cfg.low = d["low"] | 70;
  cfg.high = d["high"] | 180;
  cfg.urgLow = d["urgLow"] | 55;
  cfg.rotation = d["rotation"] | 0;
  cfg.below = constrain((int)(d["below"] | 0), 0, 2);
  cfg.swapRB = d["swapRB"] | true;
  cfg.blInvert = d["blInvert"] | true;
  cfg.mmol = d["mmol"] | false;
  cfg.alUrgLow = d["alUrgLow"] | true;
  cfg.alLow = d["alLow"] | true;
  cfg.alHigh = d["alHigh"] | true;
  cfg.alStale = d["alStale"] | true;
  cfg.alNightFlash = d["alNightFlash"] | true;
}

bool saveCfg() {
  JsonDocument d;
  d["email"] = cfg.email; d["pass"] = cfg.pass; d["region"] = cfg.region;
  d["wssid"] = cfg.wssid; d["wpass"] = cfg.wpass;
  d["ver"] = cfg.ver; d["tz"] = cfg.tz; d["tzAuto"] = cfg.tzAuto; d["interval"] = cfg.interval;
  d["brtDay"] = cfg.brtDay; d["brtNight"] = cfg.brtNight; d["nightColor"] = cfg.nightColor;
  d["nightStart"] = cfg.nightStart; d["nightEnd"] = cfg.nightEnd;
  d["low"] = cfg.low; d["high"] = cfg.high; d["urgLow"] = cfg.urgLow;
  d["rotation"] = cfg.rotation; d["below"] = cfg.below; d["swapRB"] = cfg.swapRB; d["blInvert"] = cfg.blInvert;
  d["mmol"] = cfg.mmol;
  d["alUrgLow"] = cfg.alUrgLow; d["alLow"] = cfg.alLow; d["alHigh"] = cfg.alHigh;
  d["alStale"] = cfg.alStale; d["alNightFlash"] = cfg.alNightFlash;
  String j; serializeJson(d, j);
  if (j.length() > CFG_MAX) return false;
  EEPROM.write(0, 0xC7);
  EEPROM.write(1, j.length() & 0xFF);
  EEPROM.write(2, j.length() >> 8);
  for (size_t i = 0; i < j.length(); i++) EEPROM.write(3 + i, j[i]);
  return EEPROM.commit();
}

// ---------------------------------------------------------------- boot guard
// Counts quick power-cycles and crash reboots in EEPROM so a bad build or bad
// settings can always be escaped into recovery mode without opening the case.
uint8_t fastBoots = 0, crashBoots = 0;
bool fastCleared = false, crashCleared = false;

void guardWrite() {
  EEPROM.write(GUARD_OFF, GUARD_MAGIC);
  EEPROM.write(GUARD_OFF + 1, fastBoots);
  EEPROM.write(GUARD_OFF + 2, crashBoots);
  EEPROM.commit();
}

// Returns true if this boot should go into recovery mode.
bool bootGuard() {
  if (EEPROM.read(GUARD_OFF) == GUARD_MAGIC) {
    fastBoots = EEPROM.read(GUARD_OFF + 1);
    crashBoots = EEPROM.read(GUARD_OFF + 2);
  }
  uint8_t f0 = fastBoots, c0 = crashBoots;
  uint32_t r = ESP.getResetInfoPtr()->reason;
  if (r == REASON_DEFAULT_RST || r == REASON_EXT_SYS_RST) fastBoots = min(fastBoots + 1, 250);
  if (r == REASON_EXCEPTION_RST || r == REASON_WDT_RST || r == REASON_SOFT_WDT_RST) crashBoots = min(crashBoots + 1, 250);
  else crashBoots = 0;
  bool enter = fastBoots >= 3 || crashBoots >= 4;
  if (enter) { fastBoots = 0; crashBoots = 0; }
  if (fastBoots != f0 || crashBoots != c0 || EEPROM.read(GUARD_OFF) != GUARD_MAGIC) guardWrite();
  return enter;
}

// Call often. After 10 s up, this boot no longer counts as a quick power-cycle;
// after 10 min up, the crash streak is over.
void guardService() {
  uint32_t up = millis();
  if (!fastCleared && up > 10000) {
    fastCleared = true;
    if (fastBoots) { fastBoots = 0; guardWrite(); }
  }
  if (!crashCleared && up > 600000UL) {
    crashCleared = true;
    if (crashBoots) { crashBoots = 0; guardWrite(); }
  }
}

// ---------------------------------------------------------------- display
// At night every color is scaled toward black (cfg.nightColor %), so the screen glows
// less even at the lowest backlight. Full() skips that for the urgent-low frame.
bool dimNow = false;
uint16_t Full(uint8_t r, uint8_t g, uint8_t b) {
  if (cfg.swapRB) { uint8_t t = r; r = b; b = t; }
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
uint16_t C(uint8_t r, uint8_t g, uint8_t b) {
  if (dimNow) {
    r = r * cfg.nightColor / 100; g = g * cfg.nightColor / 100; b = b * cfg.nightColor / 100;
  }
  if (cfg.swapRB) { uint8_t t = r; r = b; b = t; }
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
#define BLACK 0x0000

void setBacklight(int pct) {
  pct = constrain(pct, 0, 100);
  int duty = map(pct, 0, 100, 0, 1023);
  if (cfg.blInvert) duty = 1023 - duty;
  analogWrite(PIN_BL, duty);
}

int curBrightness = -1;
bool blFlashing = false;  // alert owns the backlight while true

void printCentered(const String &s, int cx, int baseline) {
  int16_t x1, y1; uint16_t w, h;
  tft.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  tft.setCursor(cx - (int)w / 2 - x1, baseline);
  tft.print(s);
}

// ---------------------------------------------------------------- state
struct Reading {
  int mgdl = -1;
  int trend = 0;      // LibreLinkUp TrendArrow 1..5
  time_t ts = 0;      // UTC epoch of reading
} cur;

// Recent distinct readings, for the change-since display.
struct Hist { time_t ts; int16_t mg; };
#define HIST_N 16
Hist hist[HIST_N];
uint8_t histHead = 0, histCount = 0;

String statusMsg;     // short status/error line shown at the bottom
String lastErr;       // detailed last error (web page)
String token, accountId, lluHost;
time_t tokenExp = 0;
bool failFatal = false;     // last failure won't be fixed by a restart (bad password etc.)
uint32_t nextPoll = 0, lastUi = 0, wifiDownSince = 0, lastOkMs = 0;
int failures = 0;
uint32_t holdUntil = 0;     // polling paused until then (firmware upload in progress)
uint32_t snoozeUntil = 0, snoozeStart = 0;
bool mdnsUp = false;
uint32_t lastFetchMaxBlock = 0;  // largest free heap block during the last HTTPS read
String runMode = "boot";
uint32_t lastHttpMs = 0;    // last web request (keeps recovery mode open while in use)

// The last reading survives a soft restart in RTC memory, so a self-restart
// during an outage keeps showing the old value as STALE instead of "---".
struct RtcReading { uint32_t magic; int32_t mgdl; int32_t trend; int32_t ts; };
#define RTC_MAGIC 0xC6D15A7E
void saveReadingRtc() {
  RtcReading r = {RTC_MAGIC, cur.mgdl, cur.trend, (int32_t)cur.ts};
  ESP.rtcUserMemoryWrite(0, (uint32_t *)&r, sizeof r);
}
void restoreReadingRtc() {
  RtcReading r;
  if (!ESP.rtcUserMemoryRead(0, (uint32_t *)&r, sizeof r) || r.magic != RTC_MAGIC) return;
  if (r.mgdl < 0 || r.mgdl > 1000) return;
  cur.mgdl = r.mgdl; cur.trend = r.trend; cur.ts = (time_t)r.ts;
}
void restartKeepingReading() { saveReadingRtc(); delay(50); ESP.restart(); }

bool timeValid() { return time(nullptr) > 1700000000; }
bool holdActive() { return holdUntil && (int32_t)(holdUntil - millis()) > 0; }

void histAdd(time_t ts, int mg) {
  if (!ts) return;
  if (histCount && hist[(histHead + HIST_N - 1) % HIST_N].ts == ts) return;
  hist[histHead] = {ts, (int16_t)mg};
  histHead = (histHead + 1) % HIST_N;
  if (histCount < HIST_N) histCount++;
}

// Sparkline: one point per ~5 minutes for the last 3 hours.
#define SPARK_N 40
#define SPARK_SPAN 10800
Hist spark[SPARK_N];
uint8_t sparkHead = 0, sparkCount = 0;
bool sparkFilled = false;      // history backfilled from LibreLinkUp's graph
uint8_t sparkFillTries = 0;
int graphSeen = -1;            // readings found in the last graph response (diagnostics)
String patientId;

Hist &sparkAt(uint8_t i) { return spark[(sparkHead + SPARK_N - sparkCount + i) % SPARK_N]; }  // 0 = oldest

void sparkAdd(time_t ts, int mg) {
  if (!ts || mg <= 0) return;
  for (uint8_t i = 0; i < sparkCount; i++)          // about one point per 5 min
    if (labs((long)(sparkAt(i).ts - ts)) < 240) return;
  // Insert in time order (backfilled points are older), keep the newest SPARK_N.
  Hist tmp[SPARK_N + 1]; uint8_t n = 0; bool put = false;
  for (uint8_t i = 0; i < sparkCount; i++) {
    if (!put && ts < sparkAt(i).ts) { tmp[n++] = {ts, (int16_t)mg}; put = true; }
    tmp[n++] = sparkAt(i);
  }
  if (!put) tmp[n++] = {ts, (int16_t)mg};
  uint8_t start = n > SPARK_N ? n - SPARK_N : 0;
  sparkHead = 0; sparkCount = 0;
  for (uint8_t i = start; i < n; i++) { spark[sparkCount++] = tmp[i]; }
  sparkHead = sparkCount % SPARK_N;
}

// Change from the reading closest to 5 minutes before the current one
// (looking 3..10 minutes back). False if there is none.
bool deltaMg(int &out) {
  if (cur.mgdl < 0 || !cur.ts) return false;
  long bestErr = 1L << 30; int bestMg = 0; bool found = false;
  for (uint8_t i = 0; i < histCount; i++) {
    long dt = (long)(cur.ts - hist[i].ts);
    if (dt < 180 || dt > 600) continue;
    long err = labs(dt - 300);
    if (err < bestErr) { bestErr = err; bestMg = hist[i].mg; found = true; }
  }
  if (found) out = cur.mgdl - bestMg;
  return found;
}

String fmtValue(int mg) {
  if (!cfg.mmol) return String(mg);
  return String(mg / MGDL_PER_MMOL, 1);
}
String fmtDelta(int dmg) {
  if (!cfg.mmol) return dmg > 0 ? "+" + String(dmg) : String(dmg);
  float v = dmg / MGDL_PER_MMOL;
  if (fabsf(v) < 0.05f) return "0.0";
  return (v > 0 ? "+" : "") + String(v, 1);
}
const char *unitLabel() { return cfg.mmol ? "mmol/L" : "mg/dL"; }

const char *trendText(int t) {
  switch (t) {
    case 1: return "falling quickly";
    case 2: return "falling";
    case 3: return "steady";
    case 4: return "rising";
    case 5: return "rising quickly";
    default: return "unknown";
  }
}

int ageMinutes() {
  if (!cur.ts || !timeValid()) return -1;
  long d = (long)(time(nullptr) - cur.ts);
  return d < 0 ? 0 : d / 60;
}

bool isNight() {
  if (!timeValid()) return false;
  time_t now = time(nullptr);
  struct tm t; localtime_r(&now, &t);
  int h = t.tm_hour;
  return cfg.nightStart > cfg.nightEnd ? (h >= cfg.nightStart || h < cfg.nightEnd)
                                       : (h >= cfg.nightStart && h < cfg.nightEnd);
}

// ---------------------------------------------------------------- alerts
enum Alert { AL_NONE, AL_STALE, AL_HIGH, AL_LOW, AL_URGLOW };

Alert rawAlert() {
  if (cur.mgdl < 0) return AL_NONE;
  if (ageMinutes() > STALE_MIN) return cfg.alStale ? AL_STALE : AL_NONE;  // old value: don't judge low/high
  if (cur.mgdl < cfg.urgLow && cfg.alUrgLow) return AL_URGLOW;
  if (cur.mgdl < cfg.low && cfg.alLow) return AL_LOW;
  if (cur.mgdl > cfg.high && cfg.alHigh) return AL_HIGH;
  return AL_NONE;
}
bool snoozeActive() { return snoozeUntil && (int32_t)(snoozeUntil - millis()) > 0; }
bool snoozed(Alert a) {
  if (!snoozeActive()) return false;
  if (a == AL_URGLOW && millis() - snoozeStart > 15UL * 60000UL) return false;  // urgent low: max 15 min
  return true;
}
Alert currentAlert() { Alert a = rawAlert(); return snoozed(a) ? AL_NONE : a; }
const char *alertName(Alert a) {
  switch (a) {
    case AL_URGLOW: return "urgent_low";
    case AL_LOW: return "low";
    case AL_HIGH: return "high";
    case AL_STALE: return "stale";
    default: return "none";
  }
}

// ---------------------------------------------------------------- drawing
void drawFrame(uint16_t c) {
  tft.fillRect(0, 0, 240, 4, c);
  tft.fillRect(0, 236, 240, 4, c);
  tft.fillRect(0, 0, 4, 240, c);
  tft.fillRect(236, 0, 4, 240, c);
}

void drawHeader() {
  tft.fillRect(0, 0, 240, 28, BLACK);
  tft.setFont(&FreeSans9pt7b);
  tft.setTextSize(1);
  tft.setTextColor(C(120, 120, 120));
  tft.setCursor(8, 20);
  tft.print(unitLabel());
  if (timeValid()) {
    time_t now = time(nullptr);
    struct tm t; localtime_r(&now, &t);
    char b[12]; strftime(b, sizeof b, "%I:%M %p", &t);
    String s = (b[0] == '0') ? String(b + 1) : String(b);
    int16_t x1, y1; uint16_t w, h;
    tft.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
    tft.setCursor(232 - w - x1, 20);
    tft.print(s);
  }
}

uint16_t valueColor(int v) {
  if (v < cfg.urgLow) return C(255, 40, 40);
  if (v < cfg.low) return C(255, 90, 60);
  if (v > cfg.high + 70) return C(255, 130, 0);
  if (v > cfg.high) return C(255, 200, 0);
  return C(60, 230, 90);
}

void drawArrow(int cx, int cy, int trend, uint16_t col) {
  // unit direction per LibreLinkUp TrendArrow 1..5 (down, down-right, right, up-right, up)
  static const float DX[6] = {0, 0, 0.7071f, 1, 0.7071f, 0};
  static const float DY[6] = {0, 1, 0.7071f, 0, -0.7071f, -1};
  if (trend < 1 || trend > 5) return;
  float dx = DX[trend], dy = DY[trend], px = -dy, py = dx;
  float L = 34, w = 5, hl = 22, hw = 18;
  float tx = cx + dx * L, ty = cy + dy * L;
  float bx = cx - dx * L, by = cy - dy * L;
  float nx = tx - dx * hl, ny = ty - dy * hl;
  tft.fillTriangle(bx + px * w, by + py * w, bx - px * w, by - py * w, nx + px * w, ny + py * w, col);
  tft.fillTriangle(bx - px * w, by - py * w, nx - px * w, ny - py * w, nx + px * w, ny + py * w, col);
  tft.fillTriangle(tx, ty, nx + px * hw, ny + py * hw, nx - px * hw, ny - py * hw, col);
}

// 3-hour sparkline under the number (it may reach up behind it). The dashed middle line is
// halfway between the lowest and highest point, labeled with that value.
bool altSpark = false;  // in "alternate" mode: sparkline showing now
#define SPK_MID 148
#define SPK_HALF 44
#define SPK_X0 8
#define SPK_X1 232
// Range color at ~45%, so the line stays behind the number.
uint16_t sparkColor(int v, bool stale, int pct) {
  uint8_t r, g, b;
  if (stale) { r = 150; g = 150; b = 150; }
  else if (v < cfg.urgLow) { r = 255; g = 40; b = 40; }
  else if (v < cfg.low) { r = 255; g = 90; b = 60; }
  else if (v > cfg.high + 70) { r = 255; g = 130; b = 0; }
  else if (v > cfg.high) { r = 255; g = 200; b = 0; }
  else { r = 60; g = 230; b = 90; }
  return C(r * pct / 100, g * pct / 100, b * pct / 100);
}

// Returns false if there are fewer than 2 points to draw.
bool drawSpark(bool stale) {
  time_t now = timeValid() ? time(nullptr) : cur.ts;
  Hist pts[SPARK_N + 1]; uint8_t n = 0;
  for (uint8_t i = 0; i < sparkCount; i++)
    if ((long)(now - sparkAt(i).ts) <= SPARK_SPAN) pts[n++] = sparkAt(i);
  if (cur.mgdl > 0 && cur.ts && (!n || cur.ts > pts[n - 1].ts)) pts[n++] = {cur.ts, (int16_t)cur.mgdl};
  if (n < 2) return false;
  int lo = 9999, hi = -1;
  for (uint8_t i = 0; i < n; i++) { lo = min(lo, (int)pts[i].mg); hi = max(hi, (int)pts[i].mg); }
  int mid = (lo + hi + 1) / 2;
  int half = max((hi - lo + 1) / 2, 20);  // a flat stretch stays flat: at least +/-20 mg/dL
  // dashed middle line, labeled with its value
  uint16_t lc = C(60, 60, 60);
  for (int x = SPK_X0 + 30; x < SPK_X1; x += 8) tft.drawFastHLine(x, SPK_MID, 4, lc);
  tft.setFont(&FreeSans9pt7b);
  tft.setTextSize(1);
  tft.setTextColor(C(105, 105, 105));
  tft.setCursor(SPK_X0, SPK_MID + 6);
  tft.print(fmtValue(mid));
  int px = -1, py = 0;
  for (uint8_t i = 0; i < n; i++) {
    long age = max((long)(now - pts[i].ts), 0L);
    int x = SPK_X1 - (int)((long)(SPK_X1 - SPK_X0) * age / SPARK_SPAN);
    int y = SPK_MID - (pts[i].mg - mid) * SPK_HALF / half;
    uint16_t c = sparkColor(pts[i].mg, stale, 100);
    if (px >= 0 && x - px < 40) {  // no line across a gap of ~30+ minutes
      tft.drawLine(px, py, x, y, c);
      tft.drawLine(px, py + 1, x, y + 1, c);
      tft.drawLine(px, py - 1, x, y - 1, c);
    }
    px = x; py = y;
  }
  tft.fillCircle(px, py, 4, sparkColor(pts[n - 1].mg, stale, 100));
  return true;
}

void drawValue() {
  tft.fillRect(0, 30, 240, 167, BLACK);
  bool stale = ageMinutes() > STALE_MIN;
  bool sparkShown = (cfg.below == 1 || (cfg.below == 2 && altSpark)) && drawSpark(stale);
  uint16_t col = (cur.mgdl < 0 || stale) ? C(100, 100, 100) : valueColor(cur.mgdl);
  String s = cur.mgdl < 0 ? String("---") : fmtValue(cur.mgdl);
  tft.setFont(&FreeSansBold24pt7b);
  tft.setTextSize(2);
  tft.setTextColor(col);
  int16_t x1, y1; uint16_t w, h;
  tft.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  tft.setCursor(120 - (int)w / 2 - x1, 38 - y1);
  tft.print(s);
  tft.setTextSize(1);
  if (cur.mgdl < 0 || sparkShown) return;
  int d;
  if (!stale && deltaMg(d)) {
    drawArrow(78, 152, cur.trend, col);
    tft.setFont(&FreeSansBold24pt7b);
    tft.setTextColor(col);
    printCentered(fmtDelta(d), 172, 168);
  } else {
    drawArrow(120, 150, cur.trend, col);
  }
}

// "42 min ago", then hours from 60 min, then days from 24 h. Rounded to the
// nearest unit, so old data never looks fresher than it is (119 min -> 2 hr).
String ageText(int m) {
  if (m < 60) return String(m) + " min ago";
  if (m < 1410) return String((m + 30) / 60) + " hr ago";
  int d = (m + 720) / 1440;
  return String(d) + (d == 1 ? " day ago" : " days ago");
}

void drawFooter() {
  // age line
  tft.fillRect(4, 197, 232, 39, BLACK);
  tft.setFont(&FreeSans12pt7b);
  tft.setTextSize(1);
  int age = ageMinutes();
  String a;
  uint16_t ac = C(170, 170, 170);
  if (cur.mgdl < 0) a = "waiting for data";
  else if (age < 0) a = "";
  else if (age < 1) a = "just now";
  else a = ageText(age);
  if (age > STALE_MIN) { a += " - STALE"; ac = C(255, 160, 0); }
  tft.setTextColor(ac);
  printCentered(a, 120, 214);
  // status line
  tft.setFont(&FreeSans9pt7b);
  String st = statusMsg;
  uint16_t sc = C(255, 90, 90);
  if (st.length() == 0 && rawAlert() == AL_URGLOW) st = "URGENT LOW";
  if (st.length() == 0 && snoozeActive() && rawAlert() != AL_NONE) { st = "alerts snoozed"; sc = C(150, 150, 150); }
  tft.setTextColor(sc);
  printCentered(st, 120, 232);
}

void drawAll() { drawHeader(); drawValue(); drawFooter(); }

void splash(const String &l1, const String &l2 = "", const String &l3 = "") {
  tft.fillScreen(BLACK);
  // color check bars: should read red, green, blue left-to-right
  tft.fillRect(60, 20, 40, 14, C(255, 0, 0));
  tft.fillRect(100, 20, 40, 14, C(0, 255, 0));
  tft.fillRect(140, 20, 40, 14, C(0, 0, 255));
  tft.setFont(&FreeSans12pt7b);
  tft.setTextSize(1);
  tft.setTextColor(C(255, 255, 255));
  printCentered("CGM Display", 120, 70);
  tft.setFont(&FreeSans9pt7b);
  tft.setTextColor(C(180, 180, 180));
  printCentered(l1, 120, 110);
  printCentered(l2, 120, 140);
  printCentered(l3, 120, 170);
}

void drawAll();
// Switch dimmed colors on or off when night starts or ends, and redraw.
void updateNightColors(bool force = false) {
  bool d = isNight() && cfg.nightColor < 100;
  if (d == dimNow && !force) return;
  dimNow = d;
  tft.fillScreen(BLACK);
  drawAll();
}

void applyBrightness() {
  if (blFlashing) return;
  int pct = isNight() ? cfg.brtNight : cfg.brtDay;
  if (pct != curBrightness) { setBacklight(pct); curBrightness = pct; }
}

// Runs every 500 ms: frame (and for urgent low, backlight) flashing.
void alertTick() {
  static uint32_t last = 0;
  static bool phase = false;
  static Alert shown = AL_NONE;
  if (millis() - last < 500) return;
  last = millis();
  phase = !phase;
  Alert a = currentAlert();
  if (a == AL_NONE) {
    if (shown != AL_NONE) {
      drawFrame(BLACK);
      drawFooter();
      blFlashing = false;
      curBrightness = -1;
    }
    shown = AL_NONE;
    return;
  }
  if (shown != a) drawFooter();
  shown = a;
  bool night = isNight();
  uint16_t fc = a == AL_URGLOW ? Full(255, 0, 0) : a == AL_LOW ? C(255, 90, 60)
              : a == AL_HIGH ? C(255, 200, 0) : C(150, 150, 150);
  bool blink = !night || a == AL_URGLOW;  // at night, low/high/stale show a steady frame
  drawFrame(blink && !phase ? BLACK : fc);
  bool flashBl = a == AL_URGLOW && (!night || cfg.alNightFlash);
  if (flashBl) { blFlashing = true; setBacklight(phase ? 100 : 15); }
  else if (blFlashing) { blFlashing = false; curBrightness = -1; }
}

// ---------------------------------------------------------------- LibreLinkUp
// Parse "M/D/YYYY h:mm:ss AM" (UTC "FactoryTimestamp") to epoch seconds.
static int64_t daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  int era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = y - era * 400;
  unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (int64_t)era * 146097 + (int)doe - 719468;
}
time_t parseLluTime(const char *s) {
  int mo, d, y, h, mi, se; char ap[4] = "";
  int n = sscanf(s, "%d/%d/%d %d:%d:%d %3s", &mo, &d, &y, &h, &mi, &se, ap);
  if (n < 6) return 0;
  if (n >= 7) {
    bool pm = (ap[0] == 'P' || ap[0] == 'p');
    if (h == 12) h = 0;
    if (pm) h += 12;
  }
  return (time_t)(daysFromCivil(y, mo, d) * 86400LL + h * 3600 + mi * 60 + se);
}

// One HTTPS request. Returns HTTP status (or <0 on transport/parse error). `parse`
// reads the response body straight off the stream and returns false on a bad body.
int lluHttp(bool post, const String &path, const String &body, std::function<bool(Stream &)> parse) {
  BearSSL::WiFiClientSecure client;
  client.setInsecure();  // see README: certificate is not validated
  client.setBufferSizes(RX_BUF, 1024);
  HTTPClient http;
  http.setTimeout(15000);
  http.setReuse(false);
  http.useHTTP10(true);  // no chunked encoding, so JSON can be parsed straight off the stream
  if (!http.begin(client, "https://" + lluHost + path)) { lastErr = "http.begin failed"; return -1; }
  http.addHeader("accept-encoding", "identity");
  http.addHeader("cache-control", "no-cache");
  http.addHeader("content-type", "application/json;charset=UTF-8");
  http.addHeader("product", "llu.android");
  http.addHeader("version", cfg.ver);
  if (token.length()) {
    http.addHeader("authorization", "Bearer " + token);
    http.addHeader("account-id", accountId);
  }
  int code = post ? http.POST(body) : http.GET();
  if (code > 0) {
    // Parse while reading instead of buffering the whole (multi-KB) response in a
    // String: on this chip a large String could fail to grow and arrive truncated.
    lastFetchMaxBlock = ESP.getMaxFreeBlockSize();
    if (!parse(http.getStream()) && code == 200) code = -2;
  } else {
    char eb[96] = "";
    client.getLastSSLError(eb, sizeof eb);
    lastErr = http.errorToString(code) + " " + eb;
  }
  http.end();
  return code;
}

int lluRequest(bool post, const String &path, const String &body, JsonDocument &out, JsonDocument &filter) {
  return lluHttp(post, path, body, [&](Stream &st) {
    DeserializationError e = deserializeJson(out, st, DeserializationOption::Filter(filter));
    if (e) { lastErr = String("JSON: ") + e.c_str(); return false; }
    return true;
  });
}

// Backfill the sparkline from LibreLinkUp's ~12 h graph. The response is large, so
// it is scanned a few bytes at a time for the two fields needed, never stored whole.
bool lluGraph() {
  if (patientId.isEmpty() || !timeValid()) return false;
  time_t cutoff = time(nullptr) - SPARK_SPAN - 600;
  int added = 0, seen = 0;
  int code = lluHttp(false, "/llu/connections/" + patientId + "/graph", "", [&](Stream &st) {
    st.setTimeout(5000);
    static const char KV[] = "\"ValueInMgPerDl\":";
    static const char KT[] = "\"FactoryTimestamp\":\"";
    const uint8_t LV = sizeof KV - 1, LT = sizeof KT - 1;
    uint8_t mv = 0, mt = 0;          // how much of each key matches so far
    int val = -1; time_t ts = 0;
    char tbuf[28]; uint8_t tn = 0;
    enum { SCAN, NUM, TIME } mode = SCAN;
    char buf[64];
    size_t n;
    while ((n = st.readBytes(buf, sizeof buf)) > 0) {
      for (size_t i = 0; i < n; i++) {
        char c = buf[i];
        if (mode == NUM) {
          if (c >= '0' && c <= '9') { val = (val < 0 ? 0 : val * 10) + (c - '0'); continue; }
          mode = SCAN;
        } else if (mode == TIME) {
          if (c != '"' && tn < sizeof tbuf - 1) { tbuf[tn++] = c; continue; }
          tbuf[tn] = 0; ts = parseLluTime(tbuf); mode = SCAN; continue;
        }
        if (c == '}' || c == '{') {
          if (val > 0 && ts) { seen++; if (ts > cutoff) { sparkAdd(ts, val); added++; } }
          val = -1; ts = 0;
        }
        mv = (c == KV[mv]) ? mv + 1 : (c == KV[0] ? 1 : 0);
        mt = (c == KT[mt]) ? mt + 1 : (c == KT[0] ? 1 : 0);
        if (mv == LV) { mode = NUM; val = -1; mv = 0; }
        if (mt == LT) { mode = TIME; tn = 0; mt = 0; }
      }
      yield();
    }
    return true;
  });
  if (code != 200) { if (lastErr.isEmpty()) lastErr = "HTTP " + String(code); return false; }
  (void)added;
  graphSeen = seen;
  return true;  // nothing in the last 3 h is fine: live readings fill it from here
}

String sha256hex(const String &s) {
  br_sha256_context ctx;
  br_sha256_init(&ctx);
  br_sha256_update(&ctx, s.c_str(), s.length());
  uint8_t out[32];
  br_sha256_out(&ctx, out);
  char hex[65];
  for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", out[i]);
  return String(hex);
}

bool lluLogin(int depth = 0) {
  token = ""; accountId = ""; tokenExp = 0;
  JsonDocument f;
  f["status"] = true;
  f["data"]["redirect"] = true;
  f["data"]["region"] = true;
  f["data"]["user"]["id"] = true;
  f["data"]["authTicket"]["token"] = true;
  f["data"]["authTicket"]["expires"] = true;
  f["data"]["step"]["type"] = true;
  JsonDocument body;
  body["email"] = cfg.email;
  body["password"] = cfg.pass;
  String b; serializeJson(body, b);
  JsonDocument out;
  int code = lluRequest(true, "/llu/auth/login", b, out, f);
  if (code == 429) { statusMsg = "Rate limited"; lastErr = "HTTP 429 from login"; failFatal = true; return false; }
  if (code != 200) { statusMsg = code < 0 ? "Network/TLS error" : "Login HTTP " + String(code); return false; }
  int status = out["status"] | -1;
  if (out["data"]["redirect"] | false) {
    String r = out["data"]["region"] | "";
    if (r.length() && depth < 2) {
      lluHost = "api-" + r + ".libreview.io";
      cfg.region = r;
      return lluLogin(depth + 1);
    }
  }
  if (status == 2) { statusMsg = "Bad email/password"; lastErr = "Login status 2"; failFatal = true; return false; }
  if (status == 920) { statusMsg = "Update app version"; lastErr = "Login status 920: API wants a newer 'version' header"; failFatal = true; return false; }
  const char *tk = out["data"]["authTicket"]["token"] | "";
  const char *uid = out["data"]["user"]["id"] | "";
  if (!*tk) {
    if (out["data"]["step"]["type"].is<const char *>()) {
      statusMsg = "Open LibreLinkUp app";
      lastErr = String("Login needs action in app: ") + (const char *)out["data"]["step"]["type"];
      failFatal = true;
    } else {
      statusMsg = "Login failed (" + String(status) + ")";
      lastErr = "Login status " + String(status);
    }
    return false;
  }
  token = tk;
  accountId = sha256hex(String(uid));
  tokenExp = (time_t)(out["data"]["authTicket"]["expires"] | 0L);
  return true;
}

bool lluFetch() {
  failFatal = false;
  if (cfg.email.isEmpty() || cfg.pass.isEmpty()) return false;
  if (lluHost.isEmpty()) lluHost = "api-" + cfg.region + ".libreview.io";
  if (token.isEmpty() || (tokenExp && timeValid() && time(nullptr) > tokenExp - 300)) {
    if (!lluLogin()) return false;
  }
  JsonDocument f;
  f["status"] = true;
  f["data"][0]["glucoseMeasurement"]["ValueInMgPerDl"] = true;
  f["data"][0]["glucoseMeasurement"]["Value"] = true;
  f["data"][0]["glucoseMeasurement"]["TrendArrow"] = true;
  f["data"][0]["glucoseMeasurement"]["FactoryTimestamp"] = true;
  f["data"][0]["patientId"] = true;
  JsonDocument out;
  int code = lluRequest(false, "/llu/connections", "", out, f);
  if (code == 401 || code == 403) {  // token rejected: log in again next round
    token = "";
    statusMsg = "Re-authenticating";
    return false;
  }
  if (code == 429) { statusMsg = "Rate limited"; failFatal = true; return false; }
  if (code != 200) { statusMsg = code < 0 ? "Network/TLS error" : "Data HTTP " + String(code); return false; }
  JsonArray arr = out["data"].as<JsonArray>();
  if (arr.isNull() || arr.size() == 0) {
    statusMsg = "No LibreLinkUp connection";
    lastErr = "connections list empty: invite this account in LibreLink > Connected apps";
    failFatal = true;
    return false;
  }
  JsonObject gm = arr[0]["glucoseMeasurement"];
  if (gm.isNull()) { statusMsg = "No reading yet"; lastErr = "glucoseMeasurement missing"; failFatal = true; return false; }
  int v = gm["ValueInMgPerDl"] | -1;
  if (v < 0) v = gm["Value"] | -1;
  if (v < 0) { statusMsg = "Bad reading"; failFatal = true; return false; }
  cur.mgdl = v;
  cur.trend = gm["TrendArrow"] | 0;
  time_t t = parseLluTime(gm["FactoryTimestamp"] | "");
  if (t) cur.ts = t;
  histAdd(cur.ts, cur.mgdl);
  sparkAdd(cur.ts, cur.mgdl);
  patientId = (const char *)(arr[0]["patientId"] | "");
  statusMsg = "";
  lastErr = "";
  if (!sparkFilled && sparkFillTries < 3) {
    sparkFillTries++;
    lastErr = "";
    sparkFilled = lluGraph();
    if (!sparkFilled) lastErr = "graph backfill failed: " + lastErr;
  }
  return true;
}

// ---------------------------------------------------------------- web UI
String esc(const String &s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '&') o += "&amp;"; else if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;"; else if (c == '"') o += "&quot;";
    else if (c == '\'') o += "&#39;"; else o += c;
  }
  return o;
}
// Thresholds are stored in mg/dL but shown/edited in the chosen unit.
String toDisp(int mg) { return cfg.mmol ? String(mg / MGDL_PER_MMOL, 1) : String(mg); }
int fromDisp(const String &s) { return cfg.mmol ? (int)lroundf(s.toFloat() * MGDL_PER_MMOL) : (int)s.toInt(); }

const char *rangeName(int v) {
  if (v < 0) return "none";
  if (v < cfg.urgLow) return "ulow";
  if (v < cfg.low) return "low";
  if (v > cfg.high + 70) return "vhigh";
  if (v > cfg.high) return "high";
  return "in";
}

// Shared by /api/glucose and the settings page's live card.
String glucoseJson() {
  JsonDocument d;
  if (cur.mgdl >= 0) {
    d["mgdl"] = cur.mgdl;
    d["mmol"] = roundf(cur.mgdl / MGDL_PER_MMOL * 10) / 10.0;
    d["display"] = fmtValue(cur.mgdl);
    d["trend"] = cur.trend;
    d["trend_text"] = trendText(cur.trend);
    if (cur.ts) d["timestamp"] = (long)cur.ts;
    int a = ageMinutes();
    if (a >= 0) d["age_min"] = a;
    d["stale"] = a > STALE_MIN;
    int dl;
    if (deltaMg(dl)) { d["delta_mgdl"] = dl; d["delta_display"] = fmtDelta(dl); }
  } else {
    d["mgdl"] = nullptr;
  }
  d["range"] = rangeName(cur.mgdl);
  d["units"] = unitLabel();
  d["status"] = statusMsg.length() ? statusMsg : String("OK");
  if (lastErr.length()) d["error"] = lastErr;
  d["alert"] = alertName(rawAlert());
  d["snoozed"] = snoozeActive();
  if (snoozeActive()) d["snooze_min"] = (snoozeUntil - millis()) / 60000 + 1;
  String s; serializeJson(d, s);
  return s;
}

const char APP_CSS[] PROGMEM = R"CSS(@charset "UTF-8";
:root{--bg:#0e1013;--card:#171a1f;--line:#262b33;--fg:#e8eaed;--mut:#8b929c;--acc:#4f9dff;--ok:#3ccf6e;--warn:#ffc400;--hi:#ff8a00;--low:#ff6a4d;--ulow:#ff3b3b}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);font:15px/1.45 -apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,sans-serif;-webkit-text-size-adjust:100%}
main{max-width:520px;margin:0 auto;padding:16px 16px 100px}
h1{font-size:18px;margin:4px 2px 14px;display:flex;justify-content:space-between;align-items:baseline}
h1 small{font-weight:400;color:var(--mut);font-size:13px}
.card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:16px;margin-bottom:14px}
.card h2{font-size:12px;text-transform:uppercase;letter-spacing:.07em;color:var(--mut);margin:0 0 10px;font-weight:600}
.now{display:flex;align-items:center;gap:14px}
.val{font-size:68px;font-weight:700;line-height:1;font-variant-numeric:tabular-nums;letter-spacing:-.02em}
.unit{font-size:15px;color:var(--mut);align-self:flex-end;margin-bottom:8px}
.arrow{font-size:44px;line-height:1;margin-left:auto}
.meta{color:var(--mut);font-size:14px;margin-top:8px}
.r-in{color:var(--ok)}.r-high{color:var(--warn)}.r-vhigh{color:var(--hi)}.r-low{color:var(--low)}.r-ulow{color:var(--ulow)}.r-none{color:var(--mut)}
.pills{display:flex;gap:6px;flex-wrap:wrap;margin-top:10px}
.pill{font-size:12px;padding:3px 10px;border-radius:99px;background:#232831;color:var(--mut)}
.pill.ok{background:rgba(60,207,110,.14);color:var(--ok)}.pill.bad{background:rgba(255,59,59,.16);color:var(--ulow)}.pill.warn{background:rgba(255,196,0,.14);color:var(--warn)}
.snz{display:grid;grid-template-columns:repeat(4,1fr);gap:6px;margin-top:14px;padding-top:12px;border-top:1px solid var(--line)}
.snz span{grid-column:1/-1;color:var(--mut);font-size:13px}
.snz #cx{grid-column:1/-1}
button,.btn{font:inherit;font-size:14px;border:1px solid var(--line);background:#20252d;color:var(--fg);border-radius:9px;padding:7px 12px;cursor:pointer;text-decoration:none;display:inline-block}
button:active,.btn:active{background:#2a3039}
.primary{background:var(--acc)!important;border-color:var(--acc)!important;color:#fff!important;font-weight:600;font-size:16px!important;padding:12px 18px!important;width:100%;box-shadow:0 6px 20px rgba(0,0,0,.4)}
.row{display:flex;justify-content:space-between;align-items:center;gap:12px;padding:11px 0;border-top:1px solid var(--line)}
.row:first-of-type{border-top:0;padding-top:2px}
.row>span{flex:1}
.hint{display:block;color:var(--mut);font-size:12px}
input[type=text],input[type=email],input[type=password],input[type=number],select{font:inherit;background:#0f1216;color:var(--fg);border:1px solid var(--line);border-radius:8px;padding:8px 10px;width:100%}
input:focus,select:focus{outline:none;border-color:var(--acc)}
.row input[type=number],.row select{width:auto;min-width:84px}
.row input.wide{width:180px}
.grid3{display:grid;grid-template-columns:repeat(3,1fr);gap:10px;margin-top:12px}
.grid3 label,.stack label{display:block;font-size:12px;color:var(--mut);margin-bottom:4px}
.stack label{margin-top:10px}.stack label:first-child{margin-top:0}
.sw{position:relative;width:46px;height:28px;flex:none}
.sw input{position:absolute;opacity:0;width:100%;height:100%;margin:0;cursor:pointer;z-index:1}
.sw i{position:absolute;inset:0;background:#2c323c;border-radius:99px;transition:.2s}
.sw i:before{content:"";position:absolute;width:22px;height:22px;left:3px;top:3px;background:#fff;border-radius:50%;transition:.2s}
.sw input:checked+i{background:var(--acc)}
.sw input:checked+i:before{transform:translateX(18px)}
.rng{display:flex;align-items:center;gap:8px}
.rng{color:var(--mut);font-size:13px}
input[type=range]{width:120px;accent-color:var(--acc)}
.rng input[type=number]{width:58px;min-width:0;text-align:right;padding:6px 8px}
.seg{display:inline-flex;border:1px solid var(--line);border-radius:9px;overflow:hidden}
.seg input{display:none}
.seg label{padding:6px 12px;cursor:pointer;color:var(--mut);font-size:14px}
.seg input:checked+label{background:var(--acc);color:#fff}
.hours{display:flex;align-items:center;gap:6px;color:var(--mut);font-size:13px}
details>summary{cursor:pointer;color:var(--mut);font-size:12px;text-transform:uppercase;letter-spacing:.07em;font-weight:600;list-style:none}
details>summary::-webkit-details-marker{display:none}
details>summary::after{content:" \25B8"}details[open]>summary::after{content:" \25BE"}
details[open]>summary{margin-bottom:10px}
.note{color:var(--mut);font-size:12px;margin:10px 0 0}
.bar{position:fixed;left:0;right:0;bottom:0;padding:14px 16px calc(14px + env(safe-area-inset-bottom));background:linear-gradient(rgba(14,16,19,0),var(--bg) 35%)}
.bar div{max-width:520px;margin:0 auto}
.links{display:flex;gap:8px;flex-wrap:wrap}
.foot{color:var(--mut);font-size:12px;margin-top:12px;line-height:1.7}
.foot a{color:var(--acc);text-decoration:none}
.err{color:var(--low);font-size:13px;margin-top:6px}
.nets{display:flex;flex-direction:column;gap:6px;margin-bottom:6px}
.net{display:flex;align-items:center;gap:10px;width:100%;text-align:left;padding:12px!important;font-size:15px!important}
.net b{flex:1;font-weight:500;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.net.sel{border-color:var(--acc);background:rgba(79,157,255,.12)}
.net .lk{font-size:12px;opacity:.7}
.sig{display:inline-flex;align-items:flex-end;gap:2px;height:14px}
.sig i{width:4px;background:#3a414c;border-radius:1px}.sig i.on{background:var(--fg)}
.sig i:nth-child(1){height:4px}.sig i:nth-child(2){height:7px}.sig i:nth-child(3){height:10px}.sig i:nth-child(4){height:14px}
.pw{display:flex;gap:8px;align-items:center}.pw input{flex:1}
.pw label{display:flex!important;gap:5px;align-items:center;margin:0!important;white-space:nowrap}
.note{color:var(--mut);font-size:13px}
.steps{margin:8px 0 0;padding-left:20px}.steps li{margin:6px 0}
)CSS";

const char PAGE_HEAD[] PROGMEM =
  "<!doctype html><html lang=en><meta charset=utf-8>"
  "<meta name=viewport content='width=device-width,initial-scale=1'><meta name=color-scheme content=dark>"
  "<title>CGM Display</title><link rel=stylesheet href='/app.css?v=" FW_BUILD "'><main>";

const char PAGE_JS[] PROGMEM = R"JS(<script>
const AR=['','↓','↘','→','↗','↑'];
const $=i=>document.getElementById(i);
function render(d){
  const c='r-'+(d.mgdl==null||d.stale?'none':d.range);
  $('v').className='val '+c;$('a').className='arrow '+c;
  $('v').textContent=d.mgdl==null?'--':d.display;
  $('u').textContent=d.units;
  $('a').textContent=d.mgdl==null?'':(AR[d.trend]||'');
  const m=[];
  if(d.mgdl!=null){m.push(d.trend_text);
    if(d.delta_display!=null)m.push(d.delta_display+' in 5 min');
    if(d.age_min!=null){const a=d.age_min;let t;if(a<1)t='just now';else if(a<60)t=a+' min ago';else if(a<1410)t=Math.floor((a+30)/60)+' hr ago';else{const n=Math.floor((a+720)/1440);t=n+(n==1?' day ago':' days ago');}m.push(t);}}
  else m.push('waiting for the first reading');
  $('m').textContent=m.join(' · ');
  const p=[];
  p.push(d.status=='OK'?'<span class="pill ok">Connected</span>':'<span class="pill bad">'+esc(d.status)+'</span>');
  const al={urgent_low:['bad','Urgent low'],low:['bad','Low'],high:['warn','High'],stale:['warn','No recent data']}[d.alert];
  if(al)p.push('<span class="pill '+al[0]+'">'+al[1]+(d.snoozed?' · snoozed '+d.snooze_min+' min':'')+'</span>');
  else if(d.snoozed)p.push('<span class="pill">Alerts snoozed '+d.snooze_min+' min</span>');
  $('p').innerHTML=p.join('');
  $('e').textContent=d.status!='OK'&&d.error?d.error:'';
  $('cx').style.display=d.snoozed?'':'none';
}
function esc(s){return String(s).replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]))}
function poll(){fetch('/api/glucose').then(r=>r.json()).then(render).catch(()=>{})}
document.querySelectorAll('.rng').forEach(g=>{const r=g.children[0],n=g.children[1];
  r.oninput=()=>n.value=r.value;
  n.oninput=()=>{const v=Math.round(+n.value);if(v>=1&&v<=100)r.value=v};
  n.onchange=()=>{let v=Math.round(+n.value)||1;v=Math.min(100,Math.max(1,v));n.value=v;r.value=v}});
render(D0);setInterval(poll,30000);
</script>)JS";

// Chunked page writer: keeps RAM use low (the page is several KB).
struct PageOut {
  String buf;
  void begin() {
    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, "text/html; charset=utf-8", "");
    buf.reserve(1100);
  }
  PageOut &operator<<(const String &s) { buf += s; if (buf.length() > 1000) flush(); return *this; }
  PageOut &operator<<(const char *s) { buf += s; if (buf.length() > 1000) flush(); return *this; }
  void P(PGM_P s) { flush(); server.sendContent_P(s); }
  void flush() { if (buf.length()) { server.sendContent(buf); buf = ""; } }
  void end() { flush(); server.sendContent(""); }
};

// Time zones: "#Group" lines, then "Name|POSIX TZ|IANA names" (the IANA names let
// the page pick the phone's own zone). Kept in flash.
const char TZ_LIST[] PROGMEM = R"TZ(#North America
US Eastern (New York)|EST5EDT,M3.2.0,M11.1.0|America/New_York America/Detroit America/Toronto America/Indiana/Indianapolis America/Kentucky/Louisville
US Central (Chicago)|CST6CDT,M3.2.0,M11.1.0|America/Chicago America/Winnipeg America/Indiana/Knox America/Menominee
US Mountain (Denver)|MST7MDT,M3.2.0,M11.1.0|America/Denver America/Edmonton America/Boise
US Arizona (Phoenix)|MST7|America/Phoenix
US Pacific (Los Angeles)|PST8PDT,M3.2.0,M11.1.0|America/Los_Angeles America/Vancouver
Alaska (Anchorage)|AKST9AKDT,M3.2.0,M11.1.0|America/Anchorage America/Juneau
Hawaii (Honolulu)|HST10|Pacific/Honolulu
Atlantic (Halifax)|AST4ADT,M3.2.0,M11.1.0|America/Halifax
Newfoundland (St. John's)|NST3:30NDT,M3.2.0,M11.1.0|America/St_Johns
Puerto Rico|AST4|America/Puerto_Rico
Mexico City|CST6|America/Mexico_City America/Monterrey
#South America
Bogota, Lima|<-05>5|America/Bogota America/Lima
Santiago|<-04>4<-03>,M9.1.6/24,M4.1.6/24|America/Santiago
Sao Paulo, Buenos Aires|<-03>3|America/Sao_Paulo America/Argentina/Buenos_Aires America/Montevideo
#Europe and Africa
UTC|UTC0|UTC Etc/UTC
UK (London)|GMT0BST,M3.5.0/1,M10.5.0|Europe/London
Ireland (Dublin)|IST-1GMT0,M10.5.0,M3.5.0/1|Europe/Dublin
Portugal (Lisbon)|WET0WEST,M3.5.0/1,M10.5.0|Europe/Lisbon Atlantic/Canary
Central Europe (Paris, Berlin)|CET-1CEST,M3.5.0,M10.5.0/3|Europe/Paris Europe/Berlin Europe/Madrid Europe/Rome Europe/Amsterdam Europe/Brussels Europe/Vienna Europe/Zurich Europe/Stockholm Europe/Oslo Europe/Copenhagen Europe/Warsaw Europe/Prague Europe/Budapest
Eastern Europe (Athens, Helsinki)|EET-2EEST,M3.5.0/3,M10.5.0/4|Europe/Athens Europe/Helsinki Europe/Kyiv Europe/Kiev Europe/Bucharest Europe/Sofia Europe/Riga Europe/Vilnius Europe/Tallinn
Istanbul|<+03>-3|Europe/Istanbul
Moscow|MSK-3|Europe/Moscow
Israel (Jerusalem)|IST-2IDT,M3.4.4/26,M10.5.0|Asia/Jerusalem
Cairo|EET-2EEST,M4.5.5/0,M10.5.4/24|Africa/Cairo
Lagos|WAT-1|Africa/Lagos
Johannesburg|SAST-2|Africa/Johannesburg
Nairobi|EAT-3|Africa/Nairobi
#Asia and Pacific
Dubai|<+04>-4|Asia/Dubai
Pakistan (Karachi)|PKT-5|Asia/Karachi
India|IST-5:30|Asia/Kolkata Asia/Calcutta
Bangkok, Jakarta|<+07>-7|Asia/Bangkok Asia/Jakarta Asia/Ho_Chi_Minh
Singapore, Kuala Lumpur|<+08>-8|Asia/Singapore Asia/Kuala_Lumpur
China, Hong Kong, Taiwan|CST-8|Asia/Shanghai Asia/Hong_Kong Asia/Taipei
Philippines (Manila)|PST-8|Asia/Manila
Japan (Tokyo)|JST-9|Asia/Tokyo
Korea (Seoul)|KST-9|Asia/Seoul
Australia Western (Perth)|AWST-8|Australia/Perth
Australia Central (Adelaide)|ACST-9:30ACDT,M10.1.0,M4.1.0/3|Australia/Adelaide
Australia Northern (Darwin)|ACST-9:30|Australia/Darwin
Australia Queensland (Brisbane)|AEST-10|Australia/Brisbane
Australia Eastern (Sydney, Melbourne)|AEST-10AEDT,M10.1.0,M4.1.0/3|Australia/Sydney Australia/Melbourne Australia/Hobart Australia/Canberra
New Zealand (Auckland)|NZST-12NZDT,M9.5.0,M4.1.0/3|Pacific/Auckland
)TZ";

// ---- time zone
String tzActive;        // POSIX string in use now
String tzAutoName;      // what Automatic found, e.g. "America/Chicago (US Central)"
String tzAutoErr;
uint32_t tzNextLookup = 0;

void applyTz(const String &posix) {
  if (posix == tzActive) return;
  tzActive = posix;
  configTime(tzActive.c_str(), "pool.ntp.org", "time.google.com");
}

// Find an IANA name in TZ_LIST. Fills POSIX string and label; false if not listed.
bool tzFromIana(const String &iana, String &posix, String &label) {
  char line[256];
  const char *p = TZ_LIST;
  while (pgm_read_byte(p)) {
    size_t n = 0; char c;
    while ((c = pgm_read_byte(p)) && c != '\n') { if (n < sizeof line - 1) line[n++] = c; p++; }
    if (c) p++;
    line[n] = 0;
    if (!n || line[0] == '#') continue;
    char *a = strchr(line, '|'); if (!a) continue; *a++ = 0;
    char *b = strchr(a, '|'); if (!b) continue; *b++ = 0;
    for (char *t = strtok(b, " "); t; t = strtok(nullptr, " ")) {
      if (iana == t) { posix = a; label = line; return true; }
    }
  }
  return false;
}

// Automatic time zone: ask ip-api.com (plain HTTP, small reply) where this network
// is. A listed zone gets its full daylight-saving rules; any other zone gets its
// current UTC offset, refreshed every 6 hours so a DST change is picked up.
bool tzLookup() {
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(8000);
  if (!http.begin(client, "http://ip-api.com/json/?fields=status,timezone,offset")) { tzAutoErr = "lookup failed"; return false; }
  int code = http.GET();
  if (code != 200) { tzAutoErr = "lookup HTTP " + String(code); http.end(); return false; }
  JsonDocument d;
  DeserializationError e = deserializeJson(d, http.getStream());
  http.end();
  if (e || String((const char *)(d["status"] | "")) != "success") { tzAutoErr = "lookup gave no time zone"; return false; }
  String iana = d["timezone"] | "";
  long off = d["offset"] | 0L;  // seconds east of UTC, now
  String posix, label;
  if (tzFromIana(iana, posix, label)) {
    tzAutoName = iana + " (" + label + ")";
  } else {
    long m = labs(off) / 60;
    char nm[12], ps[12];
    snprintf(nm, sizeof nm, "<%c%02ld%02ld>", off < 0 ? '-' : '+', m / 60, m % 60);
    if (m % 60) snprintf(ps, sizeof ps, "%c%ld:%02ld", off < 0 ? '+' : '-', m / 60, m % 60);
    else snprintf(ps, sizeof ps, "%c%ld", off < 0 ? '+' : '-', m / 60);
    if (off == 0) strcpy(ps, "0");
    posix = String(nm) + ps;
    tzAutoName = iana + " (UTC" + String(nm).substring(1, 4) + ":" + String(nm).substring(4, 6) + ")";
  }
  tzAutoErr = "";
  applyTz(posix);
  return true;
}

void tzService() {
  if (!cfg.tzAuto) { applyTz(cfg.tz); return; }
  if (WiFi.status() != WL_CONNECTED || (int32_t)(millis() - tzNextLookup) < 0) return;
  bool ok = tzLookup();
  tzNextLookup = millis() + (ok ? 6UL * 3600000UL : 600000UL);
  if (!ok && tzActive.isEmpty()) applyTz(cfg.tz);  // until a lookup works
}

const char TZ_CUSTOM[] PROGMEM = "<div><label>Daylight saving</label><select id=tzr><option value=''>None"
  "<option value='M3.2.0,M11.1.0'>North America<option value=eu>Europe"
  "<option value='M10.1.0,M4.1.0/3'>Australia (south-east)<option value='M9.5.0,M4.1.0/3'>New Zealand</select></div></div>"
  "<label class=hint style='margin-top:8px'>POSIX TZ string (filled in for you)</label>";

const char TZ_JS[] PROGMEM = R"JS(<script>(()=>{const s=document.getElementById('tzs'),t=document.getElementById('tz'),c=document.getElementById('tzc'),o=document.getElementById('tzo'),r=document.getElementById('tzr');
const nm=m=>{const a=Math.abs(m),h=Math.floor(a/60),mm=a%60;return '<'+(m<0?'-':'+')+String(h).padStart(2,'0')+(mm?String(mm).padStart(2,'0'):'')+'>'};
const px=m=>{const a=Math.abs(m),h=Math.floor(a/60),mm=a%60;return m==0?'0':(m>0?'-':'')+h+(mm?':'+String(mm).padStart(2,'0'):'')};
const build=()=>{if(o.value==='')return;const m=+o.value,R=r.value;let v=nm(m)+px(m);
if(R){let rule=R;if(R=='eu'){const h=m/60;rule='M3.5.0/'+(1+h)+',M10.5.0/'+(2+h)}v+=nm(m+60)+','+rule}t.value=v};
const sync=()=>{const k=s.value;c.hidden=k!='custom';if(k!='custom'&&k!='auto')t.value=k};
s.onchange=sync;o.onchange=build;r.onchange=build;sync();})()</script>)JS";

void tzControl(PageOut &o) {
  String hint = "Daylight saving time switches automatically.";
  if (cfg.tzAuto) hint = tzAutoName.length() ? "Found: " + esc(tzAutoName) : tzAutoErr.length() ? "Not found yet (" + esc(tzAutoErr) + ")" : "Looking it up...";
  o << "<div class=row><span>Time zone<span class=hint>" + hint + "</span></span></div>"
       "<select name=tzsel id=tzs style='width:100%'>";
  o << String("<option value=auto") + (cfg.tzAuto ? " selected>" : ">") + "Automatic (from your internet location)";
  bool matched = cfg.tzAuto;
  String opts;
  char line[256];
  const char *p = TZ_LIST;
  bool inGroup = false;
  while (pgm_read_byte(p)) {
    size_t n = 0;
    char c;
    while ((c = pgm_read_byte(p)) && c != '\n') { if (n < sizeof line - 1) line[n++] = c; p++; }
    if (c) p++;
    line[n] = 0;
    if (!n) continue;
    if (line[0] == '#') {
      opts += String(inGroup ? "</optgroup>" : "") + "<optgroup label='" + (line + 1) + "'>";
      inGroup = true;
    } else {
      char *a = strchr(line, '|'); if (!a) continue; *a++ = 0;
      char *b = strchr(a, '|'); if (!b) continue; *b = 0;
      bool sel = !matched && cfg.tz == a;
      if (sel) matched = true;
      opts += "<option value='" + esc(a) + "'" + (sel ? " selected>" : ">") + line;
    }
    if (opts.length() > 900) { o << opts; opts = ""; }
  }
  if (inGroup) opts += "</optgroup>";
  opts += String("<option value=custom") + (matched ? ">" : " selected>") + "Other: UTC offset";
  o << opts;
  // custom: offset + daylight-saving rule build the POSIX string; it can also be edited
  String offs = "<option value=''>Offset";
  static const int16_t OFF[] = {-720,-660,-600,-570,-540,-480,-420,-360,-300,-240,-210,-180,-120,-60,0,60,120,180,210,240,270,300,330,345,360,390,420,480,525,540,570,600,630,660,720,765,780,840};
  for (int16_t m : OFF) {
    char b[16]; snprintf(b, sizeof b, "UTC%c%d:%02d", m < 0 ? '-' : '+', abs(m) / 60, abs(m) % 60);
    offs += "<option value=" + String(m) + ">" + b;
  }
  o << "</select><div id=tzc" + String(matched ? " hidden" : "") + " style='margin-top:8px'><div class=grid3 style='grid-template-columns:1fr 1fr'>"
       "<div><label>UTC offset (standard time)</label><select id=tzo>" + offs + "</select></div>";
  o.P(TZ_CUSTOM);
  o << "<input type=text name=tz id=tz value='" + esc(cfg.tz) + "'></div>";
  o.P(TZ_JS);
}

String sw(const char *name, bool on) {
  return String("<label class=sw><input type=checkbox name=") + name + " value=1" + (on ? " checked" : "") + "><i></i></label>";
}
String row(const String &title, const String &hint, const String &control) {
  String s = "<div class=row><span>" + title;
  if (hint.length()) s += "<span class=hint>" + hint + "</span>";
  return s + "</span>" + control + "</div>";
}
String hourOpts(int sel) {
  String s;
  for (int h = 0; h < 24; h++) {
    int h12 = h % 12 == 0 ? 12 : h % 12;
    s += "<option value=" + String(h) + (h == sel ? " selected>" : ">") + String(h12) + (h < 12 ? " AM" : " PM");
  }
  return s;
}
// Slider plus a number box (tap to type an exact value). Only the box is submitted.
String rangeCtl(const char *name, int v, int lo = 1) {
  String m = String(lo);
  return String("<span class=rng><input type=range min=") + m + " max=100 step=1 value=" + String(v) +
         "><input type=number inputmode=numeric min=" + m + " max=100 step=1 name=" + name + " value=" + String(v) + ">%</span>";
}

void handleRoot() {
  PageOut o;
  o.begin();
  o.P(PAGE_HEAD);
  o << "<h1>CGM Display <small>" HOSTNAME ".local</small></h1>";

  // live reading
  o << "<div class=card><div class=now><div id=v class=val></div><div id=u class=unit></div><div id=a class=arrow></div></div>"
       "<div id=m class=meta></div><div id=p class=pills></div><div id=e class=err></div>"
       "<form method=post action=/snooze class=snz><span>Snooze alerts</span>"
       "<button name=m value=15>15 min</button><button name=m value=30>30 min</button>"
       "<button name=m value=60>1 hr</button><button name=m value=120>2 hr</button>"
       "<button id=cx name=m value=0>Cancel</button></form></div>";

  o << "<form method=post action=/save>";

  // ranges & units
  String u = cfg.mmol ? "mmol/L" : "mg/dL";
  o << "<div class=card><h2>Ranges &amp; units</h2>";
  o << row("Units", "",
           String("<span class=seg><input type=radio name=units id=u1 value=mgdl") + (cfg.mmol ? "" : " checked") +
           "><label for=u1>mg/dL</label><input type=radio name=units id=u2 value=mmol" + (cfg.mmol ? " checked" : "") +
           "><label for=u2>mmol/L</label></span>");
  o << "<div class=grid3>";
  o << "<div><label>Urgent low</label><input type=number step=any name=urgLow value='" + toDisp(cfg.urgLow) + "'></div>";
  o << "<div><label>Low</label><input type=number step=any name=low value='" + toDisp(cfg.low) + "'></div>";
  o << "<div><label>High</label><input type=number step=any name=high value='" + toDisp(cfg.high) + "'></div>";
  o << "</div><p class=note>In " + u + ". Changing units converts these when you save.</p></div>";

  // alerts
  o << "<div class=card><h2>Alerts on the display</h2>";
  o << row("Urgent low", "Flash the screen and backlight", sw("alUrgLow", cfg.alUrgLow));
  o << row("Urgent low at night", "Flash the backlight at night too", sw("alNightFlash", cfg.alNightFlash));
  o << row("Low", "Flashing frame", sw("alLow", cfg.alLow));
  o << row("High", "Flashing frame", sw("alHigh", cfg.alHigh));
  o << row("No recent data", "No reading for 15 min", sw("alStale", cfg.alStale));
  o << "<p class=note>At night, low/high/no-data show a steady frame instead of flashing. Urgent low can only be "
       "snoozed for 15 min. This display does not replace the alarms in your Libre app.</p></div>";

  // screen
  o << "<div class=card><h2>Screen</h2>";
  {
    static const char *const BL[] = {"Trend and change", "Sparkline (3 hours)", "Alternate every 10 s"};
    String opt;
    for (int i = 0; i < 3; i++) opt += "<option value=" + String(i) + (cfg.below == i ? " selected>" : ">") + BL[i];
    o << row("Below the number", "", "<select name=below>" + opt + "</select>");
  }
  o << row("Day brightness", "", rangeCtl("brtDay", cfg.brtDay));
  o << row("Night brightness", "", rangeCtl("brtNight", cfg.brtNight));
  o << row("Night colors", "Lower is closer to black", rangeCtl("nightColor", cfg.nightColor, 5));
  o << row("Night hours", "",
           "<span class=hours><select name=nightStart>" + hourOpts(cfg.nightStart) + "</select>to<select name=nightEnd>" +
           hourOpts(cfg.nightEnd) + "</select></span>");
  tzControl(o);
  o << "</div>";

  // account
  o << "<div class=card><h2>LibreLinkUp account</h2><div class=stack>"
       "<label>Follower account email</label><input type=email name=email autocomplete=username value='" + esc(cfg.email) + "'>"
       "<label>Password</label><input type=password name=pass autocomplete=current-password placeholder='" +
       String(cfg.pass.length() ? "Saved - leave blank to keep" : "Not set") + "'></div></div>";

  // advanced
  static const char *const REGIONS[] = {"us", "eu", "eu2", "de", "fr", "jp", "ap", "au", "ae", "ca", "la", "ru"};
  String reg;
  bool found = false;
  for (const char *r : REGIONS) {
    bool sel = cfg.region == r;
    found |= sel;
    reg += String("<option") + (sel ? " selected>" : ">") + r;
  }
  if (!found) reg += "<option selected>" + esc(cfg.region);
  static const char *const ROT[] = {"0°", "90°", "180°", "270°"};
  String rot;
  for (int i = 0; i < 4; i++) rot += "<option value=" + String(i) + (cfg.rotation == i ? " selected>" : ">") + ROT[i];
  o << "<div class=card><details><summary>Advanced</summary>";
  o << row("Region", "LibreLinkUp server", "<select name=region>" + reg + "</select>");
  o << row("Check every", "Seconds, minimum 30",
           "<input type=number name=interval min=30 value=" + String(cfg.interval) + ">");
  o << row("App version", "Header sent to LibreLinkUp", "<input class=wide type=text name=ver value='" + esc(cfg.ver) + "'>");
  o << row("Rotation", "", "<select name=rotation>" + rot + "</select>");
  o << row("Swap red/blue", "If colors look wrong", sw("swapRB", cfg.swapRB));
  o << row("Invert backlight", "If the screen is dark at high brightness", sw("blInvert", cfg.blInvert));
  o << "</details></div>";

  o << "<div class=bar><div><button class=primary>Save settings</button></div></div></form>";

  // device
  o << "<div class=card><h2>Device</h2><div class=links>"
       "<a class=btn href=/update>Firmware update</a>"
       "<a class=btn href=/reboot onclick=\"return confirm('Restart the display?')\">Restart</a>"
       "<a class=btn href=/forgetwifi onclick=\"return confirm('Forget WiFi and go back to setup mode?')\">Forget WiFi</a></div>"
       "<div class=foot>Firmware " FW_VERSION " (" + esc(FW_BUILD) + ") &middot; " + WiFi.localIP().toString() +
       " &middot; WiFi " + String(WiFi.RSSI()) + " dBm &middot; " + String(ESP.getFreeHeap() / 1024) + " KB free<br>"
       "<a href=/api/glucose>/api/glucose</a> &middot; <a href=/info>/info</a></div></div></main>";

  o << "<script>const D0=" + glucoseJson() + ";</script>";
  o.P(PAGE_JS);
  o.end();
}

void handleSave() {
  if (server.hasArg("email")) cfg.email = server.arg("email");
  if (server.arg("pass").length()) cfg.pass = server.arg("pass");
  cfg.region = server.arg("region"); cfg.region.trim(); cfg.region.toLowerCase();
  if (cfg.region.isEmpty()) cfg.region = "us";
  cfg.ver = server.arg("ver"); if (cfg.ver.isEmpty()) cfg.ver = "4.16.0";
  cfg.interval = max(30, (int)server.arg("interval").toInt());
  // thresholds were shown in the *current* unit, so parse them before switching units
  cfg.urgLow = constrain(fromDisp(server.arg("urgLow")), 40, 120);
  cfg.low = constrain(fromDisp(server.arg("low")), 40, 200);
  cfg.high = constrain(fromDisp(server.arg("high")), 100, 400);
  cfg.mmol = server.arg("units") == "mmol";
  cfg.brtDay = constrain(server.arg("brtDay").toInt(), 1, 100);  // 0 would turn the screen off
  cfg.brtNight = constrain(server.arg("brtNight").toInt(), 1, 100);
  if (server.hasArg("below")) cfg.below = constrain(server.arg("below").toInt(), 0, 2);
  if (server.hasArg("nightColor")) cfg.nightColor = constrain(server.arg("nightColor").toInt(), 5, 100);
  cfg.nightStart = constrain(server.arg("nightStart").toInt(), 0, 23);
  cfg.nightEnd = constrain(server.arg("nightEnd").toInt(), 0, 23);
  cfg.rotation = constrain(server.arg("rotation").toInt(), 0, 3);
  if (server.hasArg("tzsel")) {
    cfg.tzAuto = server.arg("tzsel") == "auto";
    if (!cfg.tzAuto) { cfg.tz = server.arg("tz"); cfg.tz.trim(); }
  } else if (server.hasArg("tz")) cfg.tz = server.arg("tz");
  if (cfg.tz.isEmpty()) cfg.tz = "CST6CDT,M3.2.0,M11.1.0";
  cfg.swapRB = server.hasArg("swapRB");
  cfg.blInvert = server.hasArg("blInvert");
  cfg.alUrgLow = server.hasArg("alUrgLow");
  cfg.alNightFlash = server.hasArg("alNightFlash");
  cfg.alLow = server.hasArg("alLow");
  cfg.alHigh = server.hasArg("alHigh");
  cfg.alStale = server.hasArg("alStale");
  bool ok = saveCfg();
  server.sendHeader("Location", "/");
  server.send(303);
  // apply
  lluHost = ""; token = ""; statusMsg = ""; curBrightness = -1;
  tzNextLookup = millis();  // Automatic: look up again now
  if (!cfg.tzAuto) applyTz(cfg.tz);
  tft.setRotation(cfg.rotation);
  tft.fillScreen(BLACK);
  if (!ok) { statusMsg = "Save failed"; }
  nextPoll = 0;
  dimNow = isNight() && cfg.nightColor < 100;
  drawAll();
}

void handleSnooze() {
  int m = constrain(server.arg("m").toInt(), 0, 120);
  if (m == 0) snoozeUntil = 0;
  else {
    snoozeStart = millis();
    snoozeUntil = millis() + (uint32_t)m * 60000UL;
    if (!snoozeUntil) snoozeUntil = 1;
  }
  server.sendHeader("Location", "/");
  server.send(303);
  drawFooter();
}

void handleApiGlucose() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", glucoseJson());
}

// Routes every web-server mode MUST have. Call this before registering anything
// else and before server.begin(), in every mode, so firmware can always be
// replaced over WiFi (v2 bricked because the setup portal lacked /update).
void setupCommonRoutes(const char *mode) {
  runMode = mode;
  httpUpdater.setup(&server, "/update");
  // Any request to /update pauses glucose polling for a few minutes so an upload
  // never has to wait behind a slow LibreLinkUp request.
  server.addHook([](const String &, const String &url, WiFiClient *, ESP8266WebServer::ContentTypeFunction) {
    lastHttpMs = millis();
    if (url.startsWith("/update")) { holdUntil = millis() + HOLD_MS; if (!holdUntil) holdUntil = 1; }
    return ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE;
  });
  server.on("/app.css", []() {
    server.sendHeader("Cache-Control", "max-age=604800");  // URL carries the build id
    server.send_P(200, "text/css; charset=utf-8", APP_CSS);
  });
  server.on("/info", []() {
    JsonDocument d;
    d["version"] = FW_VERSION;
    d["build"] = FW_BUILD;
    d["mode"] = runMode;
    d["uptime_s"] = millis() / 1000;
    d["free_heap"] = ESP.getFreeHeap();
    d["max_block"] = ESP.getMaxFreeBlockSize();
    d["fetch_max_block"] = lastFetchMaxBlock;
    d["last_error"] = lastErr;
    d["ota_space"] = (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000;  // largest image /update accepts
    d["rssi"] = WiFi.RSSI();
    d["tz"] = tzActive;
    d["tz_auto"] = cfg.tzAuto ? (tzAutoName.length() ? tzAutoName : "pending: " + tzAutoErr) : String("off");
    d["ip"] = WiFi.localIP().toString();
    d["reset_reason"] = ESP.getResetReason();
    d["units"] = unitLabel();
    d["last_ok_s"] = lastOkMs ? (long)((millis() - lastOkMs) / 1000) : -1L;
    d["polling_paused"] = holdActive();
    d["quick_power_cycles"] = fastBoots;
    d["crash_boots"] = crashBoots;
    d["spark_points"] = sparkCount;
    d["graph_points"] = graphSeen;
    d["alert"] = alertName(rawAlert());
    String s; serializeJson(d, s);
    server.send(200, "application/json", s);
  });
}

void startMdns() {
  if (mdnsUp || WiFi.status() != WL_CONNECTED) return;
  if (MDNS.begin(HOSTNAME)) { MDNS.addService("http", "tcp", 80); mdnsUp = true; }
}

// ---------------------------------------------------------------- WiFi / modes
bool connectWifi() {
  WiFi.persistent(false);  // we keep credentials in our own settings
  WiFi.mode(WIFI_STA);
  WiFi.hostname(HOSTNAME);
  if (cfg.wssid.length()) WiFi.begin(cfg.wssid.c_str(), cfg.wpass.c_str());
  else WiFi.begin();  // fall back to anything the SDK may have saved
  for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) { delay(500); guardService(); }
  return WiFi.status() == WL_CONNECTED;
}

const char *wifiReason(int st) {
  switch (st) {
    case WL_NO_SSID_AVAIL: return "network not found";
    case WL_CONNECT_FAILED: return "connect failed";
    case WL_WRONG_PASSWORD: return "wrong password";
    case WL_IDLE_STATUS: return "timed out";
    case WL_DISCONNECTED: return "refused/timed out";
    default: return "unknown";
  }
}

// Recovery mode: AP "CGM-Recovery" (and the saved home WiFi, if it joins) with
// only /update, /info and a minimal page. No glucose code runs here.
void runRecovery() {
  splash("RECOVERY MODE", "WiFi \"CGM-Recovery\"", "192.168.4.1/update");
  setBacklight(100);
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.hostname(HOSTNAME);
  WiFi.softAP("CGM-Recovery");
  if (cfg.wssid.length()) WiFi.begin(cfg.wssid.c_str(), cfg.wpass.c_str());
  DNSServer dns;
  dns.start(53, "*", WiFi.softAPIP());
  setupCommonRoutes("recovery");
  server.on("/", []() {
    String h = FPSTR(PAGE_HEAD);
    h += "<h1>CGM Display <small>recovery mode</small></h1><div class=card><h2>Recovery mode</h2>"
         "<p>Only firmware update runs here. Glucose display is off until you restart.</p>"
         "<p><a class=btn href=/update>Firmware update</a></p>";
    if (WiFi.status() == WL_CONNECTED) h += "<p>Also on your WiFi at http://" + WiFi.localIP().toString() + "/update</p>";
    h += "<form method=post action=/reboot><button>Restart normally</button></form>"
         "<form method=post action=/erasecfg onsubmit=\"return confirm('Erase all settings, including WiFi and Libre login?')\">"
         "<p><button>Erase all settings</button></p></form>"
         "<p class=foot>Firmware " FW_VERSION " (" FW_BUILD ")</p></div></main>";
    server.send(200, "text/html", h);
  });
  server.on("/reboot", []() { server.send(200, "text/plain", "Restarting..."); delay(300); ESP.restart(); });
  server.on("/erasecfg", HTTP_POST, []() {
    EEPROM.write(0, 0);
    EEPROM.commit();
    server.send(200, "text/plain", "Settings erased. Restarting into WiFi setup...");
    delay(300);
    ESP.restart();
  });
  server.onNotFound([]() { server.sendHeader("Location", "/"); server.send(302); });
  server.begin();
  bool shownIp = false;
  lastHttpMs = millis();
  while (millis() - lastHttpMs < RECOVERY_IDLE_MS) {
    dns.processNextRequest();
    server.handleClient();
    if (!shownIp && WiFi.status() == WL_CONNECTED) {
      shownIp = true;
      startMdns();
      splash("RECOVERY MODE", "\"CGM-Recovery\" 192.168.4.1", WiFi.localIP().toString() + "/update");
    }
    if (mdnsUp) MDNS.update();
    delay(2);
  }
  ESP.restart();
}

// Minimal captive portal: open AP "CGM-Setup", pick WiFi, save, reboot.
// Also serves /update so firmware can be replaced even when WiFi won't join.
void runPortal() {
  splash("Join WiFi network", "\"CGM-Setup\"", "then open 192.168.4.1");
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP("CGM-Setup");
  DNSServer dns;
  dns.start(53, "*", WiFi.softAPIP());
  static String nets;
  auto scan = []() {
    // Strongest entry per name, strongest first, hidden networks skipped.
    int n = WiFi.scanNetworks();
    struct Net { String ssid; int rssi; bool open; };
    std::vector<Net> v;
    for (int i = 0; i < n; i++) {
      String id = WiFi.SSID(i);
      if (id.isEmpty()) continue;
      bool dup = false;
      for (auto &e : v) if (e.ssid == id) { dup = true; if (WiFi.RSSI(i) > e.rssi) e.rssi = WiFi.RSSI(i); }
      if (!dup) v.push_back({id, WiFi.RSSI(i), WiFi.encryptionType(i) == ENC_TYPE_NONE});
    }
    WiFi.scanDelete();
    std::sort(v.begin(), v.end(), [](const Net &a, const Net &b) { return a.rssi > b.rssi; });
    nets = "";
    for (size_t i = 0; i < v.size() && i < 12; i++) {
      int bars = v[i].rssi >= -55 ? 4 : v[i].rssi >= -67 ? 3 : v[i].rssi >= -78 ? 2 : 1;
      nets += "<button type=button class=net data-s='" + esc(v[i].ssid) + "' data-o=" + (v[i].open ? "1" : "0") +
              "><b>" + esc(v[i].ssid) + "</b>" + (v[i].open ? "" : "<span class=lk>&#128274;</span>") + "<span class=sig>";
      for (int b = 1; b <= 4; b++) nets += b <= bars ? "<i class=on></i>" : "<i></i>";
      nets += "</span></button>";
    }
    if (nets.isEmpty()) nets = "<p class=note>No networks found. Type the name below.</p>";
  };
  scan();
  setupCommonRoutes("portal");
  server.on("/", [scan]() {
    if (server.hasArg("rescan")) scan();
    String h = String(FPSTR(PAGE_HEAD)) +
      "<h1>CGM Display <small>WiFi setup</small></h1><div class=card><h2>Choose your WiFi</h2>"
      "<div class=nets>" + nets + "</div><a class=btn href='/?rescan=1'>Scan again</a></div>"
      "<form method=post action=/wifi class=card><div class=stack>"
      "<label>Network name</label><input type=text name=s id=s autocapitalize=off autocorrect=off required>"
      "<label>Password</label><div class=pw><input type=password name=p id=p autocomplete=off>"
      "<label><input type=checkbox id=sh>Show</label></div>"
      "<p class=note id=pn>Only 2.4 GHz networks work. 5 GHz-only networks won't show up.</p>"
      "<p><button class=primary>Connect</button></p></div></form>"
      "<div class=card><a class=btn href=/update>Firmware update</a></div></main>"
      "<script>const s=document.getElementById('s'),p=document.getElementById('p'),pn=document.getElementById('pn');"
      "document.querySelectorAll('.net').forEach(b=>b.onclick=()=>{document.querySelectorAll('.net').forEach(x=>x.classList.remove('sel'));"
      "b.classList.add('sel');s.value=b.dataset.s;const o=b.dataset.o=='1';p.value='';p.disabled=o;"
      "pn.textContent=o?'Open network: no password needed.':'Enter the password for this network.';if(!o)p.focus();});"
      "document.getElementById('sh').onchange=e=>p.type=e.target.checked?'text':'password';</script>";
    server.send(200, "text/html; charset=utf-8", h);
  });
  server.on("/wifi", HTTP_POST, []() {
    String ssid = server.arg("s"), pw = server.arg("p");
    cfg.wssid = ssid; cfg.wpass = pw;
    saveCfg();
    if (ssid.isEmpty()) { server.sendHeader("Location", "/"); server.send(303); return; }
    server.send(200, "text/html; charset=utf-8", String(FPSTR(PAGE_HEAD)) +
      "<h1>CGM Display <small>WiFi setup</small></h1><div class=card><h2>Joining " + esc(ssid) + "</h2>"
      "<p>The display is connecting now. Watch its screen.</p><ol class=steps>"
      "<li>If it shows <b>Connected!</b> and an address, switch your phone back to <b>" + esc(ssid) + "</b>.</li>"
      "<li>Open <b>http://cgm-display.local</b> (or the address on the screen) and add your LibreLinkUp account.</li>"
      "<li>If it shows <b>WiFi failed</b>, it restarts setup. Join <b>CGM-Setup</b> again and check the password.</li>"
      "</ol></div></main>");
    delay(500);
    splash("Joining WiFi...", ssid);
    WiFi.begin(ssid.c_str(), pw.c_str());
    for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(500);
    if (WiFi.status() == WL_CONNECTED) {
      splash("Connected!", WiFi.localIP().toString());
    } else {
      splash("WiFi failed", wifiReason(WiFi.status()), "rebooting...");
    }
    delay(4000);
    ESP.restart();
  });
  server.onNotFound([]() { server.sendHeader("Location", "http://192.168.4.1/"); server.send(302); });
  server.begin();
  uint32_t t0 = millis();
  while (millis() - t0 < 300000UL) { dns.processNextRequest(); server.handleClient(); guardService(); delay(2); }
  ESP.restart();
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_BL, OUTPUT);
  analogWriteRange(1023);
  analogWriteFreq(1000);
  EEPROM.begin(EE_SIZE);
  bool recovery = bootGuard();  // before anything else, so a crash in setup still counts
  loadCfg();
  if (ESP.getResetInfoPtr()->reason == REASON_SOFT_RESTART) restoreReadingRtc();
  setBacklight(50);  // 50% looks the same with either backlight polarity
  tft.init(240, 240, SPI_MODE3);
  tft.setRotation(cfg.rotation);
  tft.fillScreen(BLACK);
  if (recovery) runRecovery();  // never returns

  splash("Connecting to WiFi...", "", fastBoots ? "power-cycle again: recovery " + String(fastBoots) + "/3" : "");
  if (!connectWifi()) runPortal();  // portal restarts the chip when done
  WiFi.setAutoReconnect(true);
  applyTz(cfg.tz);  // Automatic replaces this once its lookup works
  tzNextLookup = millis();
  setupCommonRoutes("normal");
  server.on("/", handleRoot);
  server.on("/save", HTTP_POST, handleSave);
  server.on("/snooze", HTTP_POST, handleSnooze);
  server.on("/api/glucose", handleApiGlucose);
  server.on("/reboot", []() { server.send(200, "text/plain", "Rebooting..."); delay(200); ESP.restart(); });
  server.on("/forgetwifi", []() {
    server.send(200, "text/plain", "WiFi cleared. Rebooting into setup mode...");
    delay(200);
    cfg.wssid = ""; cfg.wpass = "";
    saveCfg();
    ESP.restart();
  });
  server.begin();
  startMdns();

  String ip = WiFi.localIP().toString();
  if (cfg.email.isEmpty()) {
    splash("Open in a browser:", "http://" + ip, "to add Libre account");
  } else {
    splash("Connected", ip, "Loading glucose...");
  }
  delay(2500);
  tft.fillScreen(BLACK);
  drawAll();
}

void loop() {
  server.handleClient();
  if (mdnsUp) MDNS.update(); else startMdns();
  guardService();
  uint32_t now = millis();

  if (WiFi.status() != WL_CONNECTED) {
    if (!wifiDownSince) wifiDownSince = now;
    if (now - wifiDownSince > 600000UL) restartKeepingReading();  // router gone for 10 min: reboot into setup/retry
  } else {
    wifiDownSince = 0;
  }

  if (cfg.email.isEmpty() || cfg.pass.isEmpty()) {
    if (now - lastUi > 5000) {
      lastUi = now;
      splash("Open in a browser:", "http://" + WiFi.localIP().toString(), "to add Libre account");
      applyBrightness();
    }
    return;
  }

  // Redraw as soon as the clock first syncs, so time and age appear right away.
  static bool timeShown = false;
  if (!timeShown && timeValid()) { timeShown = true; drawAll(); lastUi = now; }

  if (!holdActive() && (int32_t)(now - nextPoll) >= 0 && WiFi.status() == WL_CONNECTED) {
    bool ok = lluFetch();
    if (ok) lastOkMs = millis();
    failures = ok ? 0 : failures + 1;
    uint32_t wait = ok ? cfg.interval * 1000UL : min(30000UL * (uint32_t)failures, 300000UL);
    nextPoll = millis() + wait;
    drawAll();
    lastUi = millis();
  } else if (now - lastUi > 20000) {  // keep clock/age fresh without refetching
    lastUi = now;
    drawHeader();
    drawFooter();
  }

  // Stuck (e.g. TLS never recovers): restart, unless the problem is one a restart
  // can't fix (bad password, rate limit, no connection set up in the app).
  if (!failFatal && !holdActive() && WiFi.status() == WL_CONNECTED && millis() - lastOkMs > STUCK_MS) {
    restartKeepingReading();
  }

  tzService();
  updateNightColors();
  static uint32_t lastAlt = 0;
  if (cfg.below == 2 && cur.mgdl >= 0 && millis() - lastAlt > 10000) {
    lastAlt = millis(); altSpark = !altSpark; drawValue();
  }
  alertTick();
  applyBrightness();
  delay(5);
}
