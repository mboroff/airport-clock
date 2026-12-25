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
// Is this a real calendar date/time? (epochFromCivil itself happily normalises
// 2026-02-31 into March and 25:00 into the next day, so validate before using it
// on anything a human or a possibly-corrupt RTC supplied.)
inline bool validCivil(int y, int mo, int d, int hh, int mi, int ss) {
  static const int dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (mo < 1 || mo > 12 || hh < 0 || hh > 23 || mi < 0 || mi > 59 || ss < 0 || ss > 59) return false;
  int maxd = dim[mo - 1];
  if (mo == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) maxd = 29;
  return d >= 1 && d <= maxd;
}
// Epoch range the clock accepts as "set" and the DS3231 can represent (2000-2099).
static const int64_t EPOCH_MIN_SET = 1700000000LL;   // 2023-11-14, matches clockIsSet()
static const int64_t EPOCH_MAX_RTC = 4102444799LL;   // 2099-12-31 23:59:59 UTC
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
// "+05:45" style; historical offsets with seconds keep them ("-04:56:02").
// out must hold at least 10 bytes.
inline void fmtOffset(char *out, int32_t off) {
  char sign = off < 0 ? '-' : '+';
  int32_t a = off < 0 ? -off : off;
  int hh = a / 3600, mm = (a % 3600) / 60, ss = a % 60;
  out[0] = sign; out[1] = '0' + hh / 10; out[2] = '0' + hh % 10; out[3] = ':';
  out[4] = '0' + mm / 10; out[5] = '0' + mm % 10;
  if (ss) { out[6] = ':'; out[7] = '0' + ss / 10; out[8] = '0' + ss % 10; out[9] = 0; }
  else out[6] = 0;
}

// ---- UTF-8 + accent folding ----
// One accent policy everywhere (search keys, user entries, the phone page): fold Latin
// letters to their ASCII base (ü->u, ñ->n, ß->ss, æ->ae, œ->oe, ł->l, ...), drop
// combining marks, and treat anything else as a separator / '?'. This matches what the
// phone page does with noAccents(), plus the letters NFD cannot decompose (ß, æ, œ, ø...).
// NOTE: build_data.py's norm_key must fold the same way, or names.idx keys for accented
// cities will not match the ASCII keys produced here.
inline int utf8Decode(const char *s, uint32_t &cp) {
  const unsigned char *p = (const unsigned char *)s;
  if (p[0] < 0x80) { cp = p[0]; return 1; }
  int len; uint32_t minv;
  if (p[0] >= 0xC2 && p[0] <= 0xDF) { len = 2; cp = p[0] & 0x1F; minv = 0x80; }
  else if (p[0] >= 0xE0 && p[0] <= 0xEF) { len = 3; cp = p[0] & 0x0F; minv = 0x800; }
  else if (p[0] >= 0xF0 && p[0] <= 0xF4) { len = 4; cp = p[0] & 0x07; minv = 0x10000; }
  else { cp = 0xFFFFFFFFu; return 1; }
  for (int i = 1; i < len; i++) {
    if ((p[i] & 0xC0) != 0x80) { cp = 0xFFFFFFFFu; return 1; }
    cp = (cp << 6) | (p[i] & 0x3F);
  }
  if (cp < minv || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { cp = 0xFFFFFFFFu; return 1; }
  return len;
}
// Fold one codepoint to 1-2 ASCII chars (case preserved) in out[3].
// Returns the length, 0 to drop it (combining mark), or -1 if there is no fold.
inline int foldLatin(uint32_t cp, char out[3]) {
  out[0] = out[1] = out[2] = 0;
  if (cp >= 0x300 && cp <= 0x36F) return 0;                 // combining diacritic
  if (cp == 0x2019 || cp == 0x02BC) { out[0] = '\''; return 1; }
  const char *multi = nullptr;
  char base = 0;
  bool upper = false;
  if (cp >= 0xC0 && cp <= 0xFF && cp != 0xD7 && cp != 0xF7 && cp != 0xDF) {   // ß handled below
    upper = cp <= 0xDE;
    uint32_t c = upper ? cp : cp - 0x20;                    // work in the uppercase block
    if (c <= 0xC5) base = 'A';
    else if (c == 0xC6) multi = "AE";
    else if (c == 0xC7) base = 'C';
    else if (c <= 0xCB) base = 'E';
    else if (c <= 0xCF) base = 'I';
    else if (c == 0xD0) base = 'D';
    else if (c == 0xD1) base = 'N';
    else if (c <= 0xD6 || c == 0xD8) base = 'O';
    else if (c <= 0xDC) base = 'U';
    else if (c == 0xDD || cp == 0xFF) base = 'Y';
    else if (c == 0xDE) multi = "TH";
  } else if (cp == 0xDF) { multi = "SS"; upper = false; }
  else if (cp == 0x1E9E) { multi = "SS"; upper = true; }
  else if (cp >= 0x100 && cp <= 0x17F) {
    upper = (cp % 2 == 0) && cp != 0x138 && cp != 0x149 && cp != 0x17F;
    if (cp <= 0x105) base = 'A';
    else if (cp <= 0x10D) base = 'C';
    else if (cp <= 0x111) base = 'D';
    else if (cp <= 0x11B) base = 'E';
    else if (cp <= 0x123) base = 'G';
    else if (cp <= 0x127) base = 'H';
    else if (cp <= 0x131) base = 'I';
    else if (cp <= 0x133) multi = "IJ";
    else if (cp <= 0x135) base = 'J';
    else if (cp <= 0x138) base = 'K';
    else if (cp <= 0x142) base = 'L';
    else if (cp <= 0x14B) base = 'N';
    else if (cp <= 0x151) base = 'O';
    else if (cp <= 0x153) multi = "OE";
    else if (cp <= 0x159) base = 'R';
    else if (cp <= 0x161) base = 'S';
    else if (cp <= 0x167) base = 'T';
    else if (cp <= 0x173) base = 'U';
    else if (cp <= 0x175) base = 'W';
    else if (cp <= 0x178) base = 'Y';
    else base = 'Z';                                        // 0x179-0x17E; 0x17F long s below
    if (cp == 0x17F) base = 'S';   // long s, lower-case via upper=false above
  }
  else if (cp == 0x1A0 || cp == 0x1A1) { base = 'O'; upper = cp == 0x1A0; }
  else if (cp == 0x1AF || cp == 0x1B0) { base = 'U'; upper = cp == 0x1AF; }
  else if (cp >= 0x218 && cp <= 0x219) { base = 'S'; upper = cp == 0x218; }
  else if (cp >= 0x21A && cp <= 0x21B) { base = 'T'; upper = cp == 0x21A; }
  else return -1;
  if (multi) {
    out[0] = multi[0]; out[1] = multi[1];
    if (!upper) { out[0] += 32; out[1] += 32; }
    return 2;
  }
  out[0] = upper ? base : (char)(base + 32);
  return 1;
}

// ---- search-key normalisation (same rules as build_data.py norm_key) ----
inline size_t normalizeKey(const char *in, char *out, size_t outMax) {
  size_t n = 0; bool pending = false, any = false;
  for (const char *p = in; *p;) {
    uint32_t cp; int adv = utf8Decode(p, cp); p += adv;
    if (cp == '\'' || cp == 0x2019 || cp == 0x02BC) continue;   // apostrophes vanish, no word break
    char folded[3]; int flen;
    if (cp < 128) {
      char c = (char)cp;
      if (c >= 'A' && c <= 'Z') c += 32;
      folded[0] = c; folded[1] = 0;
      flen = ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) ? 1 : -1;
    } else flen = foldLatin(cp, folded);
    if (flen == 0) continue;                                     // combining mark
    if (flen < 0) { pending = true; continue; }
    for (int i = 0; i < flen; i++) {
      char c = folded[i];
      if (c >= 'A' && c <= 'Z') c += 32;
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) { pending = true; continue; }
      if (pending && any && n + 1 < outMax) out[n++] = ' ';
      pending = false;
      if (n + 1 < outMax) out[n++] = c;
      any = true;
    }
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
    if (!readAt(mid, buf)) return n;   // read failed: report "no matches", never search stale bytes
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
  // Generous sanity limits (real zone files are far below these) so the size arithmetic
  // below cannot overflow size_t on a 32-bit target when the file is corrupt.
  struct Counts {
    static bool sane(uint32_t isut, uint32_t isstd, uint32_t leap, uint32_t tc, uint32_t yc, uint32_t cc) {
      return tc <= 10000 && yc >= 1 && yc <= 256 && cc <= 4096 && leap <= 1000 && isstd <= 256 && isut <= 256;
    }
  };
  uint32_t isut = be32(b + 20), isstd = be32(b + 24), leap = be32(b + 28);
  uint32_t tc = be32(b + 32), yc = be32(b + 36), cc = be32(b + 40);
  if (!Counts::sane(isut, isstd, leap, tc, yc, cc)) return false;
  size_t skip = 44 + (size_t)tc * 4 + tc + (size_t)yc * 6 + cc + (size_t)leap * 8 + isstd + isut;
  if (skip + 44 > len) return false;
  const uint8_t *h = b + skip;
  if (memcmp(h, "TZif", 4) != 0 || h[4] == 0) return false;
  isut = be32(h + 20); isstd = be32(h + 24); leap = be32(h + 28);
  tc = be32(h + 32); yc = be32(h + 36); cc = be32(h + 40);
  if (!Counts::sane(isut, isstd, leap, tc, yc, cc)) return false;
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
  bool beyondTable;           // after the last stored transition, with DST rules in the footer:
                              // off/dst/abbr are frozen at the last type and may be wrong.
                              // Callers MUST surface this rather than present the time as exact.
};
inline bool zoneLookup(const Zone &z, int64_t t, Local &out) {
  if (!z.ok) return false;
  uint32_t lo = 0, hi = z.timecnt;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    if (be64(z.times + (size_t)mid * 8) <= t) lo = mid + 1; else hi = mid;
  }
  uint32_t ti;
  if (lo == 0) {
    // Before the first stored transition (or no transitions): RFC 8536 readers use the
    // first standard-time type, falling back to the first type if every type is DST.
    ti = 0;
    for (uint32_t i = 0; i < z.typecnt; i++) if (z.types[(size_t)i * 6 + 4] == 0) { ti = i; break; }
  } else ti = z.idx[lo - 1];
  if (ti >= z.typecnt) return false;
  const uint8_t *p = z.types + (size_t)ti * 6;
  out.off = (int32_t)be32(p);
  out.dst = p[4] != 0;
  uint32_t ai = p[5];
  // Only hand out the abbreviation if it is NUL-terminated inside the char table,
  // so a corrupt file cannot make a %s read past the end of the buffer.
  out.abbr = (ai < z.charcnt && memchr(z.chars + ai, 0, z.charcnt - ai)) ? (const char *)(z.chars + ai) : "?";
  out.beyondTable = (z.timecnt > 0 && lo == z.timecnt && z.hasRules);
  return true;
}

}  // namespace ac
