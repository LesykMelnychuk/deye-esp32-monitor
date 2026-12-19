/*
  ESP32 #1: Deye SUN-12K-SG02LP1-EU-AM3-P -> TTL485 V2.0 -> Wi-Fi JSON server
  Libraries: ModbusMaster (Doc Walker), ArduinoJson 7.x
  Board: any classic ESP32 dev board (esp32dev)

  TTL485 V2.0 module (automatic flow control, no DE/RE pin):
    VCC -> 3V3, GND -> GND
    TXD -> GPIO16 (ESP32 RX2)
    RXD -> GPIO17 (ESP32 TX2)
    A+/B- -> inverter RS485 (Modbus) port, see README
  If your transceiver has a DE/RE pin (MAX485/MAX3485 board), tie DE+/RE
  together to a GPIO and set RS485_DIR_PIN to that GPIO.

  Read-only: this firmware only reads holding registers (function 0x03).
  It never writes inverter settings.

  Endpoints:
    /api                    dashboard JSON
    /reg?start=169&count=10 raw holding-register dump (read-only, for checking scaling)
*/

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <ModbusMaster.h>
#include <ArduinoJson.h>
#include <time.h>
#include <esp_sntp.h>
#include <math.h>

// ---------- CHANGE THESE ----------
// Network mode. Default: home Wi-Fi only (best range, the router covers the house).
// USE_OWN_AP = true additionally runs the bridge's own access point "Deye-Monitor"
// (IP 192.168.4.1) so the dashboard works without the router (shorter range).
constexpr bool USE_OWN_AP = false;
const char* AP_SSID = "Deye-Monitor";
const char* AP_PASS = "Local_Wifi_Pass";   // min. 8 characters
constexpr uint8_t AP_CHANNEL = 6;         // used while not connected to home Wi-Fi
// Home Wi-Fi: dashboard link, internet time (NTP), access from phone/PC.
constexpr bool USE_HOME_WIFI = true;
const char* WIFI_SSID = "My_WiFi";
const char* WIFI_PASS = "My_Pass";
const char* MDNS_NAME = "deye-monitor";        // http://deye-monitor.local/api
const char* TIMEZONE  = "EET-2EEST,M3.5.0/3,M10.5.0/4"; // POSIX TZ string
constexpr uint8_t  DEYE_MODBUS_ID = 1;         // inverter Modbus address (default 1)
constexpr uint32_t DEYE_BAUD = 9600;           // Deye default 9600 8N1
// Register 169 (grid) reads 10x too low on this inverter (0.49 kW vs 4.9 kW on its
// screen), so it is multiplied by 10. Set back to 1.0 if the grid is now 10x too high.
constexpr float GRID_POWER_SCALE = 10.0f;
// Register 178 (load) reads 10x too low on this inverter (0.03 kW vs 0.26 kW on its
// screen), so it is multiplied by 10. Set back to 1.0 if the load is now 10x too high.
constexpr float LOAD_POWER_SCALE = 10.0f;
// -1 = auto-direction module (TTL485 V2.0). Set a GPIO for MAX485-style DE/RE.
constexpr int RS485_DIR_PIN = -1;
// ----------------------------------

constexpr int RS485_RX_PIN = 16;
constexpr int RS485_TX_PIN = 17;
constexpr uint32_t POLL_INTERVAL_MS = 2000;
static_assert(USE_OWN_AP || USE_HOME_WIFI, "enable USE_OWN_AP and/or USE_HOME_WIFI");
// With the own AP on, retrying home Wi-Fi scans all channels and briefly disturbs
// the AP, so retry slowly. Without it, reconnect quickly.
constexpr uint32_t WIFI_RETRY_MS = USE_OWN_AP ? 60000 : 15000;
constexpr uint32_t CLOCK_SYNC_MS = 600000;   // copy inverter clock every 10 min if no NTP
constexpr uint32_t DATA_STALE_MS = 7000;

HardwareSerial DeyeSerial(2);
ModbusMaster deye;
WebServer server(80);

struct Telemetry {
  bool modbusOK = false;          // result of most recent complete poll
  uint32_t lastGoodMs = 0;        // last successful complete poll
  uint32_t okCount = 0, errCount = 0;
  uint8_t lastError = 0;
  uint16_t pv1W=0, pv2W=0, pv3W=0;
  float pv1V=0, pv2V=0, pv3V=0;
  float pvToday=0;
  float gridW=0, loadW=0;
  bool gridConnected=false;
  float batteryV=0, batteryTemp=NAN, batteryW=0;
  int batterySoc=0;
} data;

bool modbusBusy = false;          // guards against /reg re-entering a poll

void preTransmission()  { if (RS485_DIR_PIN >= 0) digitalWrite(RS485_DIR_PIN, HIGH); }
void postTransmission() { if (RS485_DIR_PIN >= 0) digitalWrite(RS485_DIR_PIN, LOW); }

// ModbusMaster invokes its idle callback while waiting for the RTU response.
// Keep the HTTP server responsive even during a slow inverter response.
void modbusIdle() {
  server.handleClient();
  delay(0);
}

bool readBlock(uint16_t startReg, uint16_t count) {
  const uint8_t r = deye.readHoldingRegisters(startReg, count);
  if (r != deye.ku8MBSuccess) {
    data.lastError = r;
    Serial.printf("Modbus read %u x%u failed: 0x%02X\n", startReg, count, r);
    return false;
  }
  return true;
}

bool pollDeye() {
  bool ok = true;
  modbusBusy = true;

  // 108..113: daily PV energy at 108; PV1/2/3 voltage at 109, 111, 113.
  if (readBlock(108, 6)) {
    data.pvToday = deye.getResponseBuffer(0) * 0.1f;
    data.pv1V = deye.getResponseBuffer(1) * 0.1f;
    data.pv2V = deye.getResponseBuffer(3) * 0.1f;
    data.pv3V = deye.getResponseBuffer(5) * 0.1f;
  } else ok = false;

  // 169..178: total grid power at 169, total load power at 178.
  if (readBlock(169, 10)) {
    data.gridW = (float)(int16_t)deye.getResponseBuffer(0) * GRID_POWER_SCALE;
    data.loadW = (float)(int16_t)deye.getResponseBuffer(9) * LOAD_POWER_SCALE;
  } else ok = false;

  // 182..194: battery temp/voltage/SOC, PV1-3 power, battery power, grid relay.
  if (readBlock(182, 13)) {
    const uint16_t t = deye.getResponseBuffer(0);
    data.batteryTemp = (t == 0 || t == 0xFFFF) ? NAN : ((int32_t)t - 1000) * 0.1f;
    data.batteryV   = deye.getResponseBuffer(1) * 0.01f;
    data.batterySoc = (int)deye.getResponseBuffer(2);
    data.pv1W = deye.getResponseBuffer(4);   // 186
    data.pv2W = deye.getResponseBuffer(5);   // 187
    data.pv3W = deye.getResponseBuffer(6);   // 188
    data.batteryW = (float)(int16_t)deye.getResponseBuffer(8);  // 190, + discharge / - charge
    data.gridConnected = (deye.getResponseBuffer(12) & 0x0001) != 0;  // 194
  } else ok = false;

  modbusBusy = false;
  data.modbusOK = ok;
  if (ok) { data.lastGoodMs = millis(); data.okCount++; }
  else data.errCount++;
  return ok;
}

bool clockValid() { return time(nullptr) > 1700000000; }   // after Nov 2023
bool ntpSynced = false;

// Deye RTC, registers 22..24: (year-2000)<<8|month, day<<8|hour, minute<<8|second.
// Used as the time source when there is no internet (standalone AP mode).
void syncClockFromInverter() {
  if (modbusBusy) return;
  modbusBusy = true;
  const bool ok = readBlock(22, 3);
  modbusBusy = false;
  if (!ok) return;
  const uint16_t r0 = deye.getResponseBuffer(0), r1 = deye.getResponseBuffer(1),
                 r2 = deye.getResponseBuffer(2);
  struct tm t = {};
  t.tm_year = 100 + (r0 >> 8);
  t.tm_mon  = (r0 & 0xFF) - 1;
  t.tm_mday = r1 >> 8;
  t.tm_hour = r1 & 0xFF;
  t.tm_min  = r2 >> 8;
  t.tm_sec  = r2 & 0xFF;
  t.tm_isdst = -1;
  if (t.tm_year < 123 || t.tm_mon < 0 || t.tm_mon > 11 || t.tm_mday < 1 || t.tm_mday > 31 ||
      t.tm_hour > 23 || t.tm_min > 59 || t.tm_sec > 59) {
    Serial.printf("Inverter clock invalid: %04X %04X %04X\n", r0, r1, r2);
    return;
  }
  const time_t epoch = mktime(&t);          // inverter clock is local time (TIMEZONE)
  struct timeval tv = {epoch, 0};
  settimeofday(&tv, nullptr);
  Serial.println("Clock set from inverter RTC");
}

String localTimeString() {
  struct tm t;
  if (!getLocalTime(&t, 10)) return String("--/--/---- --:--:--");
  char b[24];
  strftime(b, sizeof(b), "%d/%m/%Y %H:%M:%S", &t);
  return String(b);
}

void handleApi() {
  const uint32_t now = millis();
  const uint32_t age = data.lastGoodMs == 0 ? UINT32_MAX : now - data.lastGoodMs;
  const bool fresh = data.modbusOK && age <= DATA_STALE_MS;

  JsonDocument doc;
  doc["ok"] = fresh;
  doc["wifi"] = (WiFi.status() == WL_CONNECTED);   // home Wi-Fi link of the bridge
  doc["epoch"] = clockValid() ? (uint32_t)time(nullptr) : 0;
  doc["deye"] = fresh;
  doc["time"] = localTimeString();
  doc["age_ms"] = age;
  doc["pv1_w"] = data.pv1W; doc["pv2_w"] = data.pv2W; doc["pv3_w"] = data.pv3W;
  doc["pv1_v"] = data.pv1V; doc["pv2_v"] = data.pv2V; doc["pv3_v"] = data.pv3V;
  doc["pv_total_w"] = (uint32_t)data.pv1W + data.pv2W + data.pv3W;
  doc["pv_today_kwh"] = data.pvToday;
  doc["grid_w"] = data.gridW;            // + import / - export
  doc["grid_on"] = data.gridConnected;
  doc["load_w"] = data.loadW;
  doc["battery_soc"] = data.batterySoc;
  doc["battery_v"] = data.batteryV;
  doc["battery_w"] = data.batteryW;      // + discharge / - charge
  if (isnan(data.batteryTemp)) doc["battery_temp_c"] = nullptr;
  else doc["battery_temp_c"] = data.batteryTemp;
  doc["modbus_ok_count"] = data.okCount;
  doc["modbus_err_count"] = data.errCount;
  doc["modbus_last_error"] = data.lastError;

  String json;
  serializeJson(doc, json);
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", json);
}

// Read-only raw register dump, used to verify register addresses and scaling.
void handleReg() {
  if (modbusBusy) { server.send(503, "text/plain", "Modbus busy, retry"); return; }
  const long start = server.hasArg("start") ? server.arg("start").toInt() : 0;
  long count = server.hasArg("count") ? server.arg("count").toInt() : 1;
  if (start < 0 || start > 65535 || count < 1 || count > 60) {
    server.send(400, "text/plain", "start 0..65535, count 1..60");
    return;
  }
  modbusBusy = true;
  const uint8_t r = deye.readHoldingRegisters((uint16_t)start, (uint16_t)count);
  modbusBusy = false;
  if (r != deye.ku8MBSuccess) {
    server.send(502, "text/plain", String("Modbus error 0x") + String(r, HEX));
    return;
  }
  String out;
  for (long i = 0; i < count; ++i) {
    const uint16_t v = deye.getResponseBuffer(i);
    out += String(start + i) + " = " + String(v) + " (signed " + String((int16_t)v) + ")\n";
  }
  server.send(200, "text/plain", out);
}

void handleRoot() {
  server.send(200, "text/plain", "Deye ESP32 bridge is running. JSON: /api  Raw: /reg?start=169&count=10");
}

void setup() {
  Serial.begin(115200);
  if (RS485_DIR_PIN >= 0) {
    pinMode(RS485_DIR_PIN, OUTPUT);
    digitalWrite(RS485_DIR_PIN, LOW); // receive mode
  }

  DeyeSerial.begin(DEYE_BAUD, SERIAL_8N1, RS485_RX_PIN, RS485_TX_PIN);
  deye.begin(DEYE_MODBUS_ID, DeyeSerial);
  deye.preTransmission(preTransmission);
  deye.postTransmission(postTransmission);
  deye.idle(modbusIdle);

  WiFi.mode(!USE_OWN_AP ? WIFI_STA : (USE_HOME_WIFI ? WIFI_AP_STA : WIFI_AP));
  WiFi.setHostname(MDNS_NAME);
  WiFi.setSleep(false);
  if (USE_OWN_AP) {
    WiFi.softAP(AP_SSID, AP_PASS, AP_CHANNEL, 0, 4);
    Serial.printf("Own AP \"%s\" up: http://%s/api\n", AP_SSID, WiFi.softAPIP().toString().c_str());
  }
  if (USE_HOME_WIFI) {
    // With the own AP, reconnect only from loop() (slowly) so the AP isn't disturbed.
    WiFi.setAutoReconnect(!USE_OWN_AP);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  }

  configTzTime(TIMEZONE, "pool.ntp.org", "time.google.com");
  sntp_set_time_sync_notification_cb([](struct timeval*) { ntpSynced = true; });

  server.on("/", handleRoot);
  server.on("/api", handleApi);
  server.on("/reg", handleReg);
  server.begin();

  Serial.println("Deye bridge started; waiting for Wi-Fi and Modbus data.");
}

void loop() {
  server.handleClient();

  static uint32_t lastPoll = 0;
  static uint32_t lastWifiAttempt = 0;
  static uint32_t lastClockSync = 0;
  static bool mdnsStarted = false;
  const uint32_t now = millis();

  if (!mdnsStarted) {   // mDNS answers on both the AP and the home network
    mdnsStarted = MDNS.begin(MDNS_NAME);
    if (mdnsStarted) MDNS.addService("http", "tcp", 80);
  }

  if (!USE_HOME_WIFI) {
    // standalone: nothing to reconnect
  } else if (WiFi.status() == WL_CONNECTED) {
    static IPAddress shownIp;
    if (WiFi.localIP() != shownIp) {
      shownIp = WiFi.localIP();
      Serial.printf("Home Wi-Fi OK, IP %s  ->  http://%s/api  or  http://%s.local/api\n",
                    shownIp.toString().c_str(), shownIp.toString().c_str(), MDNS_NAME);
    }
  } else if (now - lastWifiAttempt >= WIFI_RETRY_MS) {
    lastWifiAttempt = now;
    Serial.println(USE_OWN_AP ? "Home Wi-Fi not connected; retrying (own AP stays up)..."
                              : "Home Wi-Fi not connected; retrying...");
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  }

  // No internet time -> use the inverter's clock (retry every 30 s until set, then every 10 min).
  if (!ntpSynced && (lastClockSync == 0 ||
                     now - lastClockSync >= (clockValid() ? CLOCK_SYNC_MS : 30000))) {
    lastClockSync = now ? now : 1;
    syncClockFromInverter();
  }

  if (now - lastPoll >= POLL_INTERVAL_MS) {
    lastPoll = now;
    const bool ok = pollDeye();
    Serial.printf("Modbus=%s PV=%luW GRID=%.0fW LOAD=%.0fW BAT=%.0fW SOC=%d%%\n",
      ok ? "OK" : "ERR",
      (unsigned long)data.pv1W + data.pv2W + data.pv3W,
      data.gridW, data.loadW, data.batteryW, data.batterySoc);
  }
  delay(1);
}
