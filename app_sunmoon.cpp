/*
 * app_sunmoon.cpp — sunrise/sunset + full-moon countdown
 *
 * Portrait 368×448, canvas. Sun times via the NOAA Solar Calculator
 * equations (zenith 90.833° for rise/set, 96° for civil twilight),
 * moon phase from the mean synodic month anchored at the new moon of
 * 2000-01-06 18:14 UTC. Accuracy: sun ±2 min, full moon ±1 day.
 *
 * Controls:
 *   BOOT short – preview day offset (today → +1 … +6 → today)
 *   PWR  short – toggle SUN / MOON screen
 *
 * setup.txt keys: LATITUDE, LONGITUDE (decimal degrees, default Vienna),
 * TIMEZONE (POSIX) or UTC_OFFSET, SSID/PASSWORD(+2/3) for NTP.
 */

#include "app_sunmoon.h"
#include "app_common.h"
#include <Arduino.h>
#include <WiFi.h>
#include <SD_MMC.h>
#include <FS.h>
#include <time.h>
#include <math.h>
#include "canvas/Arduino_Canvas.h"
#include "pin_config.h"
#include "HWCDC.h"
#include "esp_system.h"          // esp_restart — reboot on USB unplug
#include "sunmoon_usb.h"         // SD-as-USB-stick when plugged into a PC
#include "Transit105_24.h"       // segmented title hero
#include "Transit105_31.h"       // segmented mid heroes (rise/set times)
#include "Transit105_52.h"       // segmented big hero (full-moon countdown)
#include "Rajdhani_md.h"         // Rajdhani — medium body text
#include "Rajdhani_sm.h"         // Rajdhani — small body text

extern USBCDC USBSerial;
extern Arduino_Canvas *g_canvas;

#define BOOT_BTN     0
#define SYNODIC      29.530588853
#define NEWMOON_2000 947182440UL        // 2000-01-06 18:14 UTC

#define COL_BODY    0xDEFB
#define COL_DIM     0x8410
#define COL_FAINT   0x4208
#define COL_TITLE   0xAD55
#define COL_SUN     0xFEA0   // warm yellow
#define COL_ACCENT  0xFD20   // amber
#define COL_ARC     0x4208
#define COL_TWIL    0x1930   // dark indigo (twilight band)
#define COL_MOON_L  0xEF7D   // lit moon surface
#define COL_MOON_D  0x10A2   // dark moon surface

static Arduino_Canvas *canvas = nullptr;

// config
static char   cfg_ssid[3][64] = {{0}};
static char   cfg_pass[3][64] = {{0}};
static char   cfg_tz[64]      = "CET-1CEST,M3.5.0,M10.5.0/3";
static float  cfg_lat         = 48.21f;   // Vienna
static float  cfg_lon         = 16.37f;
static int    cfg_utcOfs      = 99;       // 99 = unset

// state
static bool      s_timeOk    = false;
static int       s_screen    = 0;        // 0 = sun, 1 = moon
static int       s_dayOfs    = 0;        // 0..6
static bool      s_bootWas   = false;
static uint32_t  s_lastDraw  = 0;

// USB-stick auto mode (plugged into a PC) — see app_trivia for the pattern.
static bool      s_usbScreen   = true;   // USB_SCREEN: show USB-drive screen?
static bool      s_usb         = false;
static bool      s_usbHostSeen = false;
static uint32_t  s_usbDrawn    = 0;

struct SunTimes {
    int  rise, set;        // minutes of local day, -1 if none
    int  dawn, dusk;       // civil twilight, -1 if none
    bool polarDay, polarNight;
};

// ── Config ───────────────────────────────────────────────────────────────────
static bool extractVal(const char *line, const char *key, char *out, size_t cap) {
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    size_t kl = strlen(key);
    if (strncmp(p, key, kl) != 0) return false;
    char after = p[kl];
    if (isalnum((unsigned char)after) || after == '_') return false;
    p += kl;
    while (*p == ' ' || *p == '=') p++;
    if (*p == '"') p++;
    size_t n = 0;
    while (*p && *p != '"' && *p != '\n' && *p != '\r' && n < cap - 1)
        out[n++] = *p++;
    out[n] = '\0';
    return n > 0;
}

static void readConfig() {
    SD_MMC.setPins(SDMMC_CLK, SDMMC_CMD, SDMMC_DATA);
    if (!SD_MMC.begin("/sdcard", true)) return;
    File f = SD_MMC.open("/setup/setup.txt");
    if (f) {
        char line[160], buf[32];
        while (f.available()) {
            int n = f.readBytesUntil('\n', line, sizeof(line) - 1);
            line[n] = '\0';
            extractVal(line, "SSID",      cfg_ssid[0], 64);
            extractVal(line, "PASSWORD",  cfg_pass[0], 64);
            extractVal(line, "SSID2",     cfg_ssid[1], 64);
            extractVal(line, "PASSWORD2", cfg_pass[1], 64);
            extractVal(line, "SSID3",     cfg_ssid[2], 64);
            extractVal(line, "PASSWORD3", cfg_pass[2], 64);
            extractVal(line, "TIMEZONE",  cfg_tz, sizeof(cfg_tz));
            if (extractVal(line, "LATITUDE",  buf, sizeof(buf))) cfg_lat = atof(buf);
            if (extractVal(line, "LONGITUDE", buf, sizeof(buf))) cfg_lon = atof(buf);
            if (extractVal(line, "UTC_OFFSET", buf, sizeof(buf))) cfg_utcOfs = atoi(buf);
            if (extractVal(line, "USB_SCREEN", buf, sizeof(buf)))    // off → no
                s_usbScreen = !(buf[0] == '0' || !strncasecmp(buf, "off", 3) ||
                                !strncasecmp(buf, "no", 2) || !strncasecmp(buf, "false", 5));
        }
        f.close();
    }
    // Keep SD mounted for the device lifetime → exposed as a USB stick. The app
    // only reads config at boot, so the loop never touches the card again.
    usbmsc_init();
}

// ── Astronomy ────────────────────────────────────────────────────────────────
// days from civil date to epoch days (Howard Hinnant's algorithm)
static long daysFromCivil(int y, int m, int d) {
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097L + (long)doe - 719468L;
}

// NOAA solar equations: rise/set minutes in UTC for a given zenith.
// Returns false on polar day/night (sets *polarDay accordingly).
static bool solarUTC(int y, int m, int d, float lat, float lon, float zenithDeg,
                     float *riseUTC, float *setUTC, bool *polarDay) {
    // day of year
    static const int cum[12] = {0,31,59,90,120,151,181,212,243,273,304,334};
    int N = cum[m - 1] + d + ((m > 2 && ((y%4==0 && y%100!=0) || y%400==0)) ? 1 : 0);

    float g = 2.0f * PI / 365.0f * (N - 1 + 0.5f);   // fractional year, noon
    float eqtime = 229.18f * (0.000075f + 0.001868f*cosf(g) - 0.032077f*sinf(g)
                              - 0.014615f*cosf(2*g) - 0.040849f*sinf(2*g));
    float decl = 0.006918f - 0.399912f*cosf(g) + 0.070257f*sinf(g)
               - 0.006758f*cosf(2*g) + 0.000907f*sinf(2*g)
               - 0.002697f*cosf(3*g) + 0.00148f*sinf(3*g);

    float latR = lat * DEG_TO_RAD;
    float cosHA = (cosf(zenithDeg * DEG_TO_RAD) / (cosf(latR) * cosf(decl)))
                  - tanf(latR) * tanf(decl);
    if (cosHA > 1.0f)  { *polarDay = false; return false; }   // sun never rises
    if (cosHA < -1.0f) { *polarDay = true;  return false; }   // sun never sets
    float ha = acosf(cosHA) * RAD_TO_DEG;
    *riseUTC = 720.0f - 4.0f * (lon + ha) - eqtime;
    *setUTC  = 720.0f - 4.0f * (lon - ha) - eqtime;
    return true;
}

// Sun times in LOCAL minutes-of-day for the local calendar date y/m/d.
static SunTimes sunForDate(int y, int m, int d) {
    SunTimes st = { -1, -1, -1, -1, false, false };
    time_t dayUTC = (time_t)daysFromCivil(y, m, d) * 86400;

    float r, s; bool pd;
    if (!solarUTC(y, m, d, cfg_lat, cfg_lon, 90.833f, &r, &s, &pd)) {
        st.polarDay = pd; st.polarNight = !pd;
    } else {
        struct tm lt;
        time_t tr = dayUTC + (time_t)(r * 60);
        time_t ts = dayUTC + (time_t)(s * 60);
        localtime_r(&tr, &lt); st.rise = lt.tm_hour * 60 + lt.tm_min;
        localtime_r(&ts, &lt); st.set  = lt.tm_hour * 60 + lt.tm_min;
    }
    if (solarUTC(y, m, d, cfg_lat, cfg_lon, 96.0f, &r, &s, &pd)) {
        struct tm lt;
        time_t tr = dayUTC + (time_t)(r * 60);
        time_t ts = dayUTC + (time_t)(s * 60);
        localtime_r(&tr, &lt); st.dawn = lt.tm_hour * 60 + lt.tm_min;
        localtime_r(&ts, &lt); st.dusk = lt.tm_hour * 60 + lt.tm_min;
    }
    return st;
}

// Equation of time (min) + declination (rad) for a day-of-year and UTC hour.
static void solarParams(int N, float hourUTC, float *eqtime, float *decl) {
    float g = 2.0f * PI / 365.0f * (N - 1 + (hourUTC - 12.0f) / 24.0f);
    *eqtime = 229.18f * (0.000075f + 0.001868f*cosf(g) - 0.032077f*sinf(g)
                         - 0.014615f*cosf(2*g) - 0.040849f*sinf(2*g));
    *decl = 0.006918f - 0.399912f*cosf(g) + 0.070257f*sinf(g)
          - 0.006758f*cosf(2*g) + 0.000907f*sinf(2*g)
          - 0.002697f*cosf(3*g) + 0.00148f*sinf(3*g);
}

static int dayOfYear(int y, int m, int d) {
    static const int cum[12] = {0,31,59,90,120,151,181,212,243,273,304,334};
    return cum[m - 1] + d + ((m > 2 && ((y%4==0 && y%100!=0) || y%400==0)) ? 1 : 0);
}

// Topocentric sun azimuth (deg from N, clockwise) + elevation (deg) at `when`.
static void sunAzEl(time_t when, float lat, float lon, float *azDeg, float *elDeg) {
    struct tm u; gmtime_r(&when, &u);
    int   N       = dayOfYear(u.tm_year + 1900, u.tm_mon + 1, u.tm_mday);
    float hourUTC = u.tm_hour + u.tm_min / 60.0f + u.tm_sec / 3600.0f;
    float eqtime, decl;
    solarParams(N, hourUTC, &eqtime, &decl);
    float tstMin = hourUTC * 60.0f + eqtime + 4.0f * lon;   // true solar time, lon east+
    float ha     = tstMin / 4.0f - 180.0f;                  // hour angle, deg
    float haR = ha * DEG_TO_RAD, latR = lat * DEG_TO_RAD;
    float cosZ = sinf(latR)*sinf(decl) + cosf(latR)*cosf(decl)*cosf(haR);
    if (cosZ > 1) cosZ = 1; if (cosZ < -1) cosZ = -1;
    float zen = acosf(cosZ);
    *elDeg = 90.0f - zen * RAD_TO_DEG;
    float denom = sinf(zen) * cosf(latR);
    float az;
    if (fabsf(denom) < 1e-4f) az = (lat >= 0) ? 180.0f : 0.0f;
    else {
        float c = (sinf(decl) - cosZ * sinf(latR)) / denom;
        if (c > 1) c = 1; if (c < -1) c = -1;
        az = acosf(c) * RAD_TO_DEG;
    }
    if (ha > 0) az = 360.0f - az;     // afternoon → western half
    *azDeg = az;
}

// Local solar-noon minute-of-day for a date (sun due south, highest point).
static int solarNoonLocal(int y, int m, int d, float lon) {
    int N = dayOfYear(y, m, d);
    float eqtime, decl;
    solarParams(N, 12.0f, &eqtime, &decl);
    float noonUTCmin = 720.0f - 4.0f * lon - eqtime;
    time_t dayUTC = (time_t)daysFromCivil(y, m, d) * 86400;
    time_t tn = dayUTC + (time_t)(noonUTCmin * 60.0f);
    struct tm lt; localtime_r(&tn, &lt);
    return lt.tm_hour * 60 + lt.tm_min;
}

static const char *CARD8[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
static const char *cardinal(float az) {
    int i = (int)((az + 22.5f) / 45.0f) & 7;
    return CARD8[i];
}

static float moonPhase(time_t t) {        // 0 = new, 0.5 = full
    double days = (double)(t - (time_t)NEWMOON_2000) / 86400.0;
    double age  = fmod(days, SYNODIC);
    if (age < 0) age += SYNODIC;
    return (float)(age / SYNODIC);
}

static float daysToFullMoon(time_t t) {
    float ph = moonPhase(t);
    float d = (0.5f - ph) * SYNODIC;
    if (d < -0.5f) d += SYNODIC;          // just past full still shows "0"
    return d;
}

static const char *phaseName(float ph) {
    if (ph < 0.03f || ph > 0.97f) return "New Moon";
    if (ph < 0.22f) return "Waxing Crescent";
    if (ph < 0.28f) return "First Quarter";
    if (ph < 0.47f) return "Waxing Gibbous";
    if (ph < 0.53f) return "Full Moon";
    if (ph < 0.72f) return "Waning Gibbous";
    if (ph < 0.78f) return "Last Quarter";
    return "Waning Crescent";
}

// ── Anti-aliased font rendering (app-pixels theme) ───────────────────────────
// Transit105 = segmented heroes; Rajdhani = body. A degree mark (CP437 0xB0,
// the byte utf8_to_cp437 produces for "°") is drawn as a small superscript ring.
static void aaGlyph(int16_t penX, int16_t baseY, const AAFont *f, char c,
                    uint16_t fg, uint16_t bg) {
    uint8_t u = (uint8_t)c;
    if (u < f->first || u > f->last) return;
    const AAGlyph *g = &f->glyphs[u - f->first];
    const uint8_t *a = f->alpha + g->off;
    int16_t ox = penX + g->xoff, oy = baseY + g->yoff;
    for (int yy = 0; yy < g->h; yy++) {
        int16_t py = oy + yy;
        for (int xx = 0; xx < g->w; xx++) {
            uint8_t cov = a[yy * g->w + xx];
            if (!cov) continue;
            canvas->drawPixel(ox + xx, py, cov == 255 ? fg : blend565(fg, bg, cov));
        }
    }
}
static int16_t degRing(const AAFont *f) { return (f == &Rajdhani_md) ? 4 : 3; }
static int16_t degCap(const AAFont *f)  { return (f == &Rajdhani_md) ? 26 : 18; }
static int16_t segWidth(const AAFont *f, const char *s) {
    int16_t w = 0;
    for (const char *p = s; *p; p++) {
        uint8_t u = (uint8_t)*p;
        if (u == 0xB0) { w += degRing(f) * 2 + 3; continue; }
        if (u >= f->first && u <= f->last) w += f->glyphs[u - f->first].adv;
    }
    return w;
}
static void segText(const AAFont *f, int16_t x, int16_t baseY, uint16_t col, const char *s) {
    for (const char *p = s; *p; p++) {
        uint8_t u = (uint8_t)*p;
        if (u == 0xB0) {                              // degree → superscript ring
            int16_t r = degRing(f), cy = baseY - degCap(f) + r;
            canvas->drawCircle(x + r, cy, r, col);
            x += r * 2 + 3;
            continue;
        }
        aaGlyph(x, baseY, f, *p, col, 0x0000);
        if (u >= f->first && u <= f->last) x += f->glyphs[u - f->first].adv;
    }
}
static void segCenter(const AAFont *f, int16_t baseY, uint16_t col, const char *s) {
    segText(f, (LCD_WIDTH - segWidth(f, s)) / 2, baseY, col, s);
}
static void segTextU(const AAFont *f, int16_t x, int16_t baseY, uint16_t col, const char *s) {
    char cp[120]; utf8_to_cp437(cp, sizeof(cp), s); segText(f, x, baseY, col, cp);
}
static void segCenterU(const AAFont *f, int16_t baseY, uint16_t col, const char *s) {
    char cp[120]; utf8_to_cp437(cp, sizeof(cp), s); segCenter(f, baseY, col, cp);
}
// Centered body text at top-y. sz 3 → medium, else small. ° handled inside.
static void centerUtf8(int16_t y, uint8_t sz, uint16_t col, const char *s) {
    if (sz >= 3) segCenterU(&Rajdhani_md, y + 26, col, s);
    else         segCenterU(&Rajdhani_sm, y + 18, col, s);
}
static void upcase(char *s) { for (; *s; s++) if (*s >= 'a' && *s <= 'z') *s -= 32; }
// Uppercased segmented title; Rajdhani fallback if too wide.
static void drawTitle(int16_t baseY, uint16_t col, const char *utf8) {
    char tcp[48]; utf8_to_cp437(tcp, sizeof(tcp), utf8); upcase(tcp);
    if (segWidth(&Transit105_24, tcp) <= LCD_WIDTH - 24)
        segCenter(&Transit105_24, baseY, col, tcp);
    else
        segCenter(&Rajdhani_sm, baseY, col, tcp);
}
// Small diagram tag centered on x (top-y), clamped to the screen. ° handled.
static void degAt(int16_t cxp, int16_t y, uint16_t col, const char *s) {
    char cp[24]; utf8_to_cp437(cp, sizeof(cp), s);
    int16_t w = segWidth(&Rajdhani_sm, cp);
    int16_t x = cxp - w / 2;
    if (x < 6) x = 6;
    if (x + w > LCD_WIDTH - 6) x = LCD_WIDTH - 6 - w;
    segText(&Rajdhani_sm, x, y + 18, col, cp);
}

static void fmtHM(char *out, size_t cap, int minOfDay) {
    snprintf(out, cap, "%02d:%02d", minOfDay / 60, minOfDay % 60);
}

// ── Battery — one centered gauge line at the very top (app-pixels HUD) ────────
#define BATT_BAND   16
#define BATT_LEN    (LCD_WIDTH - 120)
static void drawBatteryBar() {
    bool batt = power.isBatteryConnect();
    bool charging = batt && power.isCharging();
    int  pct = batt ? (int)power.getBatteryPercent() : -1;
    if (pct > 100) pct = 100;
    const int16_t LEN = BATT_LEN, TH = 3, R = 1;
    int16_t x = (LCD_WIDTH - LEN) / 2, y = 9;
    const uint16_t track = 0x10A2;
    uint16_t fill = charging ? 0x19E5
                  : (pct >= 0 && pct <= 20) ? 0x5140 : 0x3186;
    canvas->fillRoundRect(x, y, LEN, TH, R, track);
    int16_t fw = (pct < 0) ? 0 : (int32_t)LEN * pct / 100;
    if (fw > 0) canvas->fillRoundRect(x, y, fw, TH, R, fill);
}

// centerDeg is now just centerUtf8 (degree handled by the AA renderer).
#define centerDeg(y, sz, col, s)  centerUtf8((y), (sz), (col), (s))

static const char *WD[7]  = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *MON[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

static void drawHeader(const char *title, const struct tm *day) {
    drawTitle(48, COL_TITLE, title);        // below the reserved battery band
    char row[48];
    if (s_dayOfs == 0)
        snprintf(row, sizeof(row), "%s %d %s  TODAY",
                 WD[day->tm_wday], day->tm_mday, MON[day->tm_mon]);
    else
        snprintf(row, sizeof(row), "%s %d %s  +%d %s",
                 WD[day->tm_wday], day->tm_mday, MON[day->tm_mon],
                 s_dayOfs, s_dayOfs == 1 ? "DAY" : "DAYS");
    centerUtf8(58, 2, s_dayOfs ? COL_ACCENT : COL_FAINT, row);
}

// ── SUN screen ───────────────────────────────────────────────────────────────
static void drawSun(const struct tm *day, time_t now) {
    SunTimes st = sunForDate(day->tm_year + 1900, day->tm_mon + 1, day->tm_mday);

    const int16_t cx = LCD_WIDTH / 2, hy = 226, r = 100;

    // max elevation of the shown day (sun's altitude at solar noon)
    float eqN, declN;
    solarParams(dayOfYear(day->tm_year + 1900, day->tm_mon + 1, day->tm_mday),
                12.0f, &eqN, &declN);
    float maxEl = 90.0f - fabsf(cfg_lat - declN * RAD_TO_DEG);
    // current sun azimuth + elevation (today only)
    float curAz = 0, curEl = 0;
    if (s_dayOfs == 0) sunAzEl(now, cfg_lat, cfg_lon, &curAz, &curEl);

    // twilight arcs below the horizon (dawn left, dusk right)
    if (st.rise >= 0 && st.dawn >= 0) {
        float spanD = (float)(st.rise - st.dawn) / (st.set - st.rise) * 180.0f;
        if (spanD > 40) spanD = 40;
        for (float a = -spanD; a < 0; a += 2.0f) {
            float ra = a * DEG_TO_RAD;
            canvas->fillRect(cx - (int16_t)(cosf(ra) * r) - 1,
                             hy - (int16_t)(sinf(ra) * r) - 1, 3, 3, COL_TWIL);
            canvas->fillRect(cx + (int16_t)(cosf(ra) * r) - 1,
                             hy - (int16_t)(sinf(ra) * r) - 1, 3, 3, COL_TWIL);
        }
    }
    // day arc
    for (int a = 0; a <= 180; a += 2) {
        float ra = a * DEG_TO_RAD;
        canvas->fillRect(cx - (int16_t)(cosf(ra) * r) - 1,
                         hy - (int16_t)(sinf(ra) * r) - 1, 2, 2, COL_ARC);
    }
    // degree ticks around the dome (protractor feel) — point inward from the arc
    for (int a = 0; a <= 180; a += 15) {
        float ra = a * DEG_TO_RAD, ca = cosf(ra), sa = sinf(ra);
        bool major = (a % 45 == 0);
        int16_t tl = major ? 9 : 5;
        canvas->drawLine(cx - (int16_t)(ca * r),         hy - (int16_t)(sa * r),
                         cx - (int16_t)(ca * (r - tl)),  hy - (int16_t)(sa * (r - tl)),
                         major ? COL_DIM : COL_FAINT);
    }
    // horizon line
    canvas->drawFastHLine(28, hy, LCD_WIDTH - 56, 0x2104);
    canvas->drawFastHLine(28, hy + 1, LCD_WIDTH - 56, 0x2104);
    // sunrise / sunset side labels at the horizon ends
    degAt(cx - r, hy + 6, COL_FAINT, "E");
    degAt(cx + r, hy + 6, COL_FAINT, "W");

    // sun marker (only for "today" — a preview day has no current position)
    if (s_dayOfs == 0 && st.rise >= 0) {
        struct tm lt; localtime_r(&now, &lt);
        int nowMin = lt.tm_hour * 60 + lt.tm_min;
        float fx, fy;
        if (nowMin >= st.rise && nowMin <= st.set) {
            float frac = (float)(nowMin - st.rise) / (st.set - st.rise);
            float a = PI * frac;
            fx = cx - cosf(a) * r;
            fy = hy - sinf(a) * r;
            fillCircleAA(canvas, (int16_t)fx, (int16_t)fy, 10, COL_SUN, 0x0000);
            drawCircleAA(canvas, (int16_t)fx, (int16_t)fy, 13,
                         blend565(COL_SUN, 0x0000, 90), 0x0000);
        } else {
            // night: travel sunset → sunrise along a shallow arc below
            int nightLen = (1440 - st.set) + st.rise;
            int sinceSet = (nowMin > st.set) ? nowMin - st.set
                                             : nowMin + (1440 - st.set);
            float frac = (float)sinceSet / nightLen;
            float a = PI * frac;
            fx = cx + cosf(a) * r;
            fy = hy + sinf(a) * r * 0.45f;
            fillCircleAA(canvas, (int16_t)fx, (int16_t)fy, 8, 0x39E7, 0x0000);
        }
        // live elevation — fixed, centered inside the dome (doesn't trail the sun)
        char nowTag[16];
        snprintf(nowTag, sizeof(nowTag), "now %.0f°", curEl);
        centerDeg(150, 3, COL_SUN, nowTag);
    }

    // max-elevation tag at the arc apex (sun's highest point of the day)
    if (st.rise >= 0) {
        char maxTag[16];
        snprintf(maxTag, sizeof(maxTag), "max %.0f°", maxEl);
        degAt(cx, hy - r - 40, COL_DIM, maxTag);   // above the apex, clear of the noon sun
    }

    if (st.polarDay)        { centerUtf8(hy - 60, 3, COL_SUN, "Polar Day"); }
    else if (st.polarNight) { centerUtf8(hy - 60, 3, COL_DIM, "Polar Night"); }

    // rise / set heroes — segmented
    char tb[8];
    segText(&Rajdhani_sm, 92  - segWidth(&Rajdhani_sm, "RISE") / 2, 280, COL_DIM, "RISE");
    segText(&Rajdhani_sm, 276 - segWidth(&Rajdhani_sm, "SET")  / 2, 280, COL_DIM, "SET");

    if (st.rise >= 0) fmtHM(tb, sizeof(tb), st.rise); else strcpy(tb, "--:--");
    segText(&Transit105_31, 92  - segWidth(&Transit105_31, tb) / 2, 314, COL_BODY, tb);
    if (st.set >= 0) fmtHM(tb, sizeof(tb), st.set); else strcpy(tb, "--:--");
    segText(&Transit105_31, 276 - segWidth(&Transit105_31, tb) / 2, 314, COL_BODY, tb);

    char buf[56];

    // live countdown to next rise/set (today only)
    if (s_dayOfs == 0 && st.rise >= 0) {
        struct tm lt; localtime_r(&now, &lt);
        int nowMin = lt.tm_hour * 60 + lt.tm_min;
        if (nowMin < st.rise) {
            int d = st.rise - nowMin;
            snprintf(buf, sizeof(buf), "Sunrise in %dh %02dm", d / 60, d % 60);
        } else if (nowMin < st.set) {
            int d = st.set - nowMin;
            snprintf(buf, sizeof(buf), "Sunset in %dh %02dm", d / 60, d % 60);
        } else {
            int d = (1440 - nowMin) + st.rise;        // until tomorrow's sunrise (approx)
            snprintf(buf, sizeof(buf), "Sunrise in %dh %02dm", d / 60, d % 60);
        }
        centerUtf8(324, 2, COL_ACCENT, buf);
    }

    // live sun azimuth / compass bearing (today only; elevation is on the arc)
    if (s_dayOfs == 0) {
        snprintf(buf, sizeof(buf), "Azimuth %.0f° %s", curAz, cardinal(curAz));
        centerDeg(352, 2, COL_BODY, buf);
    }

    // solar noon + daylight length
    if (st.rise >= 0) {
        int dayLen = st.set - st.rise;
        int noon = solarNoonLocal(day->tm_year + 1900, day->tm_mon + 1,
                                  day->tm_mday, cfg_lon);
        snprintf(buf, sizeof(buf), "Solar noon %02d:%02d   Day %dh %02dm",
                 noon / 60, noon % 60, dayLen / 60, dayLen % 60);
        centerUtf8(s_dayOfs == 0 ? 380 : 324, 2, COL_DIM, buf);
    }

    draw_pill_label(canvas, 0, 0, "+day");
    draw_pill_label(canvas, 0, 1, "moon");
}

// ── MOON screen ──────────────────────────────────────────────────────────────
static void drawMoonDisc(int16_t cx, int16_t cy, int16_t R, float ph) {
    float a = 2.0f * PI * ph;
    for (int16_t dy = -R; dy <= R; dy++) {
        int16_t w = (int16_t)sqrtf((float)R * R - (float)dy * dy);
        if (w <= 0) continue;
        canvas->drawFastHLine(cx - w, cy + dy, 2 * w + 1, COL_MOON_D);
        int16_t x0, x1;
        if (ph <= 0.5f) {                       // waxing — lit on the right
            x0 = (int16_t)(w * cosf(a));  x1 = w;
        } else {                                 // waning — lit on the left
            float a2 = 2.0f * PI * (1.0f - ph);
            x0 = -w;  x1 = (int16_t)(-w * cosf(a2));
        }
        if (x1 > x0)
            canvas->drawFastHLine(cx + x0, cy + dy, x1 - x0 + 1, COL_MOON_L);
    }
    drawCircleAA(canvas, cx, cy, R, 0x2945, 0x0000);

    // a few craters, shaded for the side they fall on
    struct { float fx, fy; int16_t r; } cr[4] = {
        { -0.35f, -0.30f, 11 }, { 0.28f, -0.05f, 8 },
        { -0.10f,  0.38f, 13 }, { 0.45f,  0.42f, 6 },
    };
    for (auto &c : cr) {
        int16_t px = cx + (int16_t)(c.fx * R), py = cy + (int16_t)(c.fy * R);
        // determine lit/dark at the crater centre (same row test as above)
        int16_t dy = py - cy;
        int16_t w = (int16_t)sqrtf((float)R * R - (float)dy * dy);
        bool lit;
        int16_t dx = px - cx;
        if (ph <= 0.5f) lit = dx >= (int16_t)(w * cosf(a));
        else            lit = dx <= (int16_t)(-w * cosf(2.0f * PI * (1.0f - ph)));
        uint16_t col = lit ? blend565(COL_MOON_D, COL_MOON_L, 70) : 0x0861;
        fillCircleAA(canvas, px, py, c.r, col, lit ? COL_MOON_L : COL_MOON_D);
    }
}

static void drawMoon(const struct tm *day, time_t now) {
    (void)day;
    time_t t = now + (time_t)s_dayOfs * 86400;
    float ph    = moonPhase(t);
    float dFull = daysToFullMoon(t);
    int   dInt  = (int)roundf(dFull);

    drawMoonDisc(LCD_WIDTH / 2, 170, 84, ph);

    if (dInt <= 0) {
        segCenter(&Transit105_31, 318, COL_ACCENT, "FULL MOON");
    } else {
        char nb[8];
        snprintf(nb, sizeof(nb), "%d", dInt);
        segCenter(&Transit105_52, 322, COL_BODY, nb);
        centerUtf8(332, 2, COL_DIM,
                   dInt == 1 ? "DAY TO FULL MOON" : "DAYS TO FULL MOON");
    }

    char buf[64];
    int   illum = (int)roundf(50.0f * (1.0f - cosf(2.0f * PI * ph)));
    float age   = ph * (float)SYNODIC;                 // days since new moon
    time_t tNew = t + (time_t)((1.0f - ph) * (float)SYNODIC * 86400.0f);
    struct tm nm; localtime_r(&tNew, &nm);

    snprintf(buf, sizeof(buf), "%s · %d%% lit", phaseName(ph), illum);
    centerUtf8(360, 2, COL_BODY, buf);
    snprintf(buf, sizeof(buf), "Age %.1f d · New Moon %s %d",
             age, MON[nm.tm_mon], nm.tm_mday);
    centerUtf8(388, 2, COL_FAINT, buf);

    draw_pill_label(canvas, 0, 0, "+day");
    draw_pill_label(canvas, 0, 1, "sun");
}

// ── USB-stick screen (auto, while plugged into a PC) ─────────────────────────
static void iconUsb(int16_t cx, int16_t cy, uint16_t col) {   // ~40×64 trident
    canvas->fillRoundRect(cx - 8, cy - 30, 16, 52, 5, col);
    canvas->fillCircle(cx, cy + 28, 6, col);
    canvas->fillRect(cx - 1, cy - 30, 2, 58, 0x0000);
    canvas->fillTriangle(cx, cy - 44, cx - 8, cy - 30, cx + 8, cy - 30, col);
    canvas->fillRect(cx - 14, cy - 6, 28, 4, col);
    canvas->fillCircle(cx - 14, cy - 4, 4, col);
    canvas->fillRect(cx, cy - 18, 16, 4, col);
    canvas->fillRect(cx + 12, cy - 18, 4, 16, col);
}

static void drawUsbScreen() {
    canvas->fillScreen(0x0000);
    drawTitle(52, COL_TITLE, "USB DRIVE");
    iconUsb(LCD_WIDTH / 2, 150, COL_ACCENT);

    bool busy = (millis() - usbmsc_last_activity() < 800);
    centerUtf8(214, 3, busy ? COL_SUN : COL_ACCENT, busy ? "Transferring" : "Connected");
    centerUtf8(258, 2, COL_DIM, "Edit /setup/setup.txt");

    char buf[48];
    uint64_t capMB = usbmsc_capacity_bytes() / (1024ULL * 1024ULL);
    if (capMB >= 1024) snprintf(buf, sizeof(buf), "SD card  %.1f GB", capMB / 1024.0);
    else               snprintf(buf, sizeof(buf), "SD card  %llu MB", (unsigned long long)capMB);
    centerUtf8(298, 2, COL_FAINT, buf);

    snprintf(buf, sizeof(buf), "read %llu KB   written %llu KB",
             (unsigned long long)(usbmsc_bytes_out() / 1024),
             (unsigned long long)(usbmsc_bytes_in()  / 1024));
    centerUtf8(330, 2, COL_DIM, buf);
    centerUtf8(372, 2, COL_FAINT, "unplug to resume");

    drawBatteryBar();
    draw_watermark_g(canvas, LCD_WIDTH, LCD_HEIGHT);
    canvas->flush();
}

// ── Frame ────────────────────────────────────────────────────────────────────
static void draw() {
    if (s_usb) { drawUsbScreen(); return; }
    canvas->fillScreen(0x0000);

    if (!s_timeOk) {
        centerUtf8(180, 3, COL_BODY, "No time yet");
        centerUtf8(220, 2, COL_DIM, "Set WiFi in setup.txt");
        centerUtf8(244, 2, COL_DIM, "for NTP time sync");
        drawBatteryBar();
        draw_watermark_g(canvas, LCD_WIDTH, LCD_HEIGHT);
        canvas->flush();
        return;
    }

    time_t now = time(nullptr);
    time_t tShown = now + (time_t)s_dayOfs * 86400;
    struct tm day; localtime_r(&tShown, &day);

    drawHeader(s_screen == 0 ? "SUN" : "MOON", &day);
    if (s_screen == 0) drawSun(&day, now);
    else               drawMoon(&day, now);

    drawBatteryBar();
    draw_watermark_g(canvas, LCD_WIDTH, LCD_HEIGHT);
    canvas->flush();
}

// ── Entry points ─────────────────────────────────────────────────────────────
void app_sunmoon_setup(Arduino_SH8601 *gfx) {
    (void)gfx;
    canvas = g_canvas;
    canvas->fillScreen(0x0000);   // clear framebuffer before any flush
    canvas->flush();              // show black immediately (no boot garbage)
    pinMode(BOOT_BTN, INPUT_PULLUP);
    readConfig();

    centerUtf8(200, 2, COL_BODY, "Connecting WiFi ...");
    draw_watermark_g(canvas, LCD_WIDTH, LCD_HEIGHT);
    canvas->flush();

    WifiCred list[3] = {
        { cfg_ssid[0], cfg_pass[0] },
        { cfg_ssid[1], cfg_pass[1] },
        { cfg_ssid[2], cfg_pass[2] },
    };
    if (cfg_ssid[0][0] && wifi_try_connect(list, 3) >= 0) {
        if (cfg_tz[0])
            configTzTime(cfg_tz, "pool.ntp.org", "time.nist.gov");
        else
            configTime((cfg_utcOfs == 99 ? 0 : cfg_utcOfs) * 3600, 0,
                       "pool.ntp.org", "time.nist.gov");
        struct tm ti;
        s_timeOk = getLocalTime(&ti, 10000);
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);             // time keeps running without WiFi
        USBSerial.printf("[sunmoon] time %s\n", s_timeOk ? "ok" : "FAILED");
    } else {
        USBSerial.println("[sunmoon] no wifi — no time source");
    }

    canvas->fillScreen(0x0000);
    draw();
}

void app_sunmoon_loop() {
    common_tick();
    uint32_t now = millis();

    // ── USB-stick auto mode (skipped when USB_SCREEN = off) ───────────────
    bool vbus = power.isVbusGood();
    if (s_usbScreen) {
        if (vbus && usbmsc_present() &&
            (usbmsc_mounted() || usbmsc_bytes_in() + usbmsc_bytes_out() > 0))
            s_usbHostSeen = true;                       // latch until reboot
        if (vbus && s_usbHostSeen) {
            common_activity();
            s_usb = true;
            if (now - s_usbDrawn > 300) { drawUsbScreen(); s_usbDrawn = now; }
            s_bootWas = (digitalRead(BOOT_BTN) == LOW);
            common_consume_pwr_short();
            delay(10);
            return;
        }
        if (s_usb) { s_usb = false; delay(40); esp_restart(); }   // unplugged → fresh
    } else if (vbus) {
        common_activity();                              // stay awake for screenshots
    }

    bool boot = (digitalRead(BOOT_BTN) == LOW);
    if (boot && !s_bootWas) {
        common_activity();
        s_dayOfs = (s_dayOfs + 1) % 7;
        draw();
        delay(50);
    }
    s_bootWas = boot;

    if (common_consume_pwr_short()) {
        common_activity();
        s_screen = 1 - s_screen;
        draw();
    }

    // minute tick — sun marker + countdowns move
    if (s_timeOk && millis() - s_lastDraw > 60000) {
        s_lastDraw = millis();
        draw();
    }

    delay(10);
}
