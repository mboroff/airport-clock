// airport_clock_tft_V9.ino
// Airport Clock V9: 4.0" 480x320 ST7796S touch screen + DS3231 RTC + phone web interface.
//
// Type an airport code or a city on the touch keypad (or on your phone). The screen shows LOCAL and
// UTC time side by side with the UTC offset and DST flag.
//
// Hardware (same wiring as the TFT clock):  SCK 18, MISO 19, MOSI 23 shared by TFT, touch and SD card.
//   TFT: CS 5, DC 2, RST 4, LED 32     Touch (XPT2046): CS 21     SD card: CS 17
//   DS3231 RTC (I2C):  SDA 25, SCL 26, 3V3, GND
// SD card: the "ac" folder from build_data.py (or its files directly) at the card root.
//
// Keypad:  ABC/123 switches between letters and digits+punctuation.  CODE = look up an airport code,
//          NAME = search city / airport name, ENTER (digit page) = smart search.  PHONE = start the clock's
//          own Wi-Fi network so a phone can mirror the screen, edit entries and set the time.
// Time:    kept by the DS3231. If it is missing or unset the clock can be set from the phone page, or by
//          internet time using a Wi-Fi network saved from the phone page.
// Serial Monitor (115200): k = redo touch calibration, rtc / rtcset / rtcsync, ntp, phone, set YYYY-MM-DD HH:MM:SS,
//          or type a code / name and press Enter.
#include <SPI.h>
#include <SD.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <Wire.h>
#include <sys/time.h>
#include <time.h>
#include "ac_core.h"
#include "ac_user.h"
#include "web_ui.h"
// configTime() leaves the SNTP service running, re-syncing hourly on any later
// Wi-Fi connection without updating the RTC or the time-source tag. We stop it
// after each sync. Core 3.x must use esp_sntp_stop(): it takes the TCP/IP lock,
// and calling lwIP's sntp_stop() directly asserts and reboots the board.
#include <esp_idf_version.h>
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 1, 0)
#include <esp_sntp.h>
#define AC_HAVE_ESP_SNTP_STOP 1
#else
#include <lwip/apps/sntp.h>
#endif

#define ENABLE_QR 1        // draw a Wi-Fi QR code on the PHONE screen. If it will not compile, set this to 0.
#define SW_VERSION "V9"

#define DISPLAY_ROTATION       1
#define TOUCH_OFFSET_ROTATION  6   // 6 mirrors touch X-axis to match MADCTL_VAL 0xA8 (try 4 if Y is flipped)
#define MADCTL_VAL             0xA8
#define CAL_KEY  ((DISPLAY_ROTATION << 16) | (TOUCH_OFFSET_ROTATION << 8) | MADCTL_VAL)  // saved touch cal is only valid for this exact geometry

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796  _panel;
  lgfx::Bus_SPI       _bus;
  lgfx::Touch_XPT2046 _touch;
public:
  LGFX() {
    {
      auto cfg = _bus.config();
      cfg.spi_host   = SPI3_HOST;
      cfg.spi_mode   = 0;
      cfg.freq_write = 20000000;
      cfg.freq_read  = 10000000;
      cfg.pin_sclk   = 18;
      cfg.pin_mosi   = 23;
      cfg.pin_miso   = 19;
      cfg.pin_dc     = 2;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    {
      auto cfg = _panel.config();
      cfg.pin_cs       = 5;
      cfg.pin_rst      = 4;
      cfg.pin_busy     = -1;
      cfg.panel_width  = 320;
      cfg.panel_height = 480;
      cfg.readable     = false;
      cfg.invert       = false;
      cfg.rgb_order    = false;
      cfg.bus_shared   = true;
      _panel.config(cfg);
    }
    {
      auto cfg = _touch.config();
      cfg.x_min = 300;  cfg.x_max = 3900;
      cfg.y_min = 300;  cfg.y_max = 3900;
      cfg.pin_int = -1;
      cfg.bus_shared = true;
      cfg.offset_rotation = TOUCH_OFFSET_ROTATION;
      cfg.spi_host = SPI3_HOST;
      cfg.freq = 1000000;
      cfg.pin_sclk = 18;
      cfg.pin_mosi = 23;
      cfg.pin_miso = 19;
      cfg.pin_cs   = 21;
      _touch.config(cfg);
      _panel.setTouch(&_touch);
    }
    setPanel(&_panel);
  }
};
LGFX tft;

static void setDisplay() {
  tft.setRotation(DISPLAY_ROTATION);
  tft.startWrite();
  tft.writeCommand(0x36);
  tft.writeData(MADCTL_VAL);
  tft.endWrite();
}

using ac::Rec; using ac::Zone; using ac::Local;
using ac::REC_LEN; using ac::IDX_LEN; using ac::KEY_W;
using ac::OFF_IATA; using ac::OFF_ICAO; using ac::WDAY;

#define TFT_BL_PIN   32
#define TFT_CS_PIN   5
#define TOUCH_CS_PIN 21
#define SD_CS_PIN    17
#define BG        TFT_BLACK
#define C_LOCAL   0x07E0     // green
#define C_UTC     0x07FF     // cyan
#define C_KEY     0x2945
#define C_KEYHI   0x5AEB
#define C_OUT     0x7BEF
#define C_CODE    0x0400
#define C_NAME    0x000F


static bool apStart();
static void apStop();
static void drawAll();
static void drawPhoneScreen();
static void phoneToggle();
static bool startSyncSaved();   // start async NTP sync; serviceNtp() in loop() drives it
static void setStatus(const char *m, uint32_t ms);

// ---------------------------------------------------------------- SD data
static File fIata, fIcao, fNames;
static uint32_t nIata = 0, nIcao = 0, nNames = 0;
static char base[8] = "/ac";
static bool sdReady = false;

static bool rdIata(uint32_t i, char *b) { fIata.seek((uint32_t)(i * REC_LEN)); return fIata.read((uint8_t *)b, REC_LEN) == (int)REC_LEN; }
static bool rdIcao(uint32_t i, char *b) { fIcao.seek((uint32_t)(i * REC_LEN)); return fIcao.read((uint8_t *)b, REC_LEN) == (int)REC_LEN; }
static bool rdName(uint32_t i, char *b) { fNames.seek((uint32_t)(i * IDX_LEN)); return fNames.read((uint8_t *)b, IDX_LEN) == (int)IDX_LEN; }

static bool initSD() {
  sdReady = false;
  pinMode(SD_CS_PIN, OUTPUT); digitalWrite(SD_CS_PIN, HIGH);
  SPI.begin(18, 19, 23, SD_CS_PIN);
  bool ok = SD.begin(SD_CS_PIN, SPI, 10000000, "/sd", 12);
  if (!ok) { SD.end(); delay(200); ok = SD.begin(SD_CS_PIN, SPI, 4000000, "/sd", 12); }
  if (!ok) { SD.end(); Serial.println("[SD] card not found"); return false; }
  if (SD.exists("/ac/iata.dat")) strcpy(base, "/ac"); else if (SD.exists("/iata.dat")) strcpy(base, ""); else strcpy(base, "/ac");
  char p[64];
  snprintf(p, sizeof p, "%s/iata.dat", base);  fIata = SD.open(p, FILE_READ);
  snprintf(p, sizeof p, "%s/icao.dat", base);  fIcao = SD.open(p, FILE_READ);
  snprintf(p, sizeof p, "%s/names.idx", base); fNames = SD.open(p, FILE_READ);
  if (!fIata || !fIcao || !fNames) {
    // Close whatever did open and unmount, so the retry loop in setup() does not
    // leak file handles until no further attempt can ever succeed.
    if (fIata) fIata.close(); if (fIcao) fIcao.close(); if (fNames) fNames.close();
    SD.end();
    Serial.println("[SD] data files missing"); return false;
  }
  if (fIata.size() % REC_LEN || fIcao.size() % REC_LEN || fNames.size() % IDX_LEN)
    Serial.println("[SD] WARNING: a data file size is not a whole number of records (truncated copy?)");
  nIata = fIata.size() / REC_LEN; nIcao = fIcao.size() / REC_LEN; nNames = fNames.size() / IDX_LEN;
  Serial.printf("[SD] ready: %u airports, %u icao, %u name keys (folder '%s')\n", (unsigned)nIata, (unsigned)nIcao, (unsigned)nNames, base[0] ? base : "/");
  sdReady = nIata > 0 && nIcao > 0 && nNames > 0;
  if (!sdReady) { fIata.close(); fIcao.close(); fNames.close(); SD.end(); }
  return sdReady;
}

// ---------------------------------------------------------------- time zone cache
static uint8_t *zoneBuf = nullptr;
static char zoneName[40] = "";
static Zone zone;
static bool loadZone(const char *name) {
  if (zoneBuf && !strcmp(name, zoneName) && zone.ok) return true;   // cached zone keeps working if the card goes away
  if (!sdReady) return false;
  if (zoneBuf) { free(zoneBuf); zoneBuf = nullptr; }
  zoneName[0] = 0; zone = Zone();
  char path[96]; snprintf(path, sizeof path, "%s/zones/%s", base, name);
  File f = SD.open(path, FILE_READ);
  if (!f) { Serial.printf("[ZONE] cannot open %s\n", path); return false; }
  size_t len = f.size();
  zoneBuf = (uint8_t *)malloc(len ? len : 1);
  if (!zoneBuf) { f.close(); return false; }
  size_t got = f.read(zoneBuf, len); f.close();
  if (got != len) {   // never parse a partly-read (partly uninitialized) buffer
    Serial.printf("[ZONE] short read on %s (%u of %u bytes)\n", path, (unsigned)got, (unsigned)len);
    free(zoneBuf); zoneBuf = nullptr; return false;
  }
  if (!ac::zoneParse(zoneBuf, len, zone)) { Serial.printf("[ZONE] bad file %s\n", path); return false; }
  strncpy(zoneName, name, sizeof zoneName - 1); zoneName[sizeof zoneName - 1] = 0;
  return true;
}

static int64_t utcNow() { struct timeval tv; gettimeofday(&tv, nullptr); return tv.tv_sec; }
static bool clockIsSet() { return utcNow() > ac::EPOCH_MIN_SET; }
static void setUtc(int64_t t) { struct timeval tv; tv.tv_sec = (time_t)t; tv.tv_usec = 0; settimeofday(&tv, nullptr); }

// ---------------------------------------------------------------- DS3231 RTC (I2C, address 0x68)
// Wiring: SDA = GPIO 25 (the chime board's "LRC" pad), SCL = GPIO 26 ("BLK" pad), VCC = 3V3, GND.
#define RTC_SDA  25
#define RTC_SCL  26
#define RTC_ADDR 0x68
static bool rtcPresent = false, rtcValid = false, srcDirty = false;
static bool ntpBusy = false;               // NTP sync in progress: web reads OK, web writes refused
static bool scanRunning = false;           // async Wi-Fi scan in progress (see hScan)
static char timeSrc[6] = "----";                     // where the clock last got its time: RTC, NTP, MAN
static void setTimeSrc(const char *s) { if (strcmp(timeSrc, s)) { strncpy(timeSrc, s, 5); timeSrc[5] = 0; srcDirty = true; } }
static uint8_t bcd2bin(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
static uint8_t bin2bcd(uint8_t v) { return ((v / 10) << 4) | (v % 10); }
static bool bcdOk(uint8_t v) { return (v & 15) <= 9 && (v >> 4) <= 9; }   // both nibbles decimal digits
static bool rtcReadRegs(uint8_t reg, uint8_t *buf, uint8_t n) {
  Wire.beginTransmission(RTC_ADDR); Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)RTC_ADDR, (int)n) != (int)n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}
static bool rtcWriteRegs(uint8_t reg, const uint8_t *buf, uint8_t n) {
  Wire.beginTransmission(RTC_ADDR); Wire.write(reg);
  for (uint8_t i = 0; i < n; i++) Wire.write(buf[i]);
  return Wire.endTransmission() == 0;
}
static bool rtcGet(int64_t &t, bool &osf) {          // osf = oscillator-stop flag (time not trustworthy)
  uint8_t b[7], st;
  if (!rtcReadRegs(0x00, b, 7) || !rtcReadRegs(0x0F, &st, 1)) return false;
  osf = (st & 0x80) != 0;
  // Reject non-BCD register contents (flat battery, wiring glitch) instead of
  // converting them into a plausible-looking wrong time.
  if (!bcdOk(b[0] & 0x7F) || !bcdOk(b[1] & 0x7F) || !bcdOk(b[4] & 0x3F) || !bcdOk(b[5] & 0x1F) || !bcdOk(b[6])) return false;
  int sec = bcd2bin(b[0] & 0x7F), mi = bcd2bin(b[1] & 0x7F), h;
  if (b[2] & 0x40) {
    if (!bcdOk(b[2] & 0x1F)) return false;
    int h12 = bcd2bin(b[2] & 0x1F);
    if (h12 < 1 || h12 > 12) return false;
    h = (b[2] & 0x20) ? (h12 % 12) + 12 : h12 % 12;
  } else {
    if (!bcdOk(b[2] & 0x3F)) return false;
    h = bcd2bin(b[2] & 0x3F);
  }
  int d = bcd2bin(b[4] & 0x3F), mo = bcd2bin(b[5] & 0x1F), y = 2000 + bcd2bin(b[6]);
  if (!ac::validCivil(y, mo, d, h, mi, sec)) return false;   // Feb 31, 24:00, 60 seconds, ...
  t = ac::epochFromCivil(y, mo, d, h, mi, sec);
  return true;
}
static bool rtcSet(int64_t t) {
  // The DS3231 year register holds 2000-2099; refuse anything outside it rather than
  // writing invalid BCD (2100 would encode as 0xA0 and read back as 2000).
  if (t < 946684800LL || t > ac::EPOCH_MAX_RTC) return false;
  int64_t days = t / 86400; int sod = (int)(t % 86400);
  int y; unsigned m, d; ac::civilFromDays(days, y, m, d);
  int wd = (int)((days + 4) % 7);                    // 0 = Sunday
  uint8_t b[7] = { bin2bcd(sod % 60), bin2bcd((sod / 60) % 60), bin2bcd(sod / 3600), (uint8_t)(wd + 1),
                   bin2bcd((uint8_t)d), bin2bcd((uint8_t)m), bin2bcd((uint8_t)(y - 2000)) };
  if (!rtcWriteRegs(0x00, b, 7)) return false;
  uint8_t st; if (rtcReadRegs(0x0F, &st, 1)) { st &= (uint8_t)~0x80; rtcWriteRegs(0x0F, &st, 1); }   // clear oscillator-stop flag
  return true;
}
static float rtcTempC() {
  uint8_t b[2]; if (!rtcReadRegs(0x11, b, 2)) return -999;
  return (int8_t)b[0] + (b[1] >> 6) * 0.25f;
}
// Set the system clock from the RTC, aligned to the RTC's own second tick (error a few ms, not up to 1 s).
static bool rtcSyncSystem() {
  int64_t t0, t1; bool o;
  if (!rtcGet(t0, o) || o) return false;
  uint32_t start = millis(); t1 = t0;
  while (millis() - start < 1200) { delay(2); if (!rtcGet(t1, o)) return false; if (t1 != t0) break; }
  if (t1 == t0) return false;
  setUtc(t1);
  return true;
}
// Queue a write of the system clock into the RTC at the next system second boundary,
// so the two agree, without blocking the caller (web handler, NTP sync) for up to a
// second waiting for that boundary. loop() services the queue; powering off within
// that second is the only way the write is lost.
static bool rtcStorePending = false;
static char rtcStoreSrc[6] = "";
static int64_t rtcStoreAfter = 0;
static void rtcStore(const char *src) {
  setTimeSrc(src);
  if (!rtcPresent || !clockIsSet()) return;
  strncpy(rtcStoreSrc, src, sizeof rtcStoreSrc - 1); rtcStoreSrc[sizeof rtcStoreSrc - 1] = 0;
  rtcStoreAfter = utcNow();
  rtcStorePending = true;
}
static void serviceRtcStore() {
  if (ntpBusy) return;   // system clock is zeroed mid-sync; write once it settles
  if (!rtcStorePending || utcNow() == rtcStoreAfter) return;
  rtcStorePending = false;
  if (rtcSet(utcNow())) { rtcValid = true; Serial.printf("[RTC] set from %s\n", rtcStoreSrc); }
  else Serial.println("[RTC] write failed");
}
static void rtcInit() {
  Wire.begin(RTC_SDA, RTC_SCL); Wire.setClock(100000);
  Wire.beginTransmission(RTC_ADDR); rtcPresent = (Wire.endTransmission() == 0);
  if (!rtcPresent) { Serial.println("[RTC] DS3231 not found at 0x68 (check SDA=25, SCL=26, 3V3, GND)"); return; }
  int64_t t; bool osf;
  if (!rtcGet(t, osf)) { Serial.println("[RTC] found, but reading it failed"); return; }
  rtcValid = !osf && t > ac::EPOCH_MIN_SET;
  Serial.printf("[RTC] found. Time valid: %s\n", rtcValid ? "yes" : (osf ? "NO (oscillator stopped - battery was missing or flat)" : "NO (looks unset)"));
  if (rtcValid && rtcSyncSystem()) setTimeSrc("RTC");
}
static void rtcReport() {
  Serial.printf("[RTC] present: %s   valid: %s   source: %s\n", rtcPresent ? "yes" : "no", rtcValid ? "yes" : "no", timeSrc);
  if (!rtcPresent) return;
  int64_t t; bool osf; char a[24], b[24];
  if (rtcGet(t, osf)) {
    ac::fmtDateTime(a, t, 0);
    Serial.printf("[RTC] RTC time   : %s UTC%s\n", a, osf ? "   (oscillator-stop flag SET)" : "");
    if (clockIsSet()) { ac::fmtDateTime(b, utcNow(), 0); Serial.printf("[RTC] system time: %s UTC   (system - RTC = %lld s)\n", b, (long long)(utcNow() - t)); }
  } else Serial.println("[RTC] read failed");
  Serial.printf("[RTC] temperature: %.2f C\n", rtcTempC());
}

// ---------------------------------------------------------------- Wi-Fi time sync (saved network, no secrets in code)
static Preferences prefs;                  // settings kept in the ESP32's flash (survive an SD card swap)
static bool apOn = false;                  // the clock's own phone-link network is running

static void wifiStaDone() {
  if (apOn) WiFi.disconnect(false, true);                  // keep the phone link, drop the router connection
  else { WiFi.disconnect(true, true); WiFi.mode(WIFI_OFF); }
}
// Async NTP sync: startNtp() kicks it off, serviceNtp() (called every loop pass)
// drives it. Touch, TFT clock, keypad search and the phone page all stay live;
// only time/entry/Wi-Fi changes are refused while ntpBusy. The result is left in
// ntpResultPending/ntpResultOk for loop() to announce.
enum NtpState { NTP_IDLE, NTP_CONNECTING, NTP_WAITING };
static NtpState ntpState = NTP_IDLE;
static uint32_t ntpPhaseStartMs = 0, ntpLastDotMs = 0;
static int64_t ntpSavedT = 0;
static bool ntpResultPending = false, ntpResultOk = false;

// What the screens should show: while waiting for NTP the system clock is zeroed
// (so its arrival is unambiguous), but the RTC-derived estimate keeps ticking.
static int64_t displayNow() {
  if (ntpState == NTP_WAITING && ntpSavedT > ac::EPOCH_MIN_SET)
    return ntpSavedT + (int64_t)((millis() - ntpPhaseStartMs) / 1000);
  return utcNow();
}
static void stopSntp() {
#if defined(AC_HAVE_ESP_SNTP_STOP)
  esp_sntp_stop();
#else
  if (sntp_enabled()) sntp_stop();
#endif
}
static void finishNtp(bool ok) {
  stopSntp();          // one sync per request; no silent hourly re-syncs later
  wifiStaDone();
  ntpState = NTP_IDLE; ntpBusy = false;
  Serial.println(ok ? "[NTP] OK" : "[NTP] FAILED");
  if (ok) { prefs.putULong("lastntp", (uint32_t)utcNow()); rtcStore("NTP"); }
  ntpResultOk = ok; ntpResultPending = true;
}
static bool startNtp(const char *ssid, const char *pass) {
  if (!ssid || !ssid[0]) { Serial.println("[WiFi] no network saved"); return false; }
  if (ntpBusy) return false;
  ntpBusy = true;
  if (scanRunning) { WiFi.scanDelete(); scanRunning = false; }   // a scan and a connect fight over the radio
  Serial.printf("[WiFi] connecting to \"%s\" ", ssid);
  WiFi.mode(apOn ? WIFI_AP_STA : WIFI_STA); WiFi.begin(ssid, pass);
  ntpState = NTP_CONNECTING;
  ntpPhaseStartMs = ntpLastDotMs = millis();
  return true;
}
static void serviceNtp() {
  if (ntpState == NTP_CONNECTING) {
    if (WiFi.status() == WL_CONNECTED) {
      Serial.println();
      ntpSavedT = utcNow();
      setUtc(0);                                        // so clockIsSet() turns true only when NTP really answers
      configTime(0, 0, "pool.ntp.org", "time.nist.gov", "time.google.com");
      ntpState = NTP_WAITING;
      ntpPhaseStartMs = millis();
    } else if (millis() - ntpPhaseStartMs >= 20000) {
      Serial.println(); Serial.println("[WiFi] FAILED");
      finishNtp(false);
    } else if (millis() - ntpLastDotMs >= 500) {
      ntpLastDotMs = millis(); Serial.print(".");
    }
  } else if (ntpState == NTP_WAITING) {
    if (clockIsSet()) {
      finishNtp(true);
    } else if (millis() - ntpPhaseStartMs >= 15000) {
      // NTP failed: restore the RTC-derived time plus the time spent trying.
      if (ntpSavedT > ac::EPOCH_MIN_SET) setUtc(ntpSavedT + (int64_t)((millis() - ntpPhaseStartMs) / 1000));
      finishNtp(false);
    }
  }
}
static bool startSyncSaved() {
  String ss = prefs.getString("ssid", ""), pp = prefs.getString("wpass", "");
  return startNtp(ss.c_str(), pp.c_str());
}

// ---------------------------------------------------------------- UI state
static Rec cur;
static bool haveCur = false, zoneReady = false;
static char input[24] = "";
static int inLen = 0;
static char lastList[20][4];
static char lastListName[20][36];
static int listCount = 0, listExtra = 0;
static char extraSeen[60][4]; static int extraSeenCount = 0;   // codes beyond the list, so duplicates are not counted twice
static bool showList = false;
static int listPage = 0;                   // TFT results page (5 per page + MORE cell when > 6 matches)
static char statusMsg[40] = "";
static uint32_t statusUntil = 0;
static int64_t lastDrawn = -1;
static bool compactTime = false;
static bool numMode = false;               // keypad page: false = letters, true = digits + punctuation
static bool phoneScreen = false;           // the "join this Wi-Fi" screen is showing
static ac::UserDb udb;                     // entries added/changed from the phone (user.csv on the SD card)
static char metaTz[12] = "?", metaBuilt[24] = "?";

// layout
static const int Y_HDR1 = 2, Y_HDR2 = 20, Y_LBL = 40, Y_TIME = 58, Y_DATE = 110, Y_IN = 130, Y_KEYS = 166;
static const int LIST_Y = 38, LIST_ROW = 28;
#define C_PHONE   0x4810
#define C_PHONEON 0xA280
#define C_MODE    0x4208

// ---- keypad (key codes: letters/digits/punctuation themselves, \b BKSP, ' ' SPACE,
//      \x01 CODE, \x02 NAME, \x03 ENTER, \x04 ABC/123 switch, \x05 PHONE) ----
static const int MAXK = 40;
static int kx[MAXK], ky[MAXK], kw[MAXK], kh[MAXK], nk = 0;
static char kc[MAXK];
static char klab[MAXK][6];
static void addKey(int x, int y, int w, int h, char code, const char *lab) {
  if (nk >= MAXK) return;
  kx[nk] = x; ky[nk] = y; kw[nk] = w; kh[nk] = h; kc[nk] = code;
  strncpy(klab[nk], lab, 5); klab[nk][5] = 0; nk++;
}
static void buildKeys() {
  nk = 0;
  const int pitch = 48, w = 44, h = 36, rp = 38, y3 = Y_KEYS + 3 * rp;
  if (!numMode) {
    const char *r0 = "QWERTYUIOP", *r1 = "ASDFGHJKL", *r2 = "ZXCVBNM";
    for (int i = 0; i < 10; i++) { char s[2] = {r0[i], 0}; addKey(2 + i * pitch, Y_KEYS, w, h, r0[i], s); }
    for (int i = 0; i < 9; i++)  { char s[2] = {r1[i], 0}; addKey(26 + i * pitch, Y_KEYS + rp, w, h, r1[i], s); }
    for (int i = 0; i < 7; i++)  { char s[2] = {r2[i], 0}; addKey(26 + i * pitch, Y_KEYS + 2 * rp, w, h, r2[i], s); }
    addKey(2,   y3, 70,  h, '\x04', "123");
    addKey(76,  y3, 100, h, ' ',    "SPACE");
    addKey(180, y3, 90,  h, '\x01', "CODE");
    addKey(274, y3, 90,  h, '\x02', "NAME");
    addKey(368, y3, 108, h, '\x05', "PHONE");
  } else {
    const char *r0 = "1234567890", *r1 = "-.'/,&";
    for (int i = 0; i < 10; i++) { char s[2] = {r0[i], 0}; addKey(2 + i * pitch, Y_KEYS, w, h, r0[i], s); }
    for (int i = 0; i < 6; i++)  { char s[2] = {r1[i], 0}; addKey(26 + i * pitch, Y_KEYS + rp, w, h, r1[i], s); }
    addKey(2,   y3, 70,  h, '\x04', "ABC");
    addKey(76,  y3, 112, h, ' ',    "SPACE");
    addKey(192, y3, 172, h, '\x03', "ENTER");
    addKey(368, y3, 108, h, '\x05', "PHONE");
  }
  addKey(366, Y_KEYS + 2 * rp, 112, h, '\b', "BKSP");
}
static void drawKey(int i, bool pressed) {
  char c = kc[i];
  uint16_t fill = pressed ? C_KEYHI
                : (c == '\x01' || c == '\x03') ? C_CODE
                : c == '\x02' ? C_NAME
                : c == '\x05' ? (apOn ? C_PHONEON : C_PHONE)
                : c == '\x04' ? C_MODE : C_KEY;
  tft.fillRoundRect(kx[i], ky[i], kw[i], kh[i], 6, fill);
  tft.drawRoundRect(kx[i], ky[i], kw[i], kh[i], 6, C_OUT);
  tft.setTextFont(strlen(klab[i]) > 1 ? 2 : 4);
  tft.setTextSize(1);
  tft.setTextDatum(MC_DATUM);
  tft.setTextPadding(0);
  tft.setTextColor(TFT_WHITE, fill);
  tft.drawString(klab[i], kx[i] + kw[i] / 2, ky[i] + kh[i] / 2);
}
static void drawKeypad() {
  tft.fillRect(0, Y_KEYS - 2, 480, 320 - (Y_KEYS - 2), BG);
  for (int i = 0; i < nk; i++) drawKey(i, false);
}

// ---- input row + status ----
static void drawInput() {
  tft.fillRoundRect(6, Y_IN, 228, 30, 6, 0x0841);
  tft.drawRoundRect(6, Y_IN, 228, 30, 6, C_OUT);
  char s[28]; snprintf(s, sizeof s, "%s_", input);
  tft.setTextFont(4); tft.setTextSize(1); tft.setTextDatum(ML_DATUM); tft.setTextPadding(0);
  tft.setTextColor(TFT_WHITE, 0x0841);
  tft.drawString(s, 14, Y_IN + 15);
}
// Draw with the current font/datum/colour, truncating with "..." to fit maxW pixels
// instead of spilling over neighbouring UI.
static void drawFitted(const char *s, int x, int y, int maxW) {
  if (tft.textWidth(s) <= maxW) { tft.drawString(s, x, y); return; }
  char buf[96]; strncpy(buf, s, sizeof buf - 1); buf[sizeof buf - 1] = 0;
  size_t len = strlen(buf);
  while (len > 4) {
    buf[--len] = 0;
    char tmp[100]; snprintf(tmp, sizeof tmp, "%s...", buf);
    if (tft.textWidth(tmp) <= maxW) { tft.drawString(tmp, x, y); return; }
  }
  tft.drawString("...", x, y);
}
static void drawStatus() {
  tft.fillRect(244, Y_IN, 236, 30, BG);               // always clear the area (no stray marks)
  if (!statusUntil || !statusMsg[0]) return;
  tft.setTextFont(2); tft.setTextSize(1); tft.setTextDatum(ML_DATUM); tft.setTextPadding(0);
  tft.setTextColor(TFT_RED, BG);
  drawFitted(statusMsg, 244, Y_IN + 15, 232);
}
static void setStatus(const char *m, uint32_t ms) {
  strncpy(statusMsg, m, sizeof statusMsg - 1); statusMsg[sizeof statusMsg - 1] = 0;
  statusUntil = millis() + ms;
  if (!phoneScreen) drawStatus();   // never paint over the phone screen; web state still carries it
}

// ---- header + panels ----
static void drawSrc() {                              // small tag, top right: where the time came from
  tft.fillRect(380, 0, 100, 18, BG);
  tft.setTextFont(2); tft.setTextSize(1); tft.setTextDatum(TR_DATUM); tft.setTextPadding(0);
  uint16_t c = !strcmp(timeSrc, "RTC") ? C_LOCAL : !strcmp(timeSrc, "NTP") ? C_UTC : (!strcmp(timeSrc, "MAN") || !strcmp(timeSrc, "PHN")) ? TFT_ORANGE : TFT_RED;
  tft.setTextColor(c, BG);
  tft.drawString(timeSrc, 476, Y_HDR1);
  if (apOn) { tft.setTextColor(TFT_ORANGE, BG); tft.drawString("WEB", 436, Y_HDR1); }
}
static void drawHeader() {
  tft.fillRect(0, 0, 480, 38, BG);
  tft.setTextFont(2); tft.setTextSize(1); tft.setTextDatum(TL_DATUM); tft.setTextPadding(0);
  if (!haveCur) { tft.setTextColor(TFT_LIGHTGREY, BG); tft.drawString(sdReady ? "Type an airport code or a city" : "No SD card - UTC clock only", 6, Y_HDR1); drawSrc(); return; }
  char l1[80], l2[80];
  snprintf(l1, sizeof l1, "%s  %s  %s", cur.iata, cur.icao[0] ? cur.icao : "----", cur.name);
  snprintf(l2, sizeof l2, "%s, %s    %s", cur.city, cur.cc, cur.tz);
  tft.setTextColor(TFT_WHITE, BG);     drawFitted(l1, 6, Y_HDR1, 368);   // leave room for the source tag
  tft.setTextColor(TFT_LIGHTGREY, BG); drawFitted(l2, 6, Y_HDR2, 468);
  drawSrc();
}
static void clearMain() { tft.fillRect(0, 38, 480, Y_IN - 38, BG); }

static void drawTimePanel(int x, int64_t t, int32_t off, uint16_t color) {
  char s[24]; int wd = ac::fmtDateTime(s, t, off);
  char hms[9]; memcpy(hms, s + 11, 8); hms[8] = 0;
  tft.setTextDatum(TL_DATUM); tft.setTextColor(color, BG);
  if (!compactTime) {
    tft.setTextFont(7); tft.setTextSize(1); tft.setTextPadding(232);
    tft.drawString(hms, x + 4, Y_TIME);
  } else {
    char hm[6]; memcpy(hm, hms, 5); hm[5] = 0;
    tft.setTextFont(7); tft.setTextSize(1); tft.setTextPadding(150);
    tft.drawString(hm, x + 4, Y_TIME);
    tft.setTextFont(4); tft.setTextPadding(60);
    tft.drawString(hms + 5, x + 170, Y_TIME + 18);
  }
  char d[32]; snprintf(d, sizeof d, "%s  %.10s", WDAY[wd], s);
  tft.setTextFont(2); tft.setTextSize(1); tft.setTextColor(TFT_LIGHTGREY, BG); tft.setTextPadding(170);
  tft.drawString(d, x + 6, Y_DATE);
  tft.setTextPadding(0);
}
static void drawClocks(int64_t t) {
  tft.setTextFont(2); tft.setTextSize(1); tft.setTextPadding(0);
  if (t <= ac::EPOCH_MIN_SET) {
    tft.setTextDatum(TL_DATUM); tft.setTextColor(TFT_RED, BG); tft.setTextPadding(400);
    tft.drawString("UTC not set. Tap PHONE, then Time and Wi-Fi", 6, 60); tft.setTextPadding(0);
    return;
  }
  if (!haveCur || !zoneReady) {
    // UTC needs no zone file: keep showing it instead of blanking both panels.
    tft.setTextDatum(TL_DATUM); tft.setTextColor(TFT_WHITE, BG); tft.setTextPadding(0);
    tft.drawString("UTC", 254, Y_LBL);
    tft.setTextDatum(TR_DATUM); tft.setTextColor(TFT_LIGHTGREY, BG); tft.setTextPadding(0);
    tft.drawString("Zulu", 474, Y_LBL);
    drawTimePanel(240, t, 0, C_UTC);
    return;
  }
  Local L;
  if (!ac::zoneLookup(zone, t, L)) return;
  char off[12]; ac::fmtOffset(off, L.off);
  tft.setTextFont(2); tft.setTextSize(1);
  tft.setTextDatum(TL_DATUM); tft.setTextColor(TFT_WHITE, BG); tft.setTextPadding(0);
  tft.drawString("LOCAL", 6, Y_LBL);
  tft.drawString("UTC", 254, Y_LBL);
  // "TZ!" = past the end of the zone file's transition table, so DST may be wrong.
  char info[48]; snprintf(info, sizeof info, "%s  UTC%s%s%s", L.abbr, off, L.dst ? "  DST" : "", L.beyondTable ? "  TZ!" : "");
  tft.setTextDatum(TR_DATUM); tft.setTextColor((L.dst || L.beyondTable) ? TFT_ORANGE : TFT_LIGHTGREY, BG); tft.setTextPadding(170);
  tft.drawString(info, 226, Y_LBL);
  tft.setTextColor(TFT_LIGHTGREY, BG);
  tft.drawString("Zulu", 474, Y_LBL);
  tft.setTextPadding(0);
  drawTimePanel(0, t, L.off, C_LOCAL);
  drawTimePanel(240, t, 0, C_UTC);
}

// ---- results list ----
static void drawList() {
  setDisplay();
  tft.fillRect(0, 38, 480, Y_IN - 38, BG);
  tft.setTextFont(2); tft.setTextSize(1); tft.setTextDatum(ML_DATUM); tft.setTextPadding(0);
  bool paged = listCount > 6;
  int pages = paged ? (listCount + 4) / 5 : 1;
  if (listPage >= pages) listPage = 0;
  int start = paged ? listPage * 5 : 0;
  int n = listCount - start; if (n > (paged ? 5 : 6)) n = paged ? 5 : 6;
  for (int i = 0; i < n; i++) {
    int x = (i % 2) * 240 + 3, y = LIST_Y + (i / 2) * LIST_ROW;
    tft.fillRoundRect(x, y, 234, LIST_ROW - 3, 5, C_KEY);
    tft.drawRoundRect(x, y, 234, LIST_ROW - 3, 5, C_OUT);
    char s[48]; snprintf(s, sizeof s, "%s  %.24s", lastList[start + i], lastListName[start + i]);
    tft.setTextColor(TFT_WHITE, C_KEY);
    drawFitted(s, x + 8, y + (LIST_ROW - 3) / 2, 218);
  }
  if (paged) {                                     // sixth cell cycles pages, wrapping to the first
    int x = 243, y = LIST_Y + 2 * LIST_ROW;
    tft.fillRoundRect(x, y, 234, LIST_ROW - 3, 5, C_MODE);
    tft.drawRoundRect(x, y, 234, LIST_ROW - 3, 5, C_OUT);
    char s[32]; snprintf(s, sizeof s, "MORE  %d/%d  >", listPage + 1, pages);
    tft.setTextColor(TFT_WHITE, C_MODE);
    tft.drawString(s, x + 8, y + (LIST_ROW - 3) / 2);
  }
}

// ---------------------------------------------------------------- user entries, settings, lookups
static void userPath(char *p, size_t n, const char *file) { snprintf(p, n, "%s/%s", base, file); }
static void loadUser() {
  udb.nrec = 0; udb.nalias = 0;
  char p[48]; userPath(p, sizeof p, "user.csv");
  File f = SD.open(p, FILE_READ);
  if (!f) return;
  char line[200];
  while (f.available()) {
    size_t n = f.readBytesUntil('\n', line, sizeof line - 1); line[n] = 0;
    while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == ' ')) line[--n] = 0;
    if (n) udb.parseLine(line);
  }
  f.close();
  Serial.printf("[USER] %d airports, %d names from %s\n", udb.nrec, udb.nalias, p);
}
static bool appendUser(const char *line) {
  if (!sdReady) return false;
  char p[48]; userPath(p, sizeof p, "user.csv");
  File f = SD.open(p, FILE_APPEND);
  if (!f) return false;
  size_t n = f.print(line); f.close();
  return n == strlen(line);
}
static void readMeta() {
  char p[48]; userPath(p, sizeof p, "meta.txt");
  File f = SD.open(p, FILE_READ);
  if (!f) return;
  while (f.available()) {
    String s = f.readStringUntil('\n'); s.trim();
    if (s.startsWith("tzdata=")) { strncpy(metaTz, s.c_str() + 7, sizeof metaTz - 1); }
    else if (s.startsWith("built_utc=")) { strncpy(metaBuilt, s.c_str() + 10, sizeof metaBuilt - 1); }
  }
  f.close();
}

static void drawAll() {
  tft.fillScreen(BG);
  drawHeader(); drawKeypad(); drawInput(); drawStatus();
  if (showList) drawList();   // a redraw must not leave the results invisible but tappable
}
static void selectRec(const ac::Rec &r) {
  cur = r;
  haveCur = true; showList = false;
  zoneReady = loadZone(cur.tz);
  if (prefs.getString("last", "") != cur.iata) prefs.putString("last", cur.iata);   // avoid an NVS write per tap
  Serial.printf("[SEL] %s %s %s (%s) zone %s\n", cur.iata, cur.icao, cur.name, cur.city, cur.tz);
  inLen = 0; input[0] = 0;
  clearMain(); drawHeader(); drawInput();
  if (!zoneReady) setStatus("Time zone file missing", 4000);
  lastDrawn = -1;
}
// Find an airport by IATA (len 3) or ICAO (len 4): your own entries first, then the SD card data.
static bool fetchByCode(const char *code, size_t len, ac::Rec &out) {
  int ui = (len == 3) ? udb.findIata(code) : udb.findIcao(code);
  if (ui >= 0) { out = udb.rec[ui]; return true; }
  if (!sdReady) return false;
  char rec[REC_LEN + 1];
  bool ok = (len == 3) ? ac::findExact(rdIata, nIata, OFF_IATA, code, 3, rec)
                       : ac::findExact(rdIcao, nIcao, OFF_ICAO, code, 4, rec);
  if (!ok) return false;
  ac::parseRec(rec, out);
  int u2 = udb.findIata(out.iata);                    // you may have changed this airport
  if (u2 >= 0) out = udb.rec[u2];
  return true;
}
static bool lookupCode(const char *code, size_t len) {
  Rec r;
  if (!fetchByCode(code, len, r)) return false;
  selectRec(r);
  return true;
}
static void addListCode(const char *code) {
  for (int k = 0; k < listCount; k++) if (!strcmp(lastList[k], code)) return;
  for (int k = 0; k < extraSeenCount; k++) if (!strcmp(extraSeen[k], code)) return;
  if (listCount < 20) strcpy(lastList[listCount++], code);
  else { if (extraSeenCount < 60) strcpy(extraSeen[extraSeenCount++], code); listExtra++; }
}
static void doCode() {
  if (inLen != 3 && inLen != 4) { setStatus("Code = 3 letters (IATA) or 4 (ICAO)", 3000); return; }
  if (!lookupCode(input, inLen)) setStatus("Code not found", 2500);
}
static void doName() {
  char key[64]; size_t kl = ac::normalizeKey(input, key, sizeof key);
  if (kl == 0) { setStatus("Type a city or airport name", 2500); return; }
  if (kl > KEY_W) kl = KEY_W;
  listCount = 0; listExtra = 0; extraSeenCount = 0; listPage = 0;
  char ucodes[40][4];
  int nu = udb.match(key, kl, ucodes, 40);
  for (int i = 0; i < nu; i++) addListCode(ucodes[i]);
  char buf[IDX_LEN + 1];
  uint32_t i = ac::lowerBound(rdName, nNames, key, kl, buf);
  for (; i < nNames; i++) {
    if (!rdName(i, buf)) break;   // SD read failed: stop rather than match stale bytes
    if (memcmp(buf, key, kl) != 0) break;
    char code[4]; memcpy(code, buf + KEY_W, 3); code[3] = 0;
    addListCode(code);
  }
  if (listCount == 0) {
    if (showList) { showList = false; clearMain(); lastDrawn = -1; }   // drop the old list so the clocks resume
    setStatus("No match", 2500); return;
  }
  if (listCount == 1 && listExtra == 0) { lookupCode(lastList[0], 3); return; }
  for (int k = 0; k < listCount; k++) {
    Rec r; lastListName[k][0] = 0;
    if (fetchByCode(lastList[k], 3, r)) { strncpy(lastListName[k], r.name, 35); lastListName[k][35] = 0; }
  }
  showList = true; drawList();
  int total = listCount + listExtra;
  if (total > 6) {
    char m[48];
    if (listCount > 6 && listExtra > 0) snprintf(m, sizeof m, "%d matches - tap MORE, or type more", total);
    else if (listCount > 6) snprintf(m, sizeof m, "%d matches - tap MORE", total);
    else snprintf(m, sizeof m, "%d matches - type more", total);
    setStatus(m, 6000);
  }
  Serial.printf("[SEARCH] \"%s\": %d matches\n", input, total);
}
static void doEnter() {                                // ENTER: a 3 or 4 character entry is tried as a code first
  if (inLen == 0) { setStatus("Type something first", 2000); return; }
  if ((inLen == 3 || inLen == 4) && lookupCode(input, inLen)) return;
  doName();
}

// ---------------------------------------------------------------- touch
static uint16_t touchCal[8];
static bool touchDown = false;
static uint32_t lastTouchPoll = 0, lastTapMs = 0;

static void runTouchCalibration() {
  setDisplay();
  tft.fillScreen(TFT_BLACK);
  tft.setTextFont(2); tft.setTextDatum(MC_DATUM); tft.setTextColor(TFT_WHITE);
  tft.drawString("Touch the tip of each arrow", 240, 160);
  tft.calibrateTouch(touchCal, TFT_WHITE, TFT_BLACK, 20);
  tft.setTouchCalibrate(touchCal);
  setDisplay();
  prefs.putBytes("touchcal", touchCal, sizeof(touchCal));
  prefs.putULong("calkey", CAL_KEY); prefs.remove("calrot");
  Serial.println("[TOUCH] calibration saved");
}
static void setupTouch() {
  int32_t tx, ty;
  bool forced = tft.getTouch(&tx, &ty);
  bool calOk = prefs.getBytesLength("touchcal") == sizeof(touchCal) && prefs.getULong("calkey", 0) == (uint32_t)CAL_KEY;
  if (!forced && calOk) {
    prefs.getBytes("touchcal", touchCal, sizeof(touchCal));
    tft.setTouchCalibrate(touchCal);
    setDisplay();
    return;
  }
  // Wait for the finger to lift, but do not hang forever on a stuck/noisy touch:
  // after 10 s, fall back to the saved calibration if there is one.
  uint32_t t0 = millis();
  while (tft.getTouch(&tx, &ty) && millis() - t0 < 10000) delay(20);
  if (tft.getTouch(&tx, &ty) && calOk) {
    Serial.println("[TOUCH] still pressed after 10 s - using saved calibration");
    prefs.getBytes("touchcal", touchCal, sizeof(touchCal));
    tft.setTouchCalibrate(touchCal);
    setDisplay();
    return;
  }
  runTouchCalibration();
}
static bool pollTap(int &x, int &y) {
  if ((uint32_t)(millis() - lastTouchPoll) < 25UL) return false;
  lastTouchPoll = millis();
  int32_t tx, ty;
  if (tft.getTouch(&tx, &ty)) {
    if (!touchDown) {
      touchDown = true;
      if ((uint32_t)(millis() - lastTapMs) > 250) { lastTapMs = millis(); x = tx; y = ty; return true; }
    }
  } else touchDown = false;
  return false;
}

static void pressKey(char c) {
  if (c == '\b') { if (inLen > 0) input[--inLen] = 0; }
  else if (c == '\x01') { doCode(); return; }
  else if (c == '\x02') { doName(); return; }
  else if (c == '\x03') { doEnter(); return; }
  else if (c == '\x04') { numMode = !numMode; buildKeys(); drawKeypad(); return; }
  else if (c == '\x05') { phoneToggle(); return; }
  else if (inLen < 20) { input[inLen++] = c; input[inLen] = 0; }
  drawInput();
}
static void handleTap(int x, int y) {
  if (phoneScreen) {                                   // any tap closes the phone screen; STOP also ends the link
    if (y >= 276 && x < 160 && !ntpBusy) apStop();   // stopping the link mid-sync would kill the STA connection
    phoneScreen = false; drawAll(); lastDrawn = -1;
    return;
  }
  if (showList && y >= LIST_Y && y < Y_IN - 4) {
    int slot = ((y - LIST_Y) / LIST_ROW) * 2 + (x >= 240 ? 1 : 0);
    if (listCount > 6 && slot == 5) {              // MORE cell: next page, wrapping
      int pages = (listCount + 4) / 5;
      listPage = (listPage + 1) % pages;
      drawList();
      return;
    }
    int idx = (listCount > 6 ? listPage * 5 : 0) + slot;
    if (slot < 6 && idx < listCount) { lookupCode(lastList[idx], 3); return; }
  }
  for (int i = 0; i < nk; i++) {
    if (x >= kx[i] && x < kx[i] + kw[i] && y >= ky[i] && y < ky[i] + kh[i]) {
      drawKey(i, true); delay(60); drawKey(i, false);
      if (statusUntil) { statusUntil = 0; drawStatus(); }
      pressKey(kc[i]);
      return;
    }
  }
}

// ---------------------------------------------------------------- phone link: Wi-Fi access point + web page
static WebServer server(80);
static DNSServer dns;
static char apSsid[24] = "", apPass[12] = "";
static uint32_t apLastHit = 0;
static bool phoneSeen = false, routesDone = false, wantNtp = false;
static String zonesJson;

static void jEsc(String &o, const char *s) {
  for (; *s; ++s) {
    char c = *s;
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 32) o += ' ';
    else o += c;   // includes UTF-8 bytes, so Wi-Fi names survive the round trip
  }
}
static void jStr(String &o, const char *k, const char *v) { o += '"'; o += k; o += "\":\""; jEsc(o, v); o += "\","; }
static void jInt(String &o, const char *k, long long v) { char b[48]; snprintf(b, sizeof b, "\"%s\":%lld,", k, v); o += b; }
static void sendJson(const String &s) { server.sendHeader("Cache-Control", "no-store"); server.send(200, "application/json", s); }
static void sendMsg(bool ok, const char *msg) { String o = ok ? "{\"ok\":1,\"msg\":\"" : "{\"ok\":0,\"msg\":\""; jEsc(o, msg); o += "\"}"; sendJson(o); }
static void hitAp() {
  apLastHit = millis();
  if (!phoneSeen) { phoneSeen = true; if (clockIsSet()) prefs.putULong("lastphone", (uint32_t)utcNow()); }
}
static void leavePhoneScreen() { if (phoneScreen) { phoneScreen = false; drawAll(); lastDrawn = -1; } }
// Mutating web handlers refuse while ntpBusy, so the async sync cannot be
// re-entered by a time/entry/wifi change halfway through.
static bool rejectIfSyncing() {
  if (!ntpBusy) return false;
  sendMsg(false, "Time sync in progress - try again in a few seconds");
  return true;
}

static String stateJson() {
  struct timeval tv; gettimeofday(&tv, nullptr);
  String o; o.reserve(1800); o += '{';
  int64_t dn = displayNow();   // RTC estimate while NTP is in flight, real clock otherwise
  jInt(o, "utcms", (long long)dn * 1000LL + (ntpBusy ? 0 : tv.tv_usec / 1000));
  jInt(o, "set", dn > ac::EPOCH_MIN_SET ? 1 : 0);
  jInt(o, "syncing", ntpBusy ? 1 : 0);
  jInt(o, "have", haveCur ? 1 : 0);
  jInt(o, "zone", (haveCur && zoneReady) ? 1 : 0);   // page must not show local=UTC when this is 0
  if (haveCur) {
    jStr(o, "iata", cur.iata); jStr(o, "icao", cur.icao); jStr(o, "name", cur.name);
    jStr(o, "city", cur.city); jStr(o, "cc", cur.cc); jStr(o, "tz", cur.tz);
    Local L;
    if (zoneReady && ac::zoneLookup(zone, dn, L)) {
      jInt(o, "off", L.off); jInt(o, "dst", L.dst ? 1 : 0); jStr(o, "abbr", L.abbr);
      jInt(o, "beyond", L.beyondTable ? 1 : 0);   // past the zone table: DST may be wrong
    } else { jInt(o, "off", 0); jInt(o, "dst", 0); jStr(o, "abbr", "?"); jInt(o, "beyond", 0); }
  }
  jStr(o, "src", timeSrc);
  jStr(o, "input", input);
  jStr(o, "status", (statusUntil && statusMsg[0]) ? statusMsg : "");
  jInt(o, "showlist", showList ? 1 : 0);
  jInt(o, "extra", listExtra);
  o += "\"list\":[";
  for (int i = 0; i < listCount; i++) {
    if (i) o += ',';
    o += "[\""; jEsc(o, lastList[i]); o += "\",\""; jEsc(o, lastListName[i]); o += "\"]";
  }
  o += "]}";
  return o;
}
static void copyArg(char *dst, size_t cap, const char *name) { String s = server.arg(name); s.trim(); ac::copyField(dst, cap, s.c_str()); }

static void hPage()  { hitAp(); server.send_P(200, "text/html", WEB_PAGE); }
static void hState() { hitAp(); sendJson(stateJson()); }
static void hInput() {
  hitAp(); if (rejectIfSyncing()) return; leavePhoneScreen();
  String t = server.arg("text"); t.toUpperCase();
  int n = 0;
  for (size_t i = 0; i < t.length() && n < 20; i++) { char c = t[i]; if (c >= 32 && c < 127) input[n++] = c; }
  input[n] = 0; inLen = n; drawInput();
  sendMsg(true, "ok");
}
static void hAction() {
  hitAp();
  if (ntpBusy) { sendJson(stateJson()); return; }   // page expects state, not a msg
  leavePhoneScreen();
  String a = server.arg("a");
  if (a == "code") doCode();
  else if (a == "name") doName();
  else if (a == "enter") doEnter();
  else if (a == "clear") { inLen = 0; input[0] = 0; showList = false; clearMain(); drawHeader(); drawInput(); lastDrawn = -1; }
  else if (a == "pick") { int i = server.arg("i").toInt(); if (i >= 0 && i < listCount) lookupCode(lastList[i], 3); }
  sendJson(stateJson());
}
static void hLookup() {
  hitAp();
  String c = server.arg("code"); c.trim(); c.toUpperCase();
  Rec r;
  if ((c.length() == 3 || c.length() == 4) && fetchByCode(c.c_str(), c.length(), r)) {
    String o = "{\"ok\":1,"; jStr(o, "iata", r.iata); jStr(o, "icao", r.icao); jStr(o, "cc", r.cc);
    jStr(o, "tz", r.tz); jStr(o, "city", r.city); jStr(o, "name", r.name); o += "\"u\":0}";
    sendJson(o);
  } else sendJson("{\"ok\":0}");
}
static void hEntry() {
  hitAp(); if (rejectIfSyncing()) return;
  if (!sdReady) { sendMsg(false, "No SD card in the clock, so entries cannot be saved"); return; }
  String si = server.arg("iata"), sc = server.arg("icao"), scc = server.arg("cc"), stz = server.arg("tz"), scy = server.arg("city"), snm = server.arg("name");
  si.trim(); sc.trim(); scc.trim(); stz.trim(); scy.trim(); snm.trim();
  const char *err = ac::checkRawLens(si.c_str(), sc.c_str(), scc.c_str(), stz.c_str(), scy.c_str(), snm.c_str());
  Rec r; memset(&r, 0, sizeof r);
  if (!err) {
    ac::copyField(r.iata, sizeof r.iata, si.c_str()); ac::copyField(r.icao, sizeof r.icao, sc.c_str());
    ac::copyField(r.cc, sizeof r.cc, scc.c_str());    ac::copyField(r.tz, sizeof r.tz, stz.c_str());
    ac::copyField(r.city, sizeof r.city, scy.c_str()); ac::copyField(r.name, sizeof r.name, snm.c_str());
    err = ac::validateRec(r);
  }
  if (!err) { String p = String(base) + "/zones/" + r.tz; if (!SD.exists(p)) err = "That time zone is not on the SD card - pick one from the list"; }
  if (!err && !udb.canPutRec(r)) err = "The list of your own entries is full";
  // Write to the SD card first, then commit to RAM, so a failed write changes nothing
  // and retrying cannot leave a live-but-unsaved entry (or append a duplicate).
  if (!err) { char line[200]; ac::formatRecLine(r, line, sizeof line); if (!appendUser(line)) err = "Could not write to the SD card"; }
  if (!err && !udb.putRec(r)) err = "Saved to the SD card, but the in-memory list is full - restart the clock";
  if (err) { sendMsg(false, err); return; }
  leavePhoneScreen();
  if (server.arg("select") == "1") selectRec(r);
  Serial.printf("[USER] saved %s %s %s\n", r.iata, r.city, r.name);
  sendMsg(true, "Saved. It is now on the clock.");
}
static void hAlias() {
  hitAp(); if (rejectIfSyncing()) return;
  if (!sdReady) { sendMsg(false, "No SD card in the clock, so entries cannot be saved"); return; }
  String k = server.arg("key"), ia = server.arg("iata"); k.trim(); ia.trim(); ia.toUpperCase();
  Rec r;
  if (ia.length() != 3 || !fetchByCode(ia.c_str(), 3, r)) { sendMsg(false, "That IATA code is not on this clock"); return; }
  char norm[40]; ac::normTrim(k.c_str(), norm, sizeof norm);
  if (strlen(norm) < 2) { sendMsg(false, "The search name is too short"); return; }
  if (!udb.canPutAlias(k.c_str(), ia.c_str())) { sendMsg(false, "Could not add that name (list full?)"); return; }
  // SD first, then RAM (see hEntry).
  char line[100]; ac::formatAliasLine(norm, ia.c_str(), line, sizeof line);
  if (!appendUser(line)) { sendMsg(false, "Could not write to the SD card"); return; }
  if (!udb.putAlias(k.c_str(), ia.c_str())) { sendMsg(false, "Saved to the SD card, but the in-memory list is full - restart the clock"); return; }
  sendMsg(true, "Added. Searching for that name now finds this airport.");
}
static void walkZones(const String &dir, const String &prefix, String &out) {
  File d = SD.open(dir);
  if (!d) return;
  File e = d.openNextFile();
  while (e) {
    String n = e.name(); int sl = n.lastIndexOf('/'); if (sl >= 0) n = n.substring(sl + 1);
    bool isDir = e.isDirectory(); e.close();
    if (n.length() && n[0] != '.') {
      if (isDir) walkZones(dir + "/" + n, prefix + n + "/", out);
      else { if (out.length() > 1) out += ','; out += '"'; jEsc(out, (prefix + n).c_str()); out += '"'; }
    }
    e = d.openNextFile();
  }
  d.close();
}
static void hZones() {
  hitAp();
  static uint32_t zonesBuiltMs = 0;
  // Rebuild at most once a minute, so zone files changed on the card show up
  // without a reboot, but repeated page loads do not re-walk the directory.
  if (zonesJson.length() < 3 || millis() - zonesBuiltMs > 60000UL) {
    zonesJson = "["; walkZones(String(base) + "/zones", "", zonesJson); zonesJson += "]";
    zonesBuiltMs = millis();
  }
  sendJson(zonesJson);
}
static void hInfo() {
  hitAp();
  if (rtcPresent) { int64_t rt; bool osf; rtcValid = rtcGet(rt, osf) && !osf && rt > ac::EPOCH_MIN_SET; }
  String o = "{";
  jStr(o, "src", timeSrc); jStr(o, "tzdata", metaTz); jStr(o, "built", metaBuilt); jStr(o, "ver", SW_VERSION);
  jStr(o, "apssid", apSsid);
  String ss = prefs.getString("ssid", ""); jStr(o, "ssid", ss.c_str());
  jInt(o, "airports", nIata); jInt(o, "users", udb.nrec); jInt(o, "aliases", udb.nalias);
  jInt(o, "rtc", rtcPresent ? 1 : 0); jInt(o, "rtcvalid", rtcValid ? 1 : 0);
  char t[16]; snprintf(t, sizeof t, "%.1f", rtcPresent ? rtcTempC() : 0.0f); jStr(o, "temp", t);
  jInt(o, "lastntp", prefs.getULong("lastntp", 0)); jInt(o, "lastphone", prefs.getULong("lastphone", 0));
  o += "\"x\":0}";
  sendJson(o);
}
// Async scan: the handler never blocks the loop for the seconds a scan takes.
// First call starts it and answers {"scanning":1}; the page polls until it gets a list.
static uint32_t scanStartMs = 0;
static void hScan() {
  hitAp(); if (rejectIfSyncing()) return;
  if (!scanRunning) {
    WiFi.scanDelete();
    int r = WiFi.scanNetworks(true);          // async
    if (r == WIFI_SCAN_FAILED) { sendJson("[]"); return; }
    scanRunning = true; scanStartMs = millis();
    sendJson("{\"scanning\":1}");
    return;
  }
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING && millis() - scanStartMs < 15000) { sendJson("{\"scanning\":1}"); return; }
  scanRunning = false;
  String o = "["; int c = 0;
  for (int i = 0; i < n && c < 15; i++) {
    String ss = WiFi.SSID(i); if (!ss.length()) continue;
    if (c) o += ',';
    o += "[\""; jEsc(o, ss.c_str()); o += "\","; o += WiFi.RSSI(i); o += "]"; c++;
  }
  o += "]";
  WiFi.scanDelete();
  sendJson(o);
}
static void hWifi() {
  hitAp(); if (rejectIfSyncing()) return;
  String s = server.arg("ssid"), p = server.arg("pass"); s.trim();
  if (!s.length()) { sendMsg(false, "Type or pick a network name first"); return; }
  if (s.length() > 32) { sendMsg(false, "That network name is too long (32 max)"); return; }
  if (p.length() > 63 || (p.length() > 0 && p.length() < 8)) { sendMsg(false, "Wi-Fi password must be 8-63 characters (or empty for an open network)"); return; }
  if (p.length() || s != prefs.getString("ssid", "")) prefs.putString("wpass", p);
  prefs.putString("ssid", s);
  if (server.arg("sync") == "1") { wantNtp = true; sendMsg(true, "Saved. Syncing now - the clock may show unset for a few seconds."); }
  else sendMsg(true, "Saved.");
}
static void hSetTime() {
  hitAp(); if (rejectIfSyncing()) return;
  String a = server.arg("epoch");
  char *end = nullptr;
  long long e = strtoll(a.c_str(), &end, 10);
  bool ok = end != a.c_str() && end && *end == 0 && e > ac::EPOCH_MIN_SET && e <= ac::EPOCH_MAX_RTC;
  if (ok) { setUtc(e); rtcStore("PHN"); lastDrawn = -1; sendMsg(true, rtcPresent ? "Clock set from this phone and saved in the battery clock." : "Clock set from this phone (no battery clock found)."); }
  else sendMsg(false, "The phone sent an invalid time");
}
static void hRedirect() { server.sendHeader("Location", "http://192.168.4.1/", true); server.send(302, "text/plain", ""); }

static bool apStart() {
  if (apOn) return true;
  uint8_t mac[6]; WiFi.macAddress(mac);
  snprintf(apSsid, sizeof apSsid, "AirportClock-%02X%02X", mac[4], mac[5]);
  String pw = prefs.getString("appass", "");
  if (pw.length() != 8) {
    static const char cs[] = "abcdefghjkmnpqrstuvwxyz23456789";
    pw = "";
    for (int i = 0; i < 8; i++) pw += cs[esp_random() % (sizeof(cs) - 1)];
    prefs.putString("appass", pw);
  }
  strncpy(apPass, pw.c_str(), sizeof apPass - 1); apPass[sizeof apPass - 1] = 0;
  WiFi.mode(WIFI_AP_STA);
  if (!WiFi.softAP(apSsid, apPass)) {
    Serial.println("[WEB] softAP failed to start");
    WiFi.mode(WIFI_OFF);
    return false;
  }
  delay(150);
  dns.start(53, "*", WiFi.softAPIP());
  if (!routesDone) {
    server.on("/", HTTP_GET, hPage);
    server.on("/api/state", HTTP_GET, hState);
    server.on("/api/input", HTTP_POST, hInput);
    server.on("/api/action", HTTP_POST, hAction);
    server.on("/api/lookup", HTTP_GET, hLookup);
    server.on("/api/entry", HTTP_POST, hEntry);
    server.on("/api/alias", HTTP_POST, hAlias);
    server.on("/api/zones", HTTP_GET, hZones);
    server.on("/api/info", HTTP_GET, hInfo);
    server.on("/api/scan", HTTP_GET, hScan);
    server.on("/api/wifi", HTTP_POST, hWifi);
    server.on("/api/settime", HTTP_POST, hSetTime);
    server.onNotFound(hRedirect);                      // captive portal: any other address opens the page
    routesDone = true;
  }
  server.begin();
  apOn = true; phoneSeen = false; apLastHit = millis(); srcDirty = true;
  Serial.printf("[WEB] network \"%s\" password %s page http://%s/\n", apSsid, apPass, WiFi.softAPIP().toString().c_str());
  return true;
}
static void apStop() {
  if (!apOn) return;
  scanRunning = false;
  server.stop(); dns.stop();
  WiFi.softAPdisconnect(true); WiFi.mode(WIFI_OFF);
  apOn = false; srcDirty = true;
}
static void drawPhoneScreen() {
  tft.fillScreen(BG);
  tft.setTextDatum(TL_DATUM); tft.setTextPadding(0); tft.setTextSize(1);
  tft.setTextFont(4); tft.setTextColor(TFT_WHITE, BG); tft.drawString("Phone link", 12, 8);
  tft.setTextFont(2); tft.setTextColor(TFT_LIGHTGREY, BG);
  tft.drawString("1. On your phone, join this Wi-Fi network:", 12, 46);
  tft.setTextFont(4); tft.setTextColor(C_UTC, BG);   tft.drawString(apSsid, 24, 70);
  tft.setTextFont(2); tft.setTextColor(TFT_LIGHTGREY, BG); tft.drawString("password", 24, 108);
  tft.setTextFont(4); tft.setTextColor(C_LOCAL, BG); tft.drawString(apPass, 100, 102);
  tft.setTextFont(2); tft.setTextColor(TFT_LIGHTGREY, BG); tft.drawString("2. Then open:", 12, 146);
  tft.setTextFont(4); tft.setTextColor(TFT_WHITE, BG); tft.drawString("http://192.168.4.1", 24, 168);
  tft.setTextFont(2); tft.setTextColor(TFT_LIGHTGREY, BG);
  tft.drawString("It usually opens by itself. The link", 12, 208);
  tft.drawString("closes after 10 idle minutes.", 12, 226);
  tft.fillRoundRect(12, 276, 140, 34, 6, 0x7800); tft.drawRoundRect(12, 276, 140, 34, 6, C_OUT);
  tft.setTextFont(2); tft.setTextDatum(MC_DATUM); tft.setTextColor(TFT_WHITE, 0x7800); tft.drawString("STOP LINK", 82, 293);
  tft.setTextDatum(TL_DATUM); tft.setTextColor(TFT_LIGHTGREY, BG); tft.drawString("tap anywhere else to go back", 168, 285);
#if ENABLE_QR
  char q[80]; snprintf(q, sizeof q, "WIFI:T:WPA;S:%s;P:%s;;", apSsid, apPass);
  tft.qrcode(q, 300, 120, 170, 6);
  tft.setTextFont(2); tft.setTextColor(TFT_LIGHTGREY, BG); tft.setTextDatum(TL_DATUM);
  tft.drawString("scan to join", 340, 100);
#endif
}
static void phoneToggle() {
  if (ntpBusy && !apOn) { setStatus("Time sync in progress", 3000); return; }
  if (!apOn && !apStart()) {
    phoneScreen = false;
    drawAll(); lastDrawn = -1;
    setStatus("Phone link failed to start", 4000);
    return;
  }
  phoneScreen = true;
  drawPhoneScreen();
}

// ---------------------------------------------------------------- serial
static void handleLine(String cmd) {
  cmd.trim();
  if (cmd.length() == 0) return;
  String low = cmd; low.toLowerCase();
  if (low == "k") {
    Serial.println("[TOUCH] rebooting into calibration...");
    prefs.remove("calkey"); prefs.remove("calrot");
    delay(100);
    ESP.restart();
    return;
  }
  if (low == "utc") { char u[24]; int w = ac::fmtDateTime(u, displayNow(), 0); Serial.printf("UTC %s %s%s\n", u, WDAY[w], ntpBusy ? " (syncing)" : ""); return; }
  if (low == "phone") { phoneToggle(); return; }
  if (low == "rtc") { rtcReport(); return; }
  if (low == "rtcset") { if (ntpBusy) Serial.println("time sync in progress"); else if (clockIsSet()) rtcStore("MAN"); else Serial.println("system clock not set yet"); return; }
  if (low == "rtcsync") { if (ntpBusy) { Serial.println("time sync in progress"); return; } bool ok = rtcSyncSystem(); Serial.println(ok ? "[RTC] system clock re-aligned to RTC" : "[RTC] could not sync"); if (ok) { setTimeSrc("RTC"); lastDrawn = -1; } return; }
  if (low == "ntp") { Serial.println(startSyncSaved() ? "[NTP] sync started" : "[NTP] could not start (already syncing, or no network saved)"); return; }
  if (low.startsWith("set ")) {
    if (ntpBusy) { Serial.println("time sync in progress - try again in a few seconds"); return; }
    int y, mo, d, h, mi, s, used = 0;
    const char *arg = cmd.c_str() + 4;
    bool parsed = sscanf(arg, "%d-%d-%d %d:%d:%d%n", &y, &mo, &d, &h, &mi, &s, &used) == 6 && arg[used] == 0;
    bool valid = parsed && ac::validCivil(y, mo, d, h, mi, s);
    int64_t e = valid ? ac::epochFromCivil(y, mo, d, h, mi, s) : 0;
    if (valid && e > ac::EPOCH_MIN_SET && e <= ac::EPOCH_MAX_RTC) {
      setUtc(e); rtcStore("MAN"); lastDrawn = -1;
      Serial.println("[TIME] set from serial (UTC)");
    } else Serial.println("[TIME] not set: use a real UTC date/time, e.g. set 2026-12-25 14:30:00 (years 2024-2099)");
    return;
  }
  strncpy(input, cmd.c_str(), 20); input[20] = 0; inLen = strlen(input);
  for (int i = 0; i < inLen; i++) input[i] = toupper((unsigned char)input[i]);
  drawInput();
  if (inLen == 3 || inLen == 4) { if (lookupCode(input, inLen)) return; }
  doName();
}

static void splash(const char *l1, const char *l2) {
  setDisplay();
  tft.fillScreen(BG);
  tft.setTextDatum(MC_DATUM); tft.setTextPadding(0); tft.setTextSize(1);
  tft.setTextFont(4); tft.setTextColor(TFT_WHITE, BG); tft.drawString(l1, 240, 130);
  tft.setTextFont(2); tft.setTextColor(TFT_LIGHTGREY, BG); tft.drawString(l2, 240, 170);
}

// Degraded mode: no SD card (or it was pulled) still leaves a working UTC/RTC
// clock with phone time-setting and Wi-Fi sync. serviceSD() probes a live card
// once a minute and retries a missing one every 30 s, so inserting a card
// recovers full airport data without a reboot.
static void sdLost() {
  if (fIata) fIata.close(); if (fIcao) fIcao.close(); if (fNames) fNames.close();
  SD.end();
  sdReady = false; nIata = nIcao = nNames = 0;
  zonesJson = "";
  strcpy(metaTz, "?"); strcpy(metaBuilt, "?");
  Serial.println("[SD] card lost - continuing as a UTC clock");
  if (!phoneScreen) drawHeader();
  lastDrawn = -1;
  setStatus("SD card lost - UTC only", 6000);
}
static void serviceSD() {
  static uint32_t lastSdCheck = millis();
  if (sdReady) {
    if (millis() - lastSdCheck < 60000UL) return;
    lastSdCheck = millis();
    char buf[REC_LEN + 1];
    if (!rdIata(0, buf)) sdLost();
    return;
  }
  if (millis() - lastSdCheck < 30000UL) return;
  lastSdCheck = millis();
  if (!initSD()) return;
  loadUser(); readMeta(); zonesJson = "";
  Serial.println("[SD] card found - airport data restored");
  if (!haveCur) {
    String last = prefs.getString("last", "");
    if (last.length() == 3 && fetchByCode(last.c_str(), 3, cur)) { haveCur = true; zoneReady = loadZone(cur.tz); }
  }
  if (!phoneScreen) drawAll();
  lastDrawn = -1;
  setStatus("SD card found", 4000);
}

void setup() {
  Serial.begin(115200);
  pinMode(TFT_CS_PIN, OUTPUT);   digitalWrite(TFT_CS_PIN, HIGH);
  pinMode(TOUCH_CS_PIN, OUTPUT); digitalWrite(TOUCH_CS_PIN, HIGH);
  pinMode(SD_CS_PIN, OUTPUT);    digitalWrite(SD_CS_PIN, HIGH);
  pinMode(TFT_BL_PIN, OUTPUT);   digitalWrite(TFT_BL_PIN, HIGH);

  tft.init();
  setDisplay();
  tft.fillScreen(BG);
  splash("Airport Clock", "starting...");
  prefs.begin("aclock", false);
  setupTouch();

  for (int attempt = 0; attempt < 3 && !initSD(); attempt++) {
    splash("SD card problem", "Check the card and its 'ac' folder. Retrying...");
    delay(3000);
  }
  if (!sdReady) {                                  // degraded: UTC/RTC clock, phone link and Wi-Fi sync still work
    splash("No SD card", "Continuing as a UTC clock. Insert a card any time.");
    delay(2500);
  }
  setDisplay();

  rtcInit();                                       // DS3231 on SDA 25 / SCL 26; sets the clock if it holds a valid time

  if (sdReady) { loadUser(); readMeta(); }         // your own entries (user.csv) and the data build info
  if (!clockIsSet()) {                             // no valid RTC time: try the saved Wi-Fi once (async)
    if (prefs.getString("ssid", "").length()) startSyncSaved();
  }

  tft.setTextFont(7); tft.setTextSize(1);
  compactTime = tft.textWidth("00:00:00") > 228;
  Serial.printf("[UI] time text width %d -> %s\n", (int)tft.textWidth("00:00:00"), compactTime ? "compact" : "full");

  buildKeys();
  String last = prefs.getString("last", "");
  
  if (last.length() == 3 && fetchByCode(last.c_str(), 3, cur)) { haveCur = true; zoneReady = loadZone(cur.tz); }
  drawAll();
  if (ntpBusy) setStatus("Syncing time...", 40000);
  else if (!sdReady) setStatus("SD card not found - UTC only", 8000);
}

void loop() {
  static String line;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') { handleLine(line); line = ""; } else if (line.length() < 60) line += c;
  }
  int x, y;
  if (pollTap(x, y)) { apLastHit = millis(); handleTap(x, y); }

  if (apOn) {
    dns.processNextRequest();
    server.handleClient();
    if (!ntpBusy && millis() - apLastHit > 600000UL) {
      apStop();
      if (phoneScreen) leavePhoneScreen(); else drawKeypad();
      Serial.println("[WEB] idle - phone link closed");
    }
  }
  if (wantNtp) {
    wantNtp = false;
    if (startSyncSaved()) setStatus("Syncing time...", 40000);
    else setStatus("Time sync failed", 4000);
  }
  serviceNtp();
  if (ntpResultPending) {
    ntpResultPending = false;
    lastDrawn = -1;
    setStatus(ntpResultOk ? "Time synced" : "Time sync failed", 4000);
  }
  serviceSD();

  serviceRtcStore();
  static uint32_t lastRtcCheck = millis();
  if (rtcPresent && !ntpBusy && millis() - lastRtcCheck > 600000UL) {      // every 10 min: check drift against the RTC
    lastRtcCheck = millis();
    int64_t rt; bool of;
    bool got = rtcGet(rt, of);
    rtcValid = got && !of && rt > ac::EPOCH_MIN_SET;
    // Only re-align (which blocks up to ~1.2 s waiting for the RTC tick) when the
    // drift is actually worth correcting, not for a 1 s phase difference.
    if (rtcValid && clockIsSet()) {
      int64_t drift = utcNow() - rt; if (drift < 0) drift = -drift;
      if (drift > 2 && rtcSyncSystem()) lastDrawn = -1;
    }
  }
  if (srcDirty) { srcDirty = false; if (!phoneScreen) drawSrc(); }

  int64_t t = displayNow();
  if (!showList && !phoneScreen && t != lastDrawn) { lastDrawn = t; drawClocks(t); }
  if (statusUntil && (int32_t)(millis() - statusUntil) > 0) { statusUntil = 0; if (!phoneScreen) drawStatus(); }
}
