// ac_core.h - Airport Clock core logic. Plain C++11, no Arduino dependencies, so it can be
// tested on a PC (see firmware/test/test_core.cpp) and used unchanged in the ESP32 sketch.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace ac {

// ---- SD data format (must match scripts/build_data.py, format_version=1) ----
static const uint32_t REC_LEN = 112;    // iata.dat / icao.dat record, incl. '\n'
static const uint32_t IDX_LEN = 36;     // names.idx record, incl. '\n'
static const uint32_t KEY_W   = 32;
static const int OFF_IATA = 0,  W_IATA = 3;
static const int OFF_ICAO = 4,  W_ICAO = 4;
static const int OFF_CC   = 9,  W_CC   = 2;
static const int OFF_TZ   = 12, W_TZ   = 32;
static const int OFF_CITY = 45, W_CITY = 30;
static const int OFF_NAME = 76, W_NAME = 35;

// ---- calendar math (Howard Hinnant's algorithms), 64-bit safe ----
inline int64_t daysFromCivil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int64_t)doe - 719468;
}


inline void civilFromDays(int64_t z, int &y, unsigned &m, unsigned &d) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = (unsigned)(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  y = (int)(yoe + era * 400);
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y += (m <= 2);
}
inline int64_t epochFromCivil(int y, int mo, int d, int hh, int mi, int ss) {
  return daysFromCivil(y, mo, d) * 86400 + hh * 3600 + mi * 60 + ss;
}
// Format "YYYY-MM-DD HH:MM:SS" for (utc + offset); returns weekday 0=Sunday
inline int fmtDateTime(char *out, int64_t utc, int32_t offSec) {
  int64_t s = utc + offSec;
  int64_t days = s / 86400, sod = s % 86400;
  if (sod < 0) { sod += 86400; days -= 1; }
  int y; unsigned m, d;
  civilFromDays(days, y, m, d);
  int wd = (int)(((days % 7) + 11) % 7);           // 1970-01-01 was a Thursday (4)
  int hh = (int)(sod / 3600), mi = (int)((sod % 3600) / 60), ss = (int)(sod % 60);
  char *p = out;
  int v = y;
  p[0] = '0' + (v / 1000) % 10; p[1] = '0' + (v / 100) % 10; p[2] = '0' + (v / 10) % 10; p[3] = '0' + v % 10;
  p[4] = '-'; p[5] = '0' + m / 10; p[6] = '0' + m % 10;
  p[7] = '-'; p[8] = '0' + d / 10; p[9] = '0' + d % 10;
  p[10] = ' '; p[11] = '0' + hh / 10; p[12] = '0' + hh % 10;
  p[13] = ':'; p[14] = '0' + mi / 10; p[15] = '0' + mi % 10;
  p[16] = ':'; p[17] = '0' + ss / 10; p[18] = '0' + ss % 10; p[19] = 0;
  return wd;
}
static const char *const WDAY[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
// "+05:45" style
inline void fmtOffset(char *out, int32_t off) {
  char sign = off < 0 ? '-' : '+';
  int32_t a = off < 0 ? -off : off;
  int hh = a / 3600, mm = (a % 3600) / 60;
  out[0] = sign; out[1] = '0' + hh / 10; out[2] = '0' + hh % 10; out[3] = ':';
  out[4] = '0' + mm / 10; out[5] = '0' + mm % 10; out[6] = 0;
}

// ---- search-key normalisation (same rules as build_data.py norm_key) ----
inline size_t normalizeKey(const char *in, char *out, size_t outMax) {
  size_t n = 0; bool pending = false, any = false;
  for (const char *p = in; *p; ++p) {
    unsigned char c = (unsigned char)*p;
    if (c == '\'') continue;
    if (c >= 'A' && c <= 'Z') c += 32;
    bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    if (alnum) {
      if (pending && any && n + 1 < outMax) out[n++] = ' ';
      pending = false;
      if (n + 1 < outMax) out[n++] = (char)c;
      any = true;
    } else pending = true;
  }
  if (pending && any && n + 1 < outMax) out[n++] = ' ';   // keep ONE trailing space ("new " != "new")
  out[n] = 0;
  return n;
}

// ---- fixed-width record helpers ----
inline void field(const char *rec, int off, int len, char *dst) {
  memcpy(dst, rec + off, len);
  int n = len;
  while (n > 0 && dst[n - 1] == ' ') n--;
  dst[n] = 0;
}
// One airport record, parsed from a fixed-width line. (Lives here, not in the .ino, because the
// Arduino build tool inserts function prototypes above any struct defined in the sketch.)
struct Rec { char iata[4], icao[5], cc[3], tz[33], city[31], name[36]; };
inline void parseRec(const char *r, Rec &o) {
  field(r, OFF_IATA, W_IATA, o.iata); field(r, OFF_ICAO, W_ICAO, o.icao); field(r, OFF_CC, W_CC, o.cc);
  field(r, OFF_TZ, W_TZ, o.tz);       field(r, OFF_CITY, W_CITY, o.city); field(r, OFF_NAME, W_NAME, o.name);
}
// readAt(index, buf) must fill one record; returns bool.
template <class F>
bool findExact(F readAt, uint32_t n, int keyOff, const char *key, size_t klen, char *rec) {
  int64_t lo = 0, hi = (int64_t)n - 1;
  while (lo <= hi) {
    int64_t mid = (lo + hi) / 2;
    if (!readAt((uint32_t)mid, rec)) return false;
    int c = memcmp(key, rec + keyOff, klen);
    if (c == 0) return true;
    if (c < 0) hi = mid - 1; else lo = mid + 1;
  }
  return false;
}
template <class F>
uint32_t lowerBound(F readAt, uint32_t n, const char *prefix, size_t plen, char *buf) {
  uint32_t lo = 0, hi = n;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    readAt(mid, buf);
    if (memcmp(buf, prefix, plen) < 0) lo = mid + 1; else hi = mid;
  }
  return lo;
}

// ---- TZif (RFC 8536) v2+ reader ----
inline uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
inline int64_t be64(const uint8_t *p) { return (int64_t)(((uint64_t)be32(p) << 32) | be32(p + 4)); }

struct Zone {
  const uint8_t *times = nullptr, *idx = nullptr, *types = nullptr, *chars = nullptr;
  uint32_t timecnt = 0, typecnt = 0, charcnt = 0;
  bool hasRules = false;      // POSIX footer contains DST rules (',')
  bool ok = false;
  char footer[64] = {0};
};
// The buffer must stay valid while the Zone is used.
inline bool zoneParse(const uint8_t *b, size_t len, Zone &z) {
  z = Zone();
  if (len < 44 || memcmp(b, "TZif", 4) != 0 || b[4] == 0) return false;     // need version 2+
  uint32_t isut = be32(b + 20), isstd = be32(b + 24), leap = be32(b + 28);
  uint32_t tc = be32(b + 32), yc = be32(b + 36), cc = be32(b + 40);
  size_t skip = 44 + (size_t)tc * 4 + tc + (size_t)yc * 6 + cc + (size_t)leap * 8 + isstd + isut;
  if (skip + 44 > len) return false;
  const uint8_t *h = b + skip;
  if (memcmp(h, "TZif", 4) != 0) return false;
  isut = be32(h + 20); isstd = be32(h + 24); leap = be32(h + 28);
  tc = be32(h + 32); yc = be32(h + 36); cc = be32(h + 40);
  size_t off = skip + 44;
  size_t need = off + (size_t)tc * 8 + tc + (size_t)yc * 6 + cc + (size_t)leap * 12 + isstd + isut;
  if (need > len || yc == 0) return false;
  z.timecnt = tc; z.typecnt = yc; z.charcnt = cc;
  z.times = b + off; off += (size_t)tc * 8;
  z.idx = b + off;   off += tc;
  z.types = b + off; off += (size_t)yc * 6;
  z.chars = b + off; off += cc;
  off += (size_t)leap * 12 + isstd + isut;
  if (off < len && b[off] == '\n') {
    size_t i = off + 1, n = 0;
    while (i < len && b[i] != '\n' && n < sizeof(z.footer) - 1) z.footer[n++] = (char)b[i++];
    z.footer[n] = 0;
    z.hasRules = strchr(z.footer, ',') != nullptr;
  }
  z.ok = true;
  return true;
}
struct Local {
  int32_t off; bool dst; const char *abbr;
  bool beyondTable;           // time is after the last stored transition and the zone has DST rules
};
inline bool zoneLookup(const Zone &z, int64_t t, Local &out) {
  if (!z.ok) return false;
  uint32_t lo = 0, hi = z.timecnt;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    if (be64(z.times + (size_t)mid * 8) <= t) lo = mid + 1; else hi = mid;
  }
  uint32_t ti = (lo == 0) ? 0 : z.idx[lo - 1];
  if (ti >= z.typecnt) return false;
  const uint8_t *p = z.types + (size_t)ti * 6;
  out.off = (int32_t)be32(p);
  out.dst = p[4] != 0;
  uint32_t ai = p[5];
  out.abbr = (ai < z.charcnt) ? (const char *)(z.chars + ai) : "?";
  out.beyondTable = (z.timecnt > 0 && lo == z.timecnt && z.hasRules);
  return true;
}

}  // namespace ac
