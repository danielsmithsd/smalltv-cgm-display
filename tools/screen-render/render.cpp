// SPDX-License-Identifier: GPL-3.0-or-later
// Renders the display's screens to PNG for the README, using the same Adafruit GFX
// library, fonts, coordinates and colors as the firmware, with made-up demo data.
//
// The drawing functions below are copied from src/main.cpp (drawHeader, drawValue,
// drawFooter, drawArrow, drawFrame, splash). Keep them in sync when the screen
// layout changes, then run ./render.sh.

#include "Adafruit_GFX.h"
#include <Fonts/FreeSansBold24pt7b.h>
#include <Fonts/FreeSans12pt7b.h>
#include <Fonts/FreeSans9pt7b.h>
#include <vector>

GFXcanvas16 tft(240, 240);
#define BLACK 0x0000
#define MGDL_PER_MMOL 18.0182f
#define STALE_MIN 15

// ---- demo state (stands in for the firmware's live data)
struct Cfg { int low = 70, high = 180, urgLow = 55; bool mmol = false; bool swapRB = false; int below = 0; } cfg;
struct Scene {
  int mgdl; int trend; int age; bool hasDelta; int delta; bool mmol;
  const char *clock; const char *status; uint16_t frame;  // frame 0 = none
} sc;
String statusMsg;
struct Hist { time_t ts; int16_t mg; };
#define SPARK_N 40
#define SPARK_SPAN 10800
Hist spark[SPARK_N]; uint8_t sparkHead = 0, sparkCount = 0;
struct { int mgdl; int trend; time_t ts; } cur;
const time_t NOW = 1800000000;
bool timeValid() { return true; }
#define time(x) NOW
Hist &sparkAt(uint8_t i) { return spark[(sparkHead + SPARK_N - sparkCount + i) % SPARK_N]; }
void setSpark(const std::vector<int> &v, int lastAgeMin) {  // v: one value per 5 min, oldest first
  sparkCount = 0; sparkHead = 0;
  for (size_t i = 0; i < v.size() && i < SPARK_N; i++)
    spark[sparkCount++] = {NOW - lastAgeMin * 60 - (time_t)(v.size() - 1 - i) * 300, (int16_t)v[i]};
  sparkHead = sparkCount % SPARK_N;
}

uint16_t C(uint8_t r, uint8_t g, uint8_t b) {  // no red/blue swap: true colors for the image
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
void printCentered(const String &s, int cx, int baseline) {
  int16_t x1, y1; uint16_t w, h;
  tft.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  tft.setCursor(cx - (int)w / 2 - x1, baseline);
  tft.print(s);
}
String fmtValue(int mg) { return cfg.mmol ? String(mg / MGDL_PER_MMOL, 1) : String(mg); }
String fmtDelta(int dmg) {
  if (!cfg.mmol) return dmg > 0 ? "+" + String(dmg) : String(dmg);
  float v = dmg / MGDL_PER_MMOL;
  if (fabsf(v) < 0.05f) return "0.0";
  return (v > 0 ? "+" : "") + String(v, 1);
}
const char *unitLabel() { return cfg.mmol ? "mmol/L" : "mg/dL"; }
int ageMinutes() { return sc.age; }
uint16_t valueColor(int v);
bool deltaMg(int &out) { out = sc.delta; return sc.hasDelta; }

// ---- copied from src/main.cpp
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
  String s = sc.clock;
  int16_t x1, y1; uint16_t w, h;
  tft.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  tft.setCursor(232 - w - x1, 20);
  tft.print(s);
}
uint16_t valueColor(int v) {
  if (v < cfg.urgLow) return C(255, 40, 40);
  if (v < cfg.low) return C(255, 90, 60);
  if (v > cfg.high + 70) return C(255, 130, 0);
  if (v > cfg.high) return C(255, 200, 0);
  return C(60, 230, 90);
}
void drawArrow(int cx, int cy, int trend, uint16_t col) {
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
  tft.fillRect(4, 197, 232, 39, BLACK);
  tft.setFont(&FreeSans12pt7b);
  tft.setTextSize(1);
  int age = ageMinutes();
  String a;
  uint16_t ac = C(170, 170, 170);
  if (age < 1) a = "just now";
  else a = ageText(age);
  if (age > STALE_MIN) { a += " - STALE"; ac = C(255, 160, 0); }
  tft.setTextColor(ac);
  printCentered(a, 120, 214);
  tft.setFont(&FreeSans9pt7b);
  tft.setTextColor(C(255, 90, 90));
  printCentered(statusMsg, 120, 232);
}
void splash(const String &l1, const String &l2 = "", const String &l3 = "") {
  tft.fillScreen(BLACK);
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
// ---- end of copied code

// Writes the canvas as a 24-bit BMP, scaled up with crisp (nearest) pixels.
void writeBmp(const char *path, int scale) {
  int W = 240 * scale, H = 240 * scale, row = W * 3, pad = (4 - row % 4) % 4;
  uint32_t size = 54 + (row + pad) * H;
  std::vector<uint8_t> f(size, 0);
  auto u32 = [&](int o, uint32_t v) { for (int i = 0; i < 4; i++) f[o + i] = v >> (8 * i); };
  f[0] = 'B'; f[1] = 'M'; u32(2, size); u32(10, 54); u32(14, 40); u32(18, W); u32(22, H);
  f[26] = 1; f[28] = 24; u32(34, size - 54);
  for (int y = 0; y < H; y++) {
    uint8_t *p = &f[54 + (H - 1 - y) * (row + pad)];
    for (int x = 0; x < W; x++) {
      uint16_t c = tft.getPixel(x / scale, y / scale);
      uint8_t r = (c >> 11) << 3, g = ((c >> 5) & 63) << 2, b = (c & 31) << 3;
      *p++ = b | b >> 5; *p++ = g | g >> 6; *p++ = r | r >> 5;
    }
  }
  FILE *o = fopen(path, "wb"); fwrite(f.data(), 1, f.size(), o); fclose(o);
}

void reading(const char *name, Scene s) {
  sc = s; cfg.mmol = s.mmol; statusMsg = s.status;
  cur.mgdl = s.mgdl; cur.trend = s.trend; cur.ts = NOW - s.age * 60;
  tft.fillScreen(BLACK);
  drawHeader(); drawValue(); drawFooter();
  if (s.frame) drawFrame(s.frame);
  writeBmp(name, 2);
}

int main(int argc, char **argv) {
  std::string dir = argc > 1 ? argv[1] : ".";
  auto p = [&](const char *n) { static std::string s; s = dir + "/" + n; return s.c_str(); };
  //                       mgdl trend age delta?   d  mmol   clock      status        frame
  setSpark({142,140,137,133,128,124,121,118,115,112,110,108,107,106,106,105,104,104,103,103,104,105,106,107,108,109,110,110,111,111,112,112,111,110,110}, 2);
  reading(p("screen-in-range.bmp"),  {112, 3, 2, true,  2, false, "9:41 AM", "",           0});
  setSpark({98,97,97,96,96,97,98,99,101,104,108,113,119,125,131,137,143,149,154,160,165,170,175,179}, 0);
  reading(p("screen-rising.bmp"),    {196, 5, 0, true, 18, false, "4:15 PM", "",           C(255, 200, 0)});
  setSpark({128,126,124,121,118,115,112,109,106,103,100,96,93,89,86,82,79,76,73,70,67,64,61,58,56}, 1);
  reading(p("screen-urgent-low.bmp"),{ 52, 1, 1, true, -9, false, "3:07 AM", "URGENT LOW", C(255, 0, 0)});
  setSpark({101,100,99,99,100,101,103,104,105,106,107,108,108,109,110}, 3);
  reading(p("screen-mmol.bmp"),      {115, 4, 3, true,  5, true,  "7:30 AM", "",           0});
  setSpark({160,158,156,153,151,149,147,145,143}, 23);
  reading(p("screen-stale.bmp"),     {143, 3, 23, false, 0, false, "11:52 PM", "",         C(150, 150, 150)});
  cfg.below = 1;
  setSpark({142,140,137,133,128,124,121,118,115,112,110,108,107,106,106,105,104,104,103,103,104,105,106,107,108,109,110,110,111,111,112,112,111,110,110}, 2);
  reading(p("screen-spark-in-range.bmp"),  {112, 3, 2, true,  2, false, "9:41 AM", "", 0});
  setSpark({128,126,124,121,118,115,112,109,106,103,100,96,93,89,86,82,79,76,73,70,67,64,61,58,56}, 1);
  reading(p("screen-spark-urgent-low.bmp"),{ 52, 1, 1, true, -9, false, "3:07 AM", "URGENT LOW", C(255, 0, 0)});
  setSpark({98,97,97,96,96,97,98,99,101,104,108,113,119,125,131,137,143,149,154,160,165,170,175,179}, 0);
  reading(p("screen-spark-rising.bmp"),    {196, 5, 0, true, 18, false, "4:15 PM", "", C(255, 200, 0)});
  cfg.below = 0;
  splash("Join WiFi network", "\"CGM-Setup\"", "then open 192.168.4.1");
  writeBmp(p("screen-setup.bmp"), 2);
  splash("RECOVERY MODE", "WiFi \"CGM-Recovery\"", "192.168.4.1/update");
  writeBmp(p("screen-recovery.bmp"), 2);
  return 0;
}
