/*
  ESP32 #2: NiceMCU-32S-DEV 2.8IPS dashboard (XH-32S / ESP32-D0WD-V3)
  Display: ST7789 240x320 IPS, landscape rotation 1 -> 320x240
  Touch:   CST816D (I2C 0x15, SDA 33, SCL 32, INT 36)
  Fetches JSON from ESP32 #1 (/api) and renders the reference dashboard.

  TFT_eSPI pins/driver are configured in platformio.ini (build_flags).

  Touch:  short tap  -> info screen (IP, RSSI, bridge status); tap again to return
          long press -> cycle backlight brightness
*/

#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Wire.h>
#include <ArduinoJson.h>
#include <TFT_eSPI.h>
#include <time.h>
#include <math.h>

// ---------- CHANGE THESE ----------
// false = join home Wi-Fi and find the bridge via mDNS / BRIDGE_IP (default, best range)
// true  = join the bridge's own access point (needs USE_OWN_AP = true in deye_bridge)
constexpr bool USE_BRIDGE_AP = false;
const char* AP_SSID = "Deye-Monitor";       // must match AP_SSID / AP_PASS in deye_bridge
const char* AP_PASS = "Local_Wifi_Pass";
const char* HOME_SSID = "My_WiFi";
const char* HOME_PASS = "My_Pass";
const char* BRIDGE_MDNS = "deye-monitor";   // home mode: MDNS_NAME of ESP32 #1
const char* BRIDGE_IP   = "";               // home mode: e.g. "192.168.1.123" overrides mDNS
const char* TIMEZONE    = "EET-2EEST,M3.5.0/3,M10.5.0/4"; // POSIX TZ string
const char* TITLE       = "DEYE 12K";
// Gauge full-scale values (W). PV max = your array peak power.
constexpr float PV_MAX_W   = 12000.0f;
constexpr float GRID_MAX_W = 12000.0f;
constexpr float LOAD_MAX_W = 12000.0f;
// Battery temperature pill colours (display preference, not battery limits)
constexpr float TEMP_LOW_C    = 5.0f;   // below -> red
constexpr float TEMP_NORMAL_C = 7.0f;   // below -> yellow, else green
// Re-initialise the panel like the manufacturer's driver (software reset, keep
// the panel's factory VCOM/gamma). TFT_eSPI's own ST7789 init writes gamma and
// voltages for a different panel, which lifts dark colours on this board.
constexpr bool PANEL_FACTORY_INIT = true;
// ----------------------------------

constexpr uint32_t FETCH_INTERVAL_MS = 2000;
constexpr uint32_t WIFI_RETRY_MS     = 10000;
constexpr uint32_t MAX_DATA_AGE_MS   = 7000;
constexpr uint32_t INFO_TIMEOUT_MS   = 15000;
constexpr float    FLOW_THRESHOLD_W  = 30.0f;

// NiceMCU board pins (manufacturer board_config.h)
constexpr int TOUCH_SDA = 33, TOUCH_SCL = 32, TOUCH_INT = 36;
constexpr uint8_t TOUCH_ADDR = 0x15;
constexpr int BL_PIN = 25;

const char* WIFI_SSID = USE_BRIDGE_AP ? AP_SSID : HOME_SSID;
const char* WIFI_PASS = USE_BRIDGE_AP ? AP_PASS : HOME_PASS;

TFT_eSPI tft;
TFT_eSprite cv(&tft);   // reusable 104x112 canvas for tiles / centre panels
TFT_eSprite hd(&tft);   // 320x20 header
constexpr int CV_W = 104, CV_H = 112;

struct Values {
  bool wifi=false, bridge=false, deye=false, gridOn=false, valid=false;
  int soc=0;
  float pvW=0, pvToday=0, pv1W=0, pv2W=0, pv3W=0;
  float pv1V=0, pv2V=0, pv3V=0;
  float gridW=0, loadW=0, battV=0, battW=0, battTemp=NAN;
  uint32_t dataAgeMs=UINT32_MAX;
  int httpCode=0;
  String bridgeTime="--/--/---- --:--:--";
} v;

String apiUrl;              // resolved http://<ip>/api
uint8_t httpFailures = 0;
bool infoMode = false;
uint32_t infoSince = 0;
uint8_t brightIdx = 0;
const uint8_t BRIGHT_LEVELS[] = {255, 150, 70, 20};

// ---------- palette ----------
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
constexpr uint16_t C_BG      = rgb(6, 18, 40);
constexpr uint16_t C_HEADER  = rgb(14, 52, 120);
constexpr uint16_t C_WHITE   = rgb(240, 244, 250);
constexpr uint16_t C_LBLUE   = rgb(110, 175, 240);
constexpr uint16_t C_BLUE    = rgb(60, 140, 225);
constexpr uint16_t C_GREEN   = rgb(95, 215, 60);
constexpr uint16_t C_GREEN_DK= rgb(20, 70, 25);
constexpr uint16_t C_YELLOW  = rgb(245, 210, 60);
constexpr uint16_t C_RED     = rgb(240, 64, 64);
constexpr uint16_t C_GREY    = rgb(80, 96, 122);
constexpr uint16_t C_DIM     = rgb(40, 56, 84);

// ---------- layout (screen coordinates) ----------
constexpr int HDR_H = 20;
constexpr int TILE_W = 104;
constexpr int TL_X = 2,   TL_Y = 22,  TL_H = 104;  // PV total
constexpr int TR_X = 214, TR_Y = 22,  TR_H = 104;  // grid
constexpr int BL_X = 2,   BL_Y = 128, BL_H = 112;  // battery
constexpr int BR_X = 214, BR_Y = 128, BR_H = 112;  // load
constexpr int MP_X = 108, MP_Y = 22,  MP_W = 104, MP_H = 48;  // MPPT lines
constexpr int PT_X = 120, PT_Y = 134, PT_W = 80,  PT_H = 54;  // PV today
constexpr int ST_X = 120, ST_Y = 192, ST_W = 80,  ST_H = 46;  // bottom status
constexpr int INV_X = 160, INV_Y = 100, INV_R = 22;           // inverter icon
constexpr int GAUGE_R = 48, GAUGE_IR = 40;

// ---------- helpers ----------
void fmtKw(char* b, size_t n, float w) {
  const float kw = fabsf(w) / 1000.0f;
  snprintf(b, n, kw < 9.995f ? "%.2f" : "%.1f", kw);
}

void ff(TFT_eSprite& s, const char* str, int x, int y, const GFXfont* f,
        uint16_t c, uint8_t datum = MC_DATUM) {
  s.setFreeFont(f);
  s.setTextColor(c);
  s.setTextDatum(datum);
  s.drawString(str, x, y);
}

void f2(TFT_eSprite& s, const char* str, int x, int y, uint16_t c,
        uint8_t datum = MC_DATUM) {
  s.setTextFont(2);
  s.setTextColor(c);
  s.setTextDatum(datum);
  s.drawString(str, x, y);
}

// Largest of the given fonts that fits maxW.
const GFXfont* fitFont(TFT_eSprite& s, const char* str, int maxW,
                       const GFXfont* big, const GFXfont* mid, const GFXfont* small) {
  s.setFreeFont(big);
  if (s.textWidth(str) <= maxW) return big;
  s.setFreeFont(mid);
  if (s.textWidth(str) <= maxW) return mid;
  return small;
}

// 270-degree gauge, gap at the bottom. TFT_eSPI arc angles: 0 = 6 o'clock, clockwise.
void gauge(TFT_eSprite& s, int cx, int cy, float ratio) {
  ratio = constrain(ratio, 0.0f, 1.0f);
  const int split = 45 + (int)lroundf(270.0f * ratio);
  if (split > 45)  s.drawSmoothArc(cx, cy, GAUGE_R, GAUGE_IR, 45, split, C_GREEN, C_BG, false);
  if (split < 315) s.drawSmoothArc(cx, cy, GAUGE_R, GAUGE_IR, split, 315, C_BLUE, C_BG, false);
}

void beginCanvas() { cv.fillSprite(C_BG); }
void pushCanvas(int x, int y, int w, int h) { cv.pushSprite(x, y, 0, 0, w, h); }

// ---------- icons ----------
void sunPanelIcon(TFT_eSprite& s, int x, int y) {   // centre of icon
  s.fillCircle(x - 6, y - 4, 4, C_YELLOW);
  for (int a = 0; a < 360; a += 45) {
    const float r = a * DEG_TO_RAD;
    s.drawLine(x - 6 + cosf(r) * 6, y - 4 + sinf(r) * 6,
               x - 6 + cosf(r) * 8, y - 4 + sinf(r) * 8, C_YELLOW);
  }
  // tilted panel
  s.fillTriangle(x - 4, y + 7, x + 12, y + 7, x + 9, y - 2, C_LBLUE);
  s.fillTriangle(x - 4, y + 7, x + 9, y - 2, x - 1, y - 2, C_LBLUE);
  s.drawLine(x + 4, y - 2, x + 4, y + 7, C_BG);
  s.drawLine(x - 2, y + 2, x + 10, y + 2, C_BG);
  s.drawLine(x + 4, y + 7, x + 4, y + 11, C_WHITE);
  s.drawLine(x + 1, y + 11, x + 7, y + 11, C_WHITE);
}

void houseIcon(TFT_eSprite& s, int x, int y) {
  s.fillTriangle(x - 10, y - 1, x + 10, y - 1, x, y - 10, C_WHITE);
  s.fillRect(x - 7, y - 1, 14, 10, C_WHITE);
  s.fillRect(x - 2, y + 3, 4, 6, C_BG);
}

void gearIcon(TFT_eSprite& s, int x, int y, uint16_t c) {
  for (int a = 0; a < 360; a += 45) {
    const float r = a * DEG_TO_RAD;
    s.fillCircle(x + cosf(r) * 6, y + sinf(r) * 6, 2, c);
  }
  s.fillCircle(x, y, 6, c);
  s.fillCircle(x, y, 2, C_BG);
}

void batteryIcon(TFT_eSprite& s, int x, int y, int soc, bool charging, uint16_t c) {
  const int w = 34, h = 16, x0 = x - w / 2 - 2, y0 = y - h / 2;
  s.drawRoundRect(x0, y0, w, h, 3, c);
  s.drawRoundRect(x0 + 1, y0 + 1, w - 2, h - 2, 2, c);
  s.fillRect(x0 + w, y0 + 4, 3, h - 8, c);
  if (charging) {   // lightning bolt
    s.fillTriangle(x0 + 19, y0 + 3, x0 + 10, y0 + 9, x0 + 17, y0 + 9, c);
    s.fillTriangle(x0 + 15, y0 + 7, x0 + 22, y0 + 7, x0 + 13, y0 + 13, c);
  } else {
    const int fw = (w - 6) * constrain(soc, 0, 100) / 100;
    if (fw > 0) s.fillRect(x0 + 3, y0 + 3, fw, h - 6, c);
  }
}

// ---------- tiles ----------
void drawPvTile() {
  beginCanvas();
  const int cx = TILE_W / 2, cy = 54;
  gauge(cv, cx, cy, v.valid ? v.pvW / PV_MAX_W : 0);
  sunPanelIcon(cv, cx, 22);
  ff(cv, "PV Total", cx, 40, &FreeSansBold9pt7b, C_LBLUE);
  char b[12];
  if (v.valid) fmtKw(b, sizeof(b), v.pvW); else strcpy(b, "--.--");
  ff(cv, b, cx, 64, fitFont(cv, b, 76, &FreeSansBold18pt7b, &FreeSansBold12pt7b, &FreeSansBold9pt7b), C_WHITE);
  ff(cv, "kW", cx, 90, &FreeSansBold9pt7b, C_LBLUE);
  pushCanvas(TL_X, TL_Y, TILE_W, TL_H);
}

void drawGridTile() {
  beginCanvas();
  const int cx = TILE_W / 2, cy = 54;
  gauge(cv, cx, cy, v.valid ? fabsf(v.gridW) / GRID_MAX_W : 0);
  gearIcon(cv, TILE_W - 10, 8, C_LBLUE);
  ff(cv, "GRID", cx, 26, &FreeSansBold9pt7b, C_LBLUE);
  if (v.valid) ff(cv, v.gridOn ? "ON" : "OFF", cx, 44, &FreeSansBold12pt7b, v.gridOn ? C_GREEN : C_RED);
  else         ff(cv, "--", cx, 44, &FreeSansBold12pt7b, C_GREY);
  char b[12];
  if (v.valid) fmtKw(b, sizeof(b), v.gridW); else strcpy(b, "--.--");
  // yellow = importing, green = exporting
  const uint16_t c = (v.valid && v.gridW < -FLOW_THRESHOLD_W) ? C_GREEN : C_YELLOW;
  ff(cv, b, cx, 66, fitFont(cv, b, 76, &FreeSansBold18pt7b, &FreeSansBold12pt7b, &FreeSansBold9pt7b), c);
  ff(cv, "kW", cx, 92, &FreeSansBold9pt7b, C_LBLUE);
  pushCanvas(TR_X, TR_Y, TILE_W, TR_H);
}

void drawBatteryTile() {
  beginCanvas();
  const int cx = TILE_W / 2, cy = 50;
  gauge(cv, cx, cy, v.valid ? v.soc / 100.0f : 0);
  char b[16];
  if (v.valid) snprintf(b, sizeof(b), "%d%%", v.soc); else strcpy(b, "--%");
  ff(cv, b, cx, 28, &FreeSansBold12pt7b, v.valid ? C_GREEN : C_GREY);
  batteryIcon(cv, cx, 50, v.soc, v.valid && v.battW < -FLOW_THRESHOLD_W, v.valid ? C_GREEN : C_GREY);
  if (v.valid) snprintf(b, sizeof(b), "%.1f V", v.battV); else strcpy(b, "--.- V");
  ff(cv, b, cx, 72, &FreeSansBold9pt7b, C_YELLOW);

  // temperature pill with drawn degree sign
  const bool tOk = v.valid && !isnan(v.battTemp);
  const uint16_t pill = !tOk ? C_DIM :
      (v.battTemp < TEMP_LOW_C ? C_RED : (v.battTemp < TEMP_NORMAL_C ? C_YELLOW : C_GREEN));
  if (tOk) snprintf(b, sizeof(b), "%+.1f", v.battTemp); else strcpy(b, "--.-");
  cv.setFreeFont(&FreeSansBold9pt7b);
  const int wn = cv.textWidth(b), wc = cv.textWidth("C");
  const int total = wn + 6 + wc;
  const int x0 = cx - total / 2, ty = 98;
  cv.fillRoundRect(cx - total / 2 - 7, ty - 9, total + 14, 19, 6, pill);
  const uint16_t tc = tOk ? C_BG : C_WHITE;
  ff(cv, b, x0, ty, &FreeSansBold9pt7b, tc, ML_DATUM);
  cv.drawCircle(x0 + wn + 3, ty - 5, 2, tc);
  ff(cv, "C", x0 + wn + 6, ty, &FreeSansBold9pt7b, tc, ML_DATUM);
  pushCanvas(BL_X, BL_Y, TILE_W, BL_H);
}

void drawLoadTile() {
  beginCanvas();
  const int cx = TILE_W / 2, cy = 50;
  gauge(cv, cx, cy, v.valid ? fabsf(v.loadW) / LOAD_MAX_W : 0);
  houseIcon(cv, cx, 22);
  ff(cv, "LOAD", cx, 40, &FreeSansBold9pt7b, C_LBLUE);
  char b[12];
  if (v.valid) fmtKw(b, sizeof(b), v.loadW); else strcpy(b, "--.--");
  ff(cv, b, cx, 62, fitFont(cv, b, 76, &FreeSansBold18pt7b, &FreeSansBold12pt7b, &FreeSansBold9pt7b), C_YELLOW);
  ff(cv, "kW", cx, 86, &FreeSansBold9pt7b, C_LBLUE);
  pushCanvas(BR_X, BR_Y, TILE_W, BR_H);
}

void drawMpptPanel() {
  beginCanvas();
  const float w[3] = {v.pv1W, v.pv2W, v.pv3W};
  const float u[3] = {v.pv1V, v.pv2V, v.pv3V};
  cv.setTextFont(2);
  cv.setTextDatum(TL_DATUM);
  for (int i = 0; i < 3; ++i) {
    char a[16], b[12];
    if (v.valid) {
      snprintf(a, sizeof(a), "M%d:%.1fkW ", i + 1, w[i] / 1000.0f);
      snprintf(b, sizeof(b), "%.0fV", u[i]);
    } else {
      snprintf(a, sizeof(a), "M%d:-.-kW ", i + 1);
      strcpy(b, "---V");
    }
    const int wa = cv.textWidth(a), wb = cv.textWidth(b);
    const int x = (MP_W - wa - wb) / 2, y = i * 16;
    cv.setTextColor(C_LBLUE); cv.drawString(a, x, y);
    cv.setTextColor(C_YELLOW); cv.drawString(b, x + wa, y);
  }
  pushCanvas(MP_X, MP_Y, MP_W, MP_H);
}

void drawPvTodayPanel() {
  beginCanvas();
  const int cx = PT_W / 2;
  ff(cv, "PV Today", cx, 9, &FreeSans9pt7b, C_LBLUE);
  char b[12];
  if (v.valid) snprintf(b, sizeof(b), v.pvToday < 9.995f ? "%.2f" : "%.1f", v.pvToday);
  else strcpy(b, "--.-");
  const GFXfont* f = fitFont(cv, b, PT_W - 30, &FreeSansBold12pt7b, &FreeSansBold9pt7b, &FreeSansBold9pt7b);
  cv.setFreeFont(f);
  const int wn = cv.textWidth(b);
  cv.setTextFont(2);
  const int wu = cv.textWidth("kWh");
  const int x0 = cx - (wn + 3 + wu) / 2;
  ff(cv, b, x0, 32, f, C_YELLOW, ML_DATUM);
  f2(cv, "kWh", x0 + wn + 3, 35, C_YELLOW, ML_DATUM);
  cv.fillRect(2, 49, PT_W - 4, 3, C_GREEN);
  pushCanvas(PT_X, PT_Y, PT_W, PT_H);
}

void drawStatusPanel() {
  beginCanvas();
  const int cx = ST_W / 2;
  if (!v.valid) {
    cv.fillRoundRect(4, 4, ST_W - 8, 18, 5, C_RED);
    f2(cv, "NO DATA", cx, 13, C_WHITE);
    const char* why = !v.wifi ? "Wi-Fi down" : (!v.bridge ? "Bridge offline" : "Inverter offline");
    f2(cv, why, cx, 34, C_GREY);
  } else {
    char b[16];
    fmtKw(b, sizeof(b), v.battW);
    strcat(b, " kW");
    const char* lbl; uint16_t c;
    if (v.battW < -FLOW_THRESHOLD_W)     { lbl = "Charging";    c = C_GREEN; }
    else if (v.battW > FLOW_THRESHOLD_W) { lbl = "Discharging"; c = C_YELLOW; }
    else                                 { lbl = "Battery idle"; c = C_GREY; }
    f2(cv, lbl, cx, 10, c);
    ff(cv, b, cx, 30, &FreeSansBold9pt7b, c);
  }
  pushCanvas(ST_X, ST_Y, ST_W, ST_H);
}

// ---------- header ----------
void drawHeader() {
  hd.fillSprite(C_HEADER);
  hd.setTextFont(2);
  hd.setTextDatum(ML_DATUM);
  const int y = HDR_H / 2;

  char t[24];
  struct tm tmv;
  const bool haveTime = getLocalTime(&tmv, 0);
  const int wTitle = hd.textWidth(TITLE);
  // Signal strength when connected: green >= -67 dBm, yellow >= -75, red below.
  char wifiTxt[12] = "--";
  uint16_t wifiCol = C_RED;
  if (v.wifi) {
    const int rssi = WiFi.RSSI();
    snprintf(wifiTxt, sizeof(wifiTxt), "%ddBm", rssi);
    wifiCol = rssi >= -67 ? C_GREEN : (rssi >= -75 ? C_YELLOW : C_RED);
  }
  const int wWifi = hd.textWidth("Wi-Fi: ") + hd.textWidth(wifiTxt);
  const char* deyeTxt = v.deye ? "Online" : "Offline";
  const int wDeye = hd.textWidth("Deye: ") + hd.textWidth(deyeTxt);
  const char* fmts[] = {"%d/%m/%Y %H:%M:%S", "%d/%m/%Y %H:%M", "%d/%m %H:%M"};
  int wTime = 0;
  for (const char* fmt : fmts) {
    if (haveTime) strftime(t, sizeof(t), fmt, &tmv);
    else if (v.bridgeTime[0] != '-') strncpy(t, v.bridgeTime.c_str(), sizeof(t)), t[sizeof(t) - 1] = 0;
    else strcpy(t, "--:--:--");
    wTime = hd.textWidth(t);
    if (4 + wTitle + wWifi + wDeye + wTime + 4 + 3 * 8 <= 320) break;
  }

  hd.setTextColor(C_WHITE);
  hd.drawString(TITLE, 4, y);
  const int gap = (320 - 8 - wTitle - wWifi - wDeye - wTime) / 3;
  int x = 4 + wTitle + gap;
  hd.drawString("Wi-Fi: ", x, y);
  x += hd.textWidth("Wi-Fi: ");
  hd.setTextColor(wifiCol);
  hd.drawString(wifiTxt, x, y);
  x = 4 + wTitle + gap + wWifi + gap;
  hd.setTextColor(C_WHITE);
  hd.drawString("Deye: ", x, y);
  x += hd.textWidth("Deye: ");
  hd.setTextColor(v.deye ? C_GREEN : C_RED);
  hd.drawString(deyeTxt, x, y);
  hd.setTextColor(C_WHITE);
  hd.setTextDatum(MR_DATUM);
  hd.drawString(t, 316, y);
  hd.pushSprite(0, 0);
}

// ---------- power-flow lines ----------
enum Flow : uint8_t { FLOW_OFF, FLOW_FWD, FLOW_REV };

void dots(int x1, int y1, int x2, int y2, uint16_t c) {
  const int dx = x2 - x1, dy = y2 - y1;
  const int n = max(abs(dx), abs(dy));
  for (int i = 0; i <= n; i += 4)
    tft.fillRect(x1 + dx * i / n - 1, y1 + dy * i / n - 1, 2, 2, c);
}

// Arrow with tip at (x,y). dir: 0 right, 1 left.
void arrow(int x, int y, int dir, uint16_t c) {
  if (dir == 0) tft.fillTriangle(x, y, x - 6, y - 4, x - 6, y + 4, c);
  else          tft.fillTriangle(x, y, x + 6, y - 4, x + 6, y + 4, c);
}

void clearArrow(int x, int y, int dir) {
  tft.fillRect(dir == 0 ? x - 7 : x - 1, y - 5, 9, 11, C_BG);
}

void drawFlow(int id, Flow f) {
  const uint16_t col[4] = {C_BLUE, C_BLUE, C_GREEN, C_BLUE};
  const uint16_t c = (f == FLOW_OFF) ? C_DIM : col[id];
  switch (id) {
    case 0:  // PV -> inverter
      clearArrow(137, 100, 0);
      dots(106, 76, 114, 76, c); dots(114, 76, 114, 100, c); dots(114, 100, 136, 100, c);
      if (f != FLOW_OFF) arrow(137, 100, 0, c);
      break;
    case 1:  // grid <-> inverter (FWD = import)
      clearArrow(183, 100, 1); clearArrow(212, 76, 0);
      dots(213, 76, 206, 76, c); dots(206, 76, 206, 100, c); dots(206, 100, 184, 100, c);
      if (f == FLOW_FWD) arrow(183, 100, 1, c);
      if (f == FLOW_REV) arrow(212, 76, 0, c);
      break;
    case 2:  // inverter <-> battery (FWD = charging)
      clearArrow(108, 178, 1); clearArrow(139, 112, 0);
      dots(139, 112, 114, 112, c); dots(114, 112, 114, 178, c); dots(114, 178, 109, 178, c);
      if (f == FLOW_FWD) arrow(108, 178, 1, c);
      if (f == FLOW_REV) arrow(139, 112, 0, c);
      break;
    case 3:  // inverter -> load
      clearArrow(212, 178, 0);
      dots(181, 112, 206, 112, c); dots(206, 112, 206, 178, c); dots(206, 178, 211, 178, c);
      if (f != FLOW_OFF) arrow(212, 178, 0, c);
      break;
  }
}

void drawInverter(bool online) {
  const uint16_t c = online ? C_GREEN : C_GREY;
  tft.fillCircle(INV_X, INV_Y, INV_R + 3, C_BG);
  tft.fillCircle(INV_X, INV_Y, INV_R, online ? C_GREEN_DK : C_DIM);
  tft.drawCircle(INV_X, INV_Y, INV_R, c);
  tft.drawCircle(INV_X, INV_Y, INV_R - 1, c);
  tft.drawCircle(INV_X, INV_Y, INV_R + 2, online ? C_GREEN_DK : C_DIM);
  // inverter box
  tft.drawRoundRect(INV_X - 9, INV_Y - 12, 18, 22, 3, c);
  tft.fillRect(INV_X - 5, INV_Y - 8, 10, 6, c);
  for (int i = -4; i <= 4; i += 4) tft.fillRect(INV_X + i - 1, INV_Y + 2, 2, 2, c);
  tft.drawLine(INV_X - 6, INV_Y + 10, INV_X - 6, INV_Y + 13, c);
  tft.drawLine(INV_X + 6, INV_Y + 10, INV_X + 6, INV_Y + 13, c);
}

Flow lastFlow[4] = {FLOW_OFF, FLOW_OFF, FLOW_OFF, FLOW_OFF};
int lastInverter = -1;

void updateFlows(bool force) {
  Flow f[4] = {FLOW_OFF, FLOW_OFF, FLOW_OFF, FLOW_OFF};
  if (v.valid) {
    if (v.pvW > FLOW_THRESHOLD_W) f[0] = FLOW_FWD;
    if (v.gridW > FLOW_THRESHOLD_W) f[1] = FLOW_FWD;
    else if (v.gridW < -FLOW_THRESHOLD_W) f[1] = FLOW_REV;
    if (v.battW < -FLOW_THRESHOLD_W) f[2] = FLOW_FWD;
    else if (v.battW > FLOW_THRESHOLD_W) f[2] = FLOW_REV;
    if (fabsf(v.loadW) > FLOW_THRESHOLD_W) f[3] = FLOW_FWD;
  }
  for (int i = 0; i < 4; ++i) {
    if (force || f[i] != lastFlow[i]) { drawFlow(i, f[i]); lastFlow[i] = f[i]; }
  }
  if (force || lastInverter != (int)v.valid) {
    drawInverter(v.valid);
    lastInverter = v.valid;
  }
}

void drawDashboard(bool full) {
  if (full) tft.fillScreen(C_BG);
  drawHeader();
  drawPvTile();
  drawGridTile();
  drawBatteryTile();
  drawLoadTile();
  drawMpptPanel();
  drawPvTodayPanel();
  drawStatusPanel();
  updateFlows(full);
}

// ---------- info screen ----------
void drawInfo() {
  tft.fillScreen(C_BG);
  drawHeader();
  tft.setTextFont(2);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(C_WHITE, C_BG);
  int y = 30;
  auto line = [&](const String& k, const String& val) {
    tft.setTextColor(C_LBLUE, C_BG); tft.drawString(k, 10, y);
    tft.setTextColor(C_WHITE, C_BG); tft.drawString(val, 110, y);
    y += 20;
  };
  line("Wi-Fi SSID", WIFI_SSID);
  line("Dashboard IP", v.wifi ? WiFi.localIP().toString() : String("-"));
  line("RSSI", v.wifi ? String(WiFi.RSSI()) + " dBm" : String("-"));
  line("Bridge URL", apiUrl.length() ? apiUrl : String("(resolving)"));
  line("HTTP status", String(v.httpCode));
  line("Data age", v.dataAgeMs == UINT32_MAX ? String("-") : String(v.dataAgeMs) + " ms");
  line("Bridge time", v.bridgeTime);
  line("Brightness", String(BRIGHT_LEVELS[brightIdx] * 100 / 255) + " %");
  line("Free heap", String(ESP.getFreeHeap()) + " B");
  tft.setTextColor(C_GREY, C_BG);
  tft.drawString("Tap to return  -  hold to change brightness", 10, 220);
}

// ---------- backlight ----------
void setBacklight(uint8_t duty) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(BL_PIN, duty);
#else
  ledcWrite(0, duty);
#endif
}

void initBacklight() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(BL_PIN, 5000, 8);
#else
  ledcSetup(0, 5000, 8);
  ledcAttachPin(BL_PIN, 0);
#endif
  setBacklight(BRIGHT_LEVELS[brightIdx]);
}

// ---------- touch (CST816D) ----------
bool touchPressed() {
  Wire.beginTransmission(TOUCH_ADDR);
  Wire.write(0x02);                         // finger count register
  if (Wire.endTransmission(false) != 0) return false;   // chip asleep / no ACK
  if (Wire.requestFrom(TOUCH_ADDR, (uint8_t)1) != 1) return false;
  return (Wire.read() & 0x0F) > 0;
}

void handleTouch() {
  static uint32_t lastPoll = 0, downSince = 0;
  static bool down = false, longFired = false;
  const uint32_t now = millis();
  if (now - lastPoll < 30) return;
  lastPoll = now;

  const bool p = touchPressed();
  if (p && !down) { down = true; longFired = false; downSince = now; }
  else if (p && down && !longFired && now - downSince > 900) {
    longFired = true;
    brightIdx = (brightIdx + 1) % sizeof(BRIGHT_LEVELS);
    setBacklight(BRIGHT_LEVELS[brightIdx]);
    if (infoMode) drawInfo();
  } else if (!p && down) {
    down = false;
    if (!longFired && now - downSince > 40) {   // short tap
      infoMode = !infoMode;
      infoSince = now;
      if (infoMode) drawInfo(); else drawDashboard(true);
    }
  }
}

// ---------- networking ----------
bool resolveBridge() {
  if (USE_BRIDGE_AP) { apiUrl = "http://" + WiFi.gatewayIP().toString() + "/api"; return true; }
  if (strlen(BRIDGE_IP)) { apiUrl = String("http://") + BRIDGE_IP + "/api"; return true; }
  static bool mdnsUp = false;
  if (!mdnsUp) mdnsUp = MDNS.begin("deye-dashboard");
  if (!mdnsUp) return false;
  const IPAddress ip = MDNS.queryHost(BRIDGE_MDNS, 2000);
  if (ip == IPAddress(0, 0, 0, 0)) {
    Serial.printf("mDNS: %s.local not found\n", BRIDGE_MDNS);
    return false;
  }
  apiUrl = String("http://") + ip.toString() + "/api";
  Serial.printf("Bridge at %s\n", apiUrl.c_str());
  return true;
}

void markOffline() { v.valid = false; v.deye = false; v.bridge = false; }

void fetchData() {
  v.wifi = (WiFi.status() == WL_CONNECTED);
  if (!v.wifi) { markOffline(); return; }
  if (apiUrl.isEmpty() && !resolveBridge()) { markOffline(); return; }

  HTTPClient http;
  http.setConnectTimeout(1500);
  http.setTimeout(2500);
  if (!http.begin(apiUrl)) { markOffline(); return; }
  v.httpCode = http.GET();
  if (v.httpCode == HTTP_CODE_OK) {
    JsonDocument doc;
    const DeserializationError err = deserializeJson(doc, http.getString());
    if (!err) {
      httpFailures = 0;
      v.bridge = true;
      v.dataAgeMs = doc["age_ms"] | UINT32_MAX;
      v.deye = doc["deye"] | false;
      v.valid = (doc["ok"] | false) && v.dataAgeMs <= MAX_DATA_AGE_MS;
      v.bridgeTime = (const char*)(doc["time"] | "--/--/---- --:--:--");
      // Take the clock from the bridge (NTP or inverter RTC); no internet needed here.
      const uint32_t epoch = doc["epoch"] | 0u;
      if (epoch > 1700000000u && labs((long)(time(nullptr) - (time_t)epoch)) > 2) {
        struct timeval tv = {(time_t)epoch, 0};
        settimeofday(&tv, nullptr);
      }
      v.pv1W = doc["pv1_w"] | 0.0f; v.pv2W = doc["pv2_w"] | 0.0f; v.pv3W = doc["pv3_w"] | 0.0f;
      v.pvW = doc["pv_total_w"] | 0.0f; v.pvToday = doc["pv_today_kwh"] | 0.0f;
      v.pv1V = doc["pv1_v"] | 0.0f; v.pv2V = doc["pv2_v"] | 0.0f; v.pv3V = doc["pv3_v"] | 0.0f;
      v.gridW = doc["grid_w"] | 0.0f; v.gridOn = doc["grid_on"] | false;
      v.loadW = doc["load_w"] | 0.0f; v.soc = doc["battery_soc"] | 0;
      v.battV = doc["battery_v"] | 0.0f; v.battW = doc["battery_w"] | 0.0f;
      v.battTemp = doc["battery_temp_c"].is<float>() ? doc["battery_temp_c"].as<float>() : NAN;
    } else markOffline();
  } else {
    markOffline();
    Serial.printf("HTTP %s -> %d\n", apiUrl.c_str(), v.httpCode);
    // re-resolve mDNS after repeated failures (bridge may have a new DHCP lease)
    if (++httpFailures >= 3 && !USE_BRIDGE_AP && !strlen(BRIDGE_IP)) { apiUrl = ""; httpFailures = 0; }
  }
  http.end();
}

// Same command sequence as esp_lcd_new_panel_st7789() + init in the
// manufacturer's nicemcu_display.cpp.
void panelFactoryInit() {
  tft.writecommand(0x01); delay(150);                 // SWRESET -> factory registers
  tft.writecommand(0x11); delay(120);                 // SLPOUT
  tft.writecommand(0x3A); tft.writedata(0x55);        // COLMOD 16-bit RGB565
  tft.writecommand(0x21);                             // INVON (as manufacturer)
  tft.writecommand(0x13);                             // NORON
  tft.writecommand(0x29); delay(20);                  // DISPON
  tft.setRotation(1);                                 // MADCTL incl. colour order
}

void setup() {
  Serial.begin(115200);
  tft.init();                 // also pulses GPIO2, resetting display + touch
  tft.setRotation(1);         // 320x240 landscape
  if (PANEL_FACTORY_INIT) panelFactoryInit();
  tft.fillScreen(C_BG);
  initBacklight();

  cv.setColorDepth(16);
  hd.setColorDepth(16);
  if (!cv.createSprite(CV_W, CV_H) || !hd.createSprite(320, HDR_H))
    Serial.println("Sprite allocation failed");

  delay(50);
  pinMode(TOUCH_INT, INPUT);
  Wire.begin(TOUCH_SDA, TOUCH_SCL, 400000);

  drawDashboard(true);

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  setenv("TZ", TIMEZONE, 1);
  tzset();
}

void loop() {
  static uint32_t lastFetch = 0, lastWiFiRetry = 0, lastClock = 0;
  const uint32_t now = millis();

  if (WiFi.status() != WL_CONNECTED && now - lastWiFiRetry >= WIFI_RETRY_MS) {
    lastWiFiRetry = now;
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  }

  handleTouch();

  if (infoMode && now - infoSince > INFO_TIMEOUT_MS) {
    infoMode = false;
    drawDashboard(true);
  }

  if (now - lastFetch >= FETCH_INTERVAL_MS) {
    lastFetch = now;
    fetchData();
    if (!infoMode) drawDashboard(false);
    lastClock = now;
  } else if (now - lastClock >= 1000) {
    lastClock = now;
    v.wifi = (WiFi.status() == WL_CONNECTED);
    drawHeader();
  }
  delay(5);
}
