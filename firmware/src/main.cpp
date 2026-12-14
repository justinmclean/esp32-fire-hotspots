// Bushfire hotspots near you, for the M5Stack CoreS3.
//
// Satellite fire detections from the last 3 days around where you are, from Geoscience
// Australia's Digital Earth Australia (DEA) Hotspots. Satellites see the heat of a fire from
// space: Himawari every 10 minutes at 2 km, and the polar orbiters (NOAA-20, NOAA-21, Suomi NPP,
// Aqua, Terra) a few times a day at 375 m to 1 km.
//   Map:  the day's satellite picture of the area (NASA GIBS), dimmed, with each detection as a
//         dot: red under 6 hours old, orange under a day, yellow older. Rings at half and full
//         range; a cross where you are.
//   List: the detections grouped into fires, nearest first: distance, direction, how long ago,
//         how many detections.
//   - and + change the range: 25, 50, 100 or 200 km.
//
// Hotspots are heat, not confirmed fires: burn-offs, industry and hot ground show up too, and
// cloud and smoke hide fires. This is not a warning service: for warnings, use your state's
// fire service or the Hazards Near Me app.
//
// Data: DEA Hotspots, (c) Commonwealth of Australia (Geoscience Australia), CC BY 4.0. Picture:
// NASA GIBS, part of NASA's Earth Science Data and Information System (ESDIS).
//
// First run: the board makes its own Wi-Fi network, Fire-Hotspots. Join it from a phone and fill
// in your Wi-Fi, your rough latitude and longitude, and your time zone. They're kept on the
// board only. Leave the location blank and the board guesses it from your internet address.
//
// Serial: "stats" prints the fires; "fetch" fetches now; "shot" sends the screen to
// tools/screenshot.py; "tap X Y" touches it.
#include <M5Unified.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <time.h>
#include "root_ca.h"

static const int W = 240, H = 320;                  // portrait, as the other CoreS3 demos
static const int BAR_H = 20, IMG = 240, IMG_Y = BAR_H, INFO_Y = IMG_Y + IMG + 2;
static const int BTN_Y = 280, BTN_H = 38, NBTN = 5, BTN_W = W / NBTN;

static const char *AP_NAME = "Fire-Hotspots";
static const char *WFS = "https://hotspots.dea.ga.gov.au/geoserver/public/wfs?service=WFS&version=1.1.0"
                         "&request=GetFeature&typeName=public:hotspots_three_days&outputFormat=csv"
                         "&srsName=EPSG:4326&maxFeatures=3000"
                         "&propertyName=latitude,longitude,datetime,satellite,confidence,power";
static const char *WMS = "https://gibs.earthdata.nasa.gov/wms/epsg4326/best/wms.cgi?SERVICE=WMS&REQUEST=GetMap"
                         "&VERSION=1.3.0&STYLES=&CRS=EPSG:4326&FORMAT=image/jpeg";
static const char *SAT_LAYERS[] = {"VIIRS_NOAA21_CorrectedReflectance_TrueColor",
                                   "VIIRS_NOAA20_CorrectedReflectance_TrueColor",
                                   "MODIS_Aqua_CorrectedReflectance_TrueColor"};
static const size_t MAX_JPG = 120000;
static const float RANGES[] = {25, 50, 100, 200};  // km from you to the edge of the map
static const int NRANGE = sizeof RANGES / sizeof RANGES[0];
static const uint32_t HOTSPOT_MS = 10 * 60000;     // DEA adds new detections every 10 minutes or so

static const char *ZONES[][3] = {
  {"Sydney, Melbourne", "AEST-10AEDT,M10.1.0,M4.1.0/3",
   " Australia/Sydney Australia/Melbourne Australia/Canberra Australia/Currie "},
  {"Hobart", "AEST-10AEDT,M10.1.0,M4.1.0/3", " Australia/Hobart "},
  {"Brisbane", "AEST-10", " Australia/Brisbane Australia/Lindeman "},
  {"Adelaide", "ACST-9:30ACDT,M10.1.0,M4.1.0/3", " Australia/Adelaide Australia/Broken_Hill "},
  {"Darwin", "ACST-9:30", " Australia/Darwin "},
  {"Perth", "AWST-8", " Australia/Perth "},
  {"Lord Howe Island", "<+1030>-10:30<+11>-11,M10.1.0,M4.1.0", " Australia/Lord_Howe "},
};

// ---- state -----------------------------------------------------------------------------------
static Preferences prefs;
static char tz[48] = "AEST-10AEDT,M10.1.0,M4.1.0/3";
static float latDeg, lonDeg;
static bool haveLocation;
static int range = 2;                               // index into RANGES
enum { SC_MAP, SC_LIST };
static int screen = SC_MAP;

struct Spot { float x, y; time_t t; float power; };  // x east, y north, km from you
static const int MAX_SPOTS = 3000;
static Spot *spots;
static int nSpots;
static bool spotsCut;                               // more than MAX_SPOTS
struct Fire { float x, y, dist; time_t newest; int count; };
static const int MAX_FIRES = 200;
static Fire fires[MAX_FIRES];
static int nFires;
static time_t fetchedAt;
static char netError[64];

static uint8_t *dl;
static M5Canvas bg(&M5.Display), view(&M5.Display);
static bool haveBg;
static char bgDate[12];

static void *bigAlloc(size_t n) {
  void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
  return p ? p : malloc(n);
}

static time_t utcFromCivil(int y, int mon, int d, int h, int mi, int s) {   // mon 1-12
  y -= mon <= 2;
  int era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = y - era * 400;
  unsigned doy = (153 * (mon + (mon > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  long days = era * 146097L + doe - 719468;
  return days * 86400 + h * 3600 + mi * 60 + s;
}

static time_t parseIso(const char *s) {             // "2026-12-13T21:18:28", UTC
  int y, mo, d, h, mi, se = 0;
  if (sscanf(s, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) < 5) return 0;
  return utcFromCivil(y, mo, d, h, mi, se);
}

// ---- settings --------------------------------------------------------------------------------
static void loadSettings() {
  prefs.begin("hotspots", true);
  haveLocation = prefs.isKey("lat");
  latDeg = prefs.getFloat("lat", 0);
  lonDeg = prefs.getFloat("lon", 0);
  prefs.getString("tz", tz, sizeof tz);
  range = constrain(prefs.getChar("range", 2), 0, NRANGE - 1);
  prefs.end();
}

static void saveSettings(float lat, float lon, const char *zone) {
  prefs.begin("hotspots", false);
  prefs.putFloat("lat", lat);
  prefs.putFloat("lon", lon);
  if (zone && zone[0]) prefs.putString("tz", zone);
  prefs.end();
}

static void saveRange() {
  prefs.begin("hotspots", false);
  prefs.putChar("range", range);
  prefs.end();
}

// ---- fetching --------------------------------------------------------------------------------
// Opens a GET. HTTP/1.0, so the reply comes plain, not in chunks.
static bool openGet(HTTPClient &http, WiFiClientSecure &client, const char *url, const char *who) {
  client.setCACert(ROOT_CA);
  if (!http.begin(client, url)) { snprintf(netError, sizeof netError, "can't open the address"); return false; }
  http.setTimeout(20000);
  http.useHTTP10(true);
  int status = http.GET();
  if (status != 200) {
    snprintf(netError, sizeof netError, "%s answered %d", who, status);
    http.end();
    return false;
  }
  return true;
}

// The area the map shows, as degrees either side of you.
static void halfBox(float &dLat, float &dLon) {
  dLat = RANGES[range] / 111.2f;
  dLon = RANGES[range] / (111.32f * cosf(latDeg * DEG_TO_RAD));
}

// Groups detections into fires: each detection joins the first fire within 3 km of it, nearest
// fires first, so a fire seen by several satellites, or on several passes, counts once.
static void groupFires() {
  nFires = 0;
  for (int i = 0; i < nSpots; i++) {
    Spot &s = spots[i];
    int f = 0;
    for (; f < nFires; f++)
      if (fabsf(fires[f].x - s.x) < 3 && fabsf(fires[f].y - s.y) < 3) break;
    if (f == nFires) {
      if (nFires == MAX_FIRES) continue;
      fires[f] = {s.x, s.y, sqrtf(s.x * s.x + s.y * s.y), s.t, 0};
      nFires++;
    }
    fires[f].count++;
    if (s.t > fires[f].newest) fires[f].newest = s.t;
  }
  std::sort(fires, fires + nFires, [](const Fire &a, const Fire &b) { return a.dist < b.dist; });
}

// The detections in the box round you, as CSV: a header naming the columns, then a line each.
static bool fetchHotspots() {
  float dLat, dLon;
  halfBox(dLat, dLon);
  char url[600];
  snprintf(url, sizeof url, "%s&bbox=%.4f,%.4f,%.4f,%.4f,EPSG:4326", WFS, lonDeg - dLon, latDeg - dLat, lonDeg + dLon,
           latDeg + dLat);                           // WFS 1.1.0 here wants longitude first
  WiFiClientSecure client;
  HTTPClient http;
  if (!openGet(http, client, url, "DEA")) return false;
  WiFiClient *s = http.getStreamPtr();
  int cLat = -1, cLon = -1, cTime = -1, cPower = -1;
  bool header = true;
  char line[200];
  int len = 0, n = 0;
  bool cut = false;
  float kx = 111.32f * cosf(latDeg * DEG_TO_RAD);
  uint32_t start = millis();
  while (millis() - start < 30000) {
    int c = s->read();
    if (c < 0) {
      if (!http.connected() && !s->available()) break;
      delay(2);
      continue;
    }
    if (c != '\n') {
      if (len < (int)sizeof line - 1) line[len++] = c;
      continue;
    }
    line[len] = 0;
    len = 0;
    // Split on commas.
    char *f[12];
    int nf = 0;
    for (char *p = line; nf < 12;) {
      f[nf++] = p;
      char *q = strchr(p, ',');
      if (!q) break;
      *q = 0;
      p = q + 1;
    }
    if (header) {
      for (int i = 0; i < nf; i++) {
        String h = String(f[i]);
        h.trim();
        if (h == "latitude") cLat = i;
        else if (h == "longitude") cLon = i;
        else if (h == "datetime") cTime = i;
        else if (h == "power") cPower = i;
      }
      header = false;
      if (cLat < 0 || cLon < 0 || cTime < 0) { snprintf(netError, sizeof netError, "DEA sent no hotspot columns"); break; }
      continue;
    }
    if (nf <= max(max(cLat, cLon), cTime)) continue;
    if (n == MAX_SPOTS) { cut = true; continue; }
    Spot &sp = spots[n];
    sp.y = (atof(f[cLat]) - latDeg) * 111.2f;
    sp.x = (atof(f[cLon]) - lonDeg) * kx;
    sp.t = parseIso(f[cTime]);
    sp.power = cPower >= 0 && cPower < nf ? atof(f[cPower]) : 0;
    if (sp.t) n++;
  }
  http.end();
  if (header) return false;
  // Nearest first, for grouping.
  std::sort(spots, spots + n, [](const Spot &a, const Spot &b) { return a.x * a.x + a.y * a.y < b.x * b.x + b.y * b.y; });
  nSpots = n;
  spotsCut = cut;
  groupFires();
  fetchedAt = time(nullptr);
  return true;
}

static int download(const char *url) {
  WiFiClientSecure client;
  HTTPClient http;
  if (!openGet(http, client, url, "GIBS")) return -1;
  int want = http.getSize();
  WiFiClient *s = http.getStreamPtr();
  int got = 0;
  uint32_t start = millis();
  while ((want < 0 || got < want) && got < (int)MAX_JPG && millis() - start < 30000) {
    int n = s->available();
    if (n > 0) got += s->readBytes(dl + got, min(n, (int)MAX_JPG - got));
    else if (!http.connected()) break;
    else delay(2);
  }
  http.end();
  if (want > 0 && got != want) { snprintf(netError, sizeof netError, "picture cut short"); return -1; }
  return got;
}

// How much of a picture has data: GIBS leaves black where a satellite's strip didn't reach.
static float cover(M5Canvas &c) {
  int filled = 0;
  for (int y = 0; y < IMG; y += 4)
    for (int x = 0; x < IMG; x += 4)
      if ((c.readPixel(x, y) & 0xE79C) != 0) filled++;
  return filled / float((IMG / 4) * (IMG / 4));
}

// The background: today's satellite picture of the area, or yesterday's if today's isn't in
// yet or misses most of it, whichever satellite covers most, dimmed so the dots stand out.
static void fetchBackground() {
  float dLat, dLon;
  halfBox(dLat, dLon);
  static M5Canvas trial(&M5.Display);
  if (!trial.width()) { trial.setPsram(true); trial.createSprite(IMG, IMG); }
  float best = 0;
  haveBg = false;
  for (int back = 0; back < 2 && best < 0.9f; back++) {
    time_t t = time(nullptr) - back * 86400L;
    struct tm l;
    localtime_r(&t, &l);
    char date[12];
    strftime(date, sizeof date, "%Y-%m-%d", &l);
    for (auto layer : SAT_LAYERS) {
      char url[400];
      snprintf(url, sizeof url, "%s&LAYERS=%s&BBOX=%.4f,%.4f,%.4f,%.4f&WIDTH=%d&HEIGHT=%d&TIME=%s", WMS, layer,
               latDeg - dLat, lonDeg - dLon, latDeg + dLat, lonDeg + dLon, IMG, IMG, date);
      int len = download(url);
      if (len <= 0) continue;
      trial.fillSprite(TFT_BLACK);
      if (!trial.drawJpg(dl, len, 0, 0)) continue;
      float c = cover(trial);
      Serial.printf("picture %s %s: %.0f%%\n", date, layer, c * 100);
      if (c > best) {
        best = c;
        trial.pushSprite(&bg, 0, 0);
        strcpy(bgDate, date);
        haveBg = true;
      }
      if (best > 0.98f) break;
    }
  }
  if (!haveBg) { bg.fillSprite(TFT_BLACK); return; }
  // Dim to half: the sprite holds RGB565 with its bytes swapped.
  uint16_t *p = (uint16_t *)bg.getBuffer();
  for (int i = 0; i < IMG * IMG; i++) {
    uint16_t v = __builtin_bswap16(p[i]);
    p[i] = __builtin_bswap16((v >> 1) & 0x7BEF);
  }
}

// ---- drawing ---------------------------------------------------------------------------------
static void drawBar() {
  M5.Display.fillRect(0, 0, W, BAR_H, 0x10A2);
  M5.Display.setFont(&fonts::Font2);
  M5.Display.setTextColor(TFT_WHITE);
  M5.Display.setTextDatum(middle_left);
  M5.Display.drawString("Fire hotspots", 4, BAR_H / 2);
  char s[24];
  snprintf(s, sizeof s, "%.0f km", RANGES[range]);
  M5.Display.setTextDatum(middle_center);
  M5.Display.drawString(s, W / 2 + 24, BAR_H / 2);
  time_t now = time(nullptr);
  struct tm l;
  localtime_r(&now, &l);
  strftime(s, sizeof s, "%H:%M", &l);
  M5.Display.setTextDatum(middle_right);
  M5.Display.drawString(s, W - 4, BAR_H / 2);
}

static void drawButtons() {
  static const char *labels[NBTN] = {"Map", "List", "-", "+", "Set"};
  for (int i = 0; i < NBTN; i++) {
    bool on = i == screen;
    bool dim = (i == 2 && range == 0) || (i == 3 && range == NRANGE - 1);
    M5.Display.fillRoundRect(i * BTN_W + 2, BTN_Y, BTN_W - 4, BTN_H, 6, on ? 0x2A69 : 0x3186);
    M5.Display.setTextColor(dim ? TFT_DARKGREY : TFT_WHITE);
    M5.Display.setTextDatum(middle_center);
    M5.Display.setFont(&fonts::FreeSansBold9pt7b);
    M5.Display.drawString(labels[i], i * BTN_W + BTN_W / 2, BTN_Y + BTN_H / 2);
  }
}

static uint16_t ageColour(time_t t, time_t now) {
  float h = (now - t) / 3600.0f;
  return h < 6 ? TFT_RED : h < 24 ? TFT_ORANGE : 0xC600;   // red, orange, dull yellow
}

static void ago(time_t t, time_t now, char *out, size_t n) {
  long m = (now - t) / 60;
  if (m < 0) m = 0;
  if (m < 60) snprintf(out, n, "%ld min", m);
  else if (m < 48 * 60) snprintf(out, n, "%ld h", m / 60);
  else snprintf(out, n, "%ld days", m / 1440);
}

static const char *compass(float x, float y) {
  static const char *names[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  float a = atan2f(x, y) * RAD_TO_DEG;               // 0 north, 90 east
  if (a < 0) a += 360;
  return names[(int)((a + 22.5f) / 45) % 8];
}

static void infoLine(const char *s, uint16_t colour = TFT_LIGHTGREY) {
  M5.Display.fillRect(0, INFO_Y, W, BTN_Y - INFO_Y, TFT_BLACK);
  M5.Display.setFont(&fonts::Font2);
  M5.Display.setTextColor(colour);
  M5.Display.setTextDatum(top_left);
  M5.Display.drawString(s, 4, INFO_Y);
}

static void drawMap() {
  time_t now = time(nullptr);
  bg.pushSprite(&view, 0, 0);
  float px = (IMG / 2) / RANGES[range];             // pixels a km
  int c = IMG / 2;
  view.drawCircle(c, c, c / 2, 0x6B4D);
  view.drawCircle(c, c, c - 1, 0x6B4D);
  view.setFont(&fonts::Font0);
  view.setTextColor(0x9CD3);
  view.setTextDatum(bottom_left);
  char s[32];
  snprintf(s, sizeof s, "%.0f km", RANGES[range] / 2);
  view.drawString(s, c + 3, c - c / 2 - 1);
  // Oldest first, so the newest are on top.
  for (int pass = 2; pass >= 0; pass--)
    for (int i = 0; i < nSpots; i++) {
      float h = (now - spots[i].t) / 3600.0f;
      int band = h < 6 ? 0 : h < 24 ? 1 : 2;
      if (band != pass) continue;
      int x = c + (int)lroundf(spots[i].x * px), y = c - (int)lroundf(spots[i].y * px);
      view.fillCircle(x, y, band == 0 ? 3 : 2, ageColour(spots[i].t, now));
    }
  // You: a white cross with a gap in the middle.
  view.drawFastHLine(c - 8, c, 5, TFT_WHITE);
  view.drawFastHLine(c + 4, c, 5, TFT_WHITE);
  view.drawFastVLine(c, c - 8, 5, TFT_WHITE);
  view.drawFastVLine(c, c + 4, 5, TFT_WHITE);
  view.setTextDatum(top_center);
  view.setTextColor(TFT_WHITE);
  view.drawString("N", c, 3);
  view.pushSprite(0, IMG_Y);

  if (netError[0]) { infoLine(netError, TFT_ORANGE); return; }
  if (!fetchedAt) { infoLine("Fetching from DEA Hotspots..."); return; }
  if (!nFires) {
    snprintf(s, sizeof s, "No hotspots in %.0f km, 3 days", RANGES[range]);
    infoLine(s, TFT_GREEN);
    return;
  }
  time_t newest = 0;
  for (int i = 0; i < nFires; i++) newest = max(newest, fires[i].newest);
  char a[16];
  ago(newest, now, a, sizeof a);
  snprintf(s, sizeof s, "%d fire%s%s, newest %s ago", nFires, nFires == 1 ? "" : "s", spotsCut ? "+" : "", a);
  infoLine(s, ageColour(newest, now));
}

static void drawList() {
  time_t now = time(nullptr);
  view.fillSprite(TFT_BLACK);
  view.setFont(&fonts::Font2);
  view.setTextDatum(top_left);
  view.setTextColor(TFT_LIGHTGREY);
  view.drawString("Distance", 4, 2);
  view.drawString("Last seen", 96, 2);
  view.setTextDatum(top_right);
  view.drawString("Seen", W - 4, 2);
  view.drawFastHLine(0, 20, W, 0x4208);
  char s[48], a[16];
  if (!fetchedAt) {
    view.setTextDatum(middle_center);
    view.drawString(netError[0] ? netError : "Fetching...", W / 2, 100);
  } else if (!nFires) {
    view.setTextDatum(middle_center);
    view.setTextColor(TFT_GREEN);
    snprintf(s, sizeof s, "None within %.0f km", RANGES[range]);
    view.drawString(s, W / 2, 90);
    view.setTextColor(TFT_LIGHTGREY);
    view.drawString("in the last 3 days", W / 2, 110);
  }
  const int ROWS = 10;
  for (int i = 0; i < nFires && i < ROWS; i++) {
    Fire &f = fires[i];
    int y = 24 + i * 19;
    uint16_t col = ageColour(f.newest, now);
    view.fillCircle(8, y + 7, 3, col);
    view.setTextColor(TFT_WHITE);
    view.setTextDatum(top_left);
    snprintf(s, sizeof s, "%.0f km %s", f.dist, compass(f.x, f.y));
    view.drawString(s, 16, y);
    ago(f.newest, now, a, sizeof a);
    snprintf(s, sizeof s, "%s ago", a);
    view.setTextColor(col);
    view.drawString(s, 96, y);
    view.setTextColor(TFT_LIGHTGREY);
    view.setTextDatum(top_right);
    snprintf(s, sizeof s, "%dx", f.count);
    view.drawString(s, W - 4, y);
  }
  if (nFires > ROWS) {
    view.setTextDatum(top_left);
    view.setTextColor(TFT_DARKGREY);
    snprintf(s, sizeof s, "and %d more further out", nFires - ROWS);
    view.drawString(s, 16, 24 + ROWS * 19);
  }
  view.setTextDatum(bottom_left);
  view.setTextColor(TFT_YELLOW);
  view.drawString("Not a warning service.", 4, IMG - 18);
  view.drawString("Warnings: your state fire service", 4, IMG - 1);
  view.pushSprite(0, IMG_Y);
  if (fetchedAt) {
    struct tm l;
    localtime_r(&fetchedAt, &l);
    strftime(a, sizeof a, "%H:%M", &l);
    snprintf(s, sizeof s, "DEA Hotspots, fetched %s", a);
    infoLine(s);
  } else infoLine("");
}

static void drawScreen() {
  if (screen == SC_MAP) drawMap();
  else drawList();
}

// ---- set-up page -----------------------------------------------------------------------------
static void status(const char *a, const char *b = "", uint16_t colour = TFT_WHITE) {
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setFont(&fonts::FreeSansBold9pt7b);
  M5.Display.setTextDatum(middle_center);
  M5.Display.setTextColor(colour);
  M5.Display.drawString(a, W / 2, H / 2 - 12);
  M5.Display.setFont(&fonts::Font2);
  M5.Display.setTextColor(TFT_LIGHTGREY);
  M5.Display.drawString(b, W / 2, H / 2 + 14);
}

// Rough location and time zone from the board's internet address, via ip-api.com (free, no
// key, plain HTTP only). Usually right to the city. Leaves zone empty if it isn't in the list.
static bool guessLocation(float &lat, float &lon, char *zone, size_t zoneLen) {
  WiFiClient client;
  HTTPClient http;
  if (!http.begin(client, "http://ip-api.com/json/?fields=status,lat,lon,timezone")) return false;
  http.setTimeout(8000);
  int code = http.GET();
  String body = code == 200 ? http.getString() : String();
  http.end();
  int a = body.indexOf("\"lat\":"), b = body.indexOf("\"lon\":"), c = body.indexOf("\"timezone\":\"");
  if (body.indexOf("success") < 0 || a < 0 || b < 0) return false;
  lat = body.substring(a + 6).toFloat();
  lon = body.substring(b + 6).toFloat();
  zone[0] = 0;
  if (c >= 0) {
    String name = " " + body.substring(c + 12, body.indexOf('"', c + 12)) + " ";
    for (auto &z : ZONES)
      if (strstr(z[2], name.c_str())) { strncpy(zone, z[1], zoneLen - 1); zone[zoneLen - 1] = 0; }
  }
  return true;
}

static bool clicked(int &x, int &y);

// Back is offered only when the board already has Wi-Fi: on first run there's nothing to go
// back to. Saving restarts the board with the new settings.
static void runSetupPortal() {
  bool canGoBack = WiFi.isConnected();
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setFont(&fonts::FreeSansBold9pt7b);
  M5.Display.setTextDatum(top_center);
  M5.Display.setTextColor(TFT_WHITE);
  M5.Display.drawString("Setup", W / 2, 10);
  M5.Display.setFont(&fonts::Font2);
  M5.Display.setTextColor(TFT_LIGHTGREY);
  M5.Display.drawString("Scan to join this board's Wi-Fi,", W / 2, 36);
  M5.Display.drawString("or join Fire-Hotspots", W / 2, 54);
  char qr[64];
  snprintf(qr, sizeof qr, "WIFI:T:nopass;S:%s;;", AP_NAME);
  // A white border round the code (its "quiet zone", 4 modules): phone cameras can't find a
  // code drawn edge to edge on a black screen.
  M5.Display.fillRect((W - 170) / 2, 70, 170, 170, TFT_WHITE);
  M5.Display.qrcode(qr, (W - 138) / 2, 86, 138);
  M5.Display.drawString("Fill in the page that opens.", W / 2, 248);
  M5.Display.drawString("If none opens, go to 192.168.4.1", W / 2, 266);
  if (canGoBack) {
    M5.Display.fillRoundRect(60, 284, 120, 32, 6, 0x3186);
    M5.Display.setFont(&fonts::FreeSansBold9pt7b);
    M5.Display.setTextColor(TFT_WHITE);
    M5.Display.setTextDatum(middle_center);
    M5.Display.drawString("Back", W / 2, 300);
  } else M5.Display.drawString("Closes after 10 minutes.", W / 2, 286);

  float lat = latDeg, lon = lonDeg;
  bool known = haveLocation;
  if (!known && WiFi.isConnected()) {
    char zone[48];
    if (guessLocation(lat, lon, zone, sizeof zone)) { known = true; if (zone[0]) strcpy(tz, zone); }
  }
  char latS[16], lonS[16];
  snprintf(latS, sizeof latS, known ? "%.2f" : "", lat);
  snprintf(lonS, sizeof lonS, known ? "%.2f" : "", lon);
  static String zoneHtml;
  zoneHtml = "<br><label>Time zone</label><select onchange=\"document.getElementById('tz').value=this.value\">";
  for (auto &z : ZONES)
    zoneHtml += String("<option value='") + z[1] + "'" + (strcmp(z[1], tz) ? "" : " selected") + ">" + z[0] + "</option>";
  zoneHtml += "</select>";
  WiFiManagerParameter intro("<p>Your rough location, to 2 decimal places, is enough: it stays on this board. "
                             "South is negative, e.g. Hobart is -42.88, 147.33. Leave it blank and the board "
                             "guesses it from your internet address once it's online.</p>");
  WiFiManagerParameter latP("lat", "Latitude", latS, 15, "type='number' step='any'");
  WiFiManagerParameter lonP("lon", "Longitude", lonS, 15, "type='number' step='any'");
  WiFiManagerParameter zoneP(zoneHtml.c_str());
  WiFiManagerParameter tzP("tz", "Time zone rule (filled in from the list)", tz, 47);
  WiFiManager wm;
  wm.setTitle("Fire hotspots");
  wm.setParamsPage(true);                           // location on its own page: no need to retype Wi-Fi
  std::vector<const char *> menu = {"wifi", "param", "exit"};
  wm.setMenu(menu);
  wm.addParameter(&intro);
  wm.addParameter(&latP);
  wm.addParameter(&lonP);
  wm.addParameter(&zoneP);
  wm.addParameter(&tzP);
  wm.setBreakAfterConfig(true);
  wm.setConfigPortalTimeout(600);
  bool saved = false;
  auto save = [&] {
    saved = true;
    if (strlen(latP.getValue()) && strlen(lonP.getValue()))
      saveSettings(atof(latP.getValue()), atof(lonP.getValue()), tzP.getValue());
    else if (strlen(tzP.getValue())) {
      prefs.begin("hotspots", false);
      prefs.putString("tz", tzP.getValue());
      prefs.end();
    }
  };
  wm.setSaveConfigCallback(save);
  wm.setSaveParamsCallback([&] { save(); wm.stopConfigPortal(); });
  wm.setConfigPortalBlocking(false);              // so the screen can still be touched
  wm.startConfigPortal(AP_NAME);
  uint32_t start = millis();
  bool back = false;
  while (wm.getConfigPortalActive() && millis() - start < 600000) {
    wm.process();
    int x, y;
    if (canGoBack && clicked(x, y) && y >= 280 && x >= 50 && x < 190) { back = true; break; }
    delay(5);
  }
  if (back && !saved) {
    wm.stopConfigPortal();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    if (!WiFi.isConnected()) WiFi.begin();
    return;
  }
  status("Restarting", "", TFT_CYAN);
  delay(1000);
  ESP.restart();
}

static bool connectWifi() {
  status("Joining Wi-Fi", "");
  WiFi.mode(WIFI_STA);
  WiFi.begin();                                     // the network saved by the set-up page
  for (int i = 0; i < 150 && !WiFi.isConnected(); i++) delay(100);
  return WiFi.isConnected();
}

static void setClock() {
  status("Setting the clock", "pool.ntp.org");
  configTzTime(tz, "pool.ntp.org", "time.google.com");
  for (int i = 0; i < 100 && time(nullptr) < 1700000000; i++) delay(100);
}

// ---- fetch and redraw ------------------------------------------------------------------------
static uint32_t lastFetch;
static bool needBg = true;

static void refresh() {
  netError[0] = 0;
  if (needBg) {
    infoLine("Fetching the satellite picture...");
    fetchBackground();
    needBg = false;
  }
  infoLine("Fetching from DEA Hotspots...");
  bool ok = fetchHotspots();
  lastFetch = millis();
  Serial.printf("hotspots: %s, %d detections, %d fires%s\n", ok ? "ok" : netError, nSpots, nFires, spotsCut ? " (cut)" : "");
  drawScreen();
}

// ---- touch and serial ------------------------------------------------------------------------
static void touch(int x, int y) {
  if (y < BTN_Y) return;
  int b = x / BTN_W;
  if (b == 0 || b == 1) { screen = b; drawButtons(); drawScreen(); return; }
  if (b == 4) {                                     // restarts if anything was saved
    runSetupPortal();
    M5.Display.fillScreen(TFT_BLACK);
    drawBar();
    drawButtons();
    drawScreen();
    return;
  }
  int r = constrain(range + (b == 2 ? 1 : -1), 0, NRANGE - 1);   // "-" zooms out: a wider range
  if (r == range) return;
  range = r;
  saveRange();
  needBg = true;
  drawBar();
  drawButtons();
  refresh();
}

static void screenshot() {
  static uint16_t row[W];
  Serial.printf("SHOT %d %d\n", W, H);
  for (int y = 0; y < H; y++) {
    M5.Display.readRect(0, y, W, 1, row);
    Serial.write((const uint8_t *)row, W * 2);
  }
  Serial.flush();
}

static void printStats() {
  time_t now = time(nullptr);
  Serial.printf("--- %.2f, %.2f  range %.0f km  %d detections, %d fires  picture %s\n", latDeg, lonDeg, RANGES[range],
                nSpots, nFires, haveBg ? bgDate : "none");
  for (int i = 0; i < nFires && i < 20; i++) {
    char a[16];
    ago(fires[i].newest, now, a, sizeof a);
    Serial.printf("    %5.1f km %-2s  %s ago  %d detections\n", fires[i].dist, compass(fires[i].x, fires[i].y), a,
                  fires[i].count);
  }
  if (netError[0]) Serial.printf("--- error: %s\n", netError);
}

static int fakeX = -1, fakeY = -1;
static bool fetchNow;
static bool clicked(int &x, int &y) {
  static char line[24];
  static int len;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      line[len] = 0;
      if (!strcmp(line, "shot")) screenshot();
      if (!strcmp(line, "stats")) printStats();
      if (!strcmp(line, "fetch")) fetchNow = true;
      if (!strncmp(line, "tap ", 4)) sscanf(line + 4, "%d %d", &fakeX, &fakeY);
      len = 0;
    } else if (len < 23) line[len++] = c;
  }
  M5.update();
  if (fakeX >= 0) { x = fakeX; y = fakeY; fakeX = -1; return true; }
  auto t = M5.Touch.getDetail();
  if (!t.wasClicked()) return false;
  x = t.x;
  y = t.y;
  return true;
}

void setup() {
  M5.begin();
  Serial.begin(115200);
  M5.Display.setRotation(1);                        // portrait on the CoreS3, as the other demos
  dl = (uint8_t *)bigAlloc(MAX_JPG);
  spots = (Spot *)bigAlloc(MAX_SPOTS * sizeof(Spot));
  bg.setPsram(true);
  bg.createSprite(IMG, IMG);
  bg.fillSprite(TFT_BLACK);
  view.setPsram(true);
  view.createSprite(IMG, IMG);
  loadSettings();
  if (!connectWifi()) {
    status("Welcome", "Opening setup...");
    delay(2000);
    runSetupPortal();                               // restarts when done
  }
  if (!haveLocation) {                              // left blank in setup: guess it, change it in Setup
    status("Looking up your rough location", "ip-api.com");
    char zone[48];
    float lat, lon;
    if (!guessLocation(lat, lon, zone, sizeof zone)) runSetupPortal();
    saveSettings(lat, lon, zone);
    loadSettings();
  }
  setClock();
  M5.Display.fillScreen(TFT_BLACK);
  drawBar();
  drawButtons();
  drawScreen();
  refresh();
  Serial.println("fire hotspots ready");
}

void loop() {
  static uint32_t lastBar, lastDraw;
  static int bgDay = -1;
  uint32_t ms = millis();
  int x, y;
  if (clicked(x, y)) touch(x, y);
  if (ms - lastBar >= 1000) { lastBar = ms; drawBar(); }
  // A new day: today's picture once it's likely in (GIBS has it by mid-afternoon).
  time_t now = time(nullptr);
  struct tm l;
  localtime_r(&now, &l);
  int key = l.tm_yday * 2 + (l.tm_hour >= 16);
  if (bgDay < 0) bgDay = key;
  if (key != bgDay) { bgDay = key; needBg = true; }
  if (fetchNow || millis() - lastFetch >= HOTSPOT_MS || needBg) {   // millis(): a tap may have just fetched
    fetchNow = false;
    if (WiFi.isConnected()) refresh();
    else WiFi.reconnect();
    lastFetch = ms;
    lastDraw = ms;
  }
  if (ms - lastDraw >= 60000) { lastDraw = ms; drawScreen(); }   // ages move on
  delay(5);
}
