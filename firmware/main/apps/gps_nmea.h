// Pure NMEA 0183 parser for GROVE > GPS (GGA + RMC, any talker). Host-testable, no IDF deps.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct GpsFix {
    // GGA
    int quality = 0;          // 0 = no fix
    int sats = -1;            // satellites in use, -1 unknown
    double alt = 0; bool has_alt = false;
    // RMC
    bool rmc_valid = false;   // status 'A'
    double kmh = 0; bool has_speed = false;
    int y = 0, mo = 0, d = 0; // date (UTC), y = 0 unknown
    int rh = -1, rmi = 0, rss = 0;   // time of the latest RMC (pairs with the date)
    // both
    int hh = -1, mi = 0, ss = 0;   // UTC time of the latest sentence, hh < 0 unknown
    double lat = 0, lon = 0; bool has_pos = false;   // last valid position (show only while fixed)
    uint32_t n_ok = 0, n_bad = 0;
};

static inline int nmea_hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// "$...*hh" with XOR checksum over the bytes between '$' and '*'. Trailing CR/LF allowed.
static inline bool nmea_checksum_ok(const char* s) {
    if (!s || s[0] != '$') return false;
    uint8_t x = 0;
    const char* p = s + 1;
    for (; *p && *p != '*'; p++) x ^= (uint8_t)*p;
    if (*p != '*') return false;
    int h = nmea_hex(p[1]), l = h < 0 ? -1 : nmea_hex(p[2]);
    if (h < 0 || l < 0) return false;
    return x == (uint8_t)(h * 16 + l);
}

// Split the body (after "$", before "*") into fields without collapsing empty ones.
// Returns the field count; fields point into buf, which is modified.
static inline int nmea_split(char* buf, char** f, int max) {
    int n = 0;
    char* p = buf;
    if (max <= 0) return 0;
    f[n++] = p;
    for (; *p && *p != '*'; p++) {
        if (*p == ',') { *p = 0; if (n < max) f[n++] = p + 1; else break; }
    }
    if (*p == '*') *p = 0;
    return n;
}

// "ddmm.mmmm" / "dddmm.mmmm" + hemisphere -> signed decimal degrees.
static inline bool nmea_coord(const char* v, const char* hemi, double* out) {
    if (!v || !*v || !hemi || !*hemi) return false;
    double raw = atof(v);
    int deg = (int)(raw / 100);
    double mins = raw - deg * 100;
    if (mins < 0 || mins >= 60) return false;
    double r = deg + mins / 60.0;
    if (*hemi == 'S' || *hemi == 'W') r = -r;
    else if (*hemi != 'N' && *hemi != 'E') return false;
    *out = r;
    return true;
}
static inline bool nmea_time(const char* v, int* hh, int* mi, int* ss) {
    if (!v || strlen(v) < 6) return false;
    for (int i = 0; i < 6; i++) if (v[i] < '0' || v[i] > '9') return false;
    *hh = (v[0] - '0') * 10 + (v[1] - '0');
    *mi = (v[2] - '0') * 10 + (v[3] - '0');
    *ss = (v[4] - '0') * 10 + (v[5] - '0');
    return *hh < 24 && *mi < 60 && *ss < 61;
}

// Feed one complete sentence. Returns 1 for GGA, 2 for RMC, 0 for other/ignored, -1 for a bad checksum.
static inline int nmea_feed(GpsFix& g, const char* line) {
    if (!line || line[0] != '$') return 0;
    if (!nmea_checksum_ok(line)) { g.n_bad++; return -1; }
    char buf[100];
    size_t L = strlen(line);
    if (L >= sizeof buf) { g.n_bad++; return -1; }
    memcpy(buf, line + 1, L);   // includes the NUL
    char* f[24];
    int n = nmea_split(buf, f, 24);
    if (n < 1 || strlen(f[0]) != 5) return 0;
    const char* id = f[0] + 2;   // skip talker (GP, GN, GL, BD, GA...)
    g.n_ok++;
    if (!strcmp(id, "GGA") && n >= 10) {
        int hh, mi, ss;
        if (nmea_time(f[1], &hh, &mi, &ss)) { g.hh = hh; g.mi = mi; g.ss = ss; }
        g.quality = *f[6] ? atoi(f[6]) : 0;
        g.sats = *f[7] ? atoi(f[7]) : -1;
        double la, lo;
        if (g.quality > 0 && nmea_coord(f[2], f[3], &la) && nmea_coord(f[4], f[5], &lo)) { g.lat = la; g.lon = lo; g.has_pos = true; }
        if (g.quality > 0 && *f[9]) { g.alt = atof(f[9]); g.has_alt = true; } else g.has_alt = false;
        return 1;
    }
    if (!strcmp(id, "RMC") && n >= 10) {
        int hh, mi, ss;
        if (nmea_time(f[1], &hh, &mi, &ss)) { g.hh = g.rh = hh; g.mi = g.rmi = mi; g.ss = g.rss = ss; } else g.rh = -1;
        g.rmc_valid = f[2][0] == 'A';
        double la, lo;
        if (g.rmc_valid && nmea_coord(f[3], f[4], &la) && nmea_coord(f[5], f[6], &lo)) { g.lat = la; g.lon = lo; g.has_pos = true; }
        if (g.rmc_valid && *f[7]) { g.kmh = atof(f[7]) * 1.852; g.has_speed = true; } else g.has_speed = false;
        const char* dt = f[9];
        if (strlen(dt) == 6 && strspn(dt, "0123456789") == 6) {
            g.d = (dt[0] - '0') * 10 + (dt[1] - '0');
            g.mo = (dt[2] - '0') * 10 + (dt[3] - '0');
            g.y = 2000 + (dt[4] - '0') * 10 + (dt[5] - '0');
        } else g.y = 0;
        return 2;
    }
    g.n_ok--;   // not counted: a sentence we do not parse
    return 0;
}

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's days_from_civil).
static inline int64_t nmea_days(int y, int m, int d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}
static inline bool nmea_fixed(const GpsFix& g) { return g.quality > 0 || g.rmc_valid; }
// UTC epoch from the RMC date + time; -1 unless the fix is valid and the date is sane.
static inline int64_t nmea_epoch(const GpsFix& g) {
    if (!g.rmc_valid || g.y < 2024 || g.y > 2099 || g.mo < 1 || g.mo > 12 || g.d < 1 || g.d > 31 || g.rh < 0) return -1;
    return nmea_days(g.y, g.mo, g.d) * 86400 + g.rh * 3600 + g.rmi * 60 + g.rss;
}
