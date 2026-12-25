// ac_user.h - user-added / user-changed airport entries (plain C++11, testable on a PC).
// The base data files on the SD card are never modified. Changes live in <folder>/user.csv, an
// append-only text file (one line per save; a later line for the same IATA code replaces the earlier
// one). There is deliberately no delete.
//   A,IATA,ICAO,CC,TZ,CITY,NAME      an airport (new, or a replacement for an existing code)
//   N,KEY,IATA                       an extra search name ("windy city" -> ORD)
#pragma once
#include "ac_core.h"

namespace ac {

static const int MAX_USER = 120;

inline bool isAlnumUpper(char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
inline void upperInPlace(char *s) { for (; *s; ++s) if (*s >= 'a' && *s <= 'z') *s -= 32; }
inline void copyField(char *dst, size_t cap, const char *src) {
  size_t n = strlen(src); if (n >= cap) n = cap - 1;
  memcpy(dst, src, n); dst[n] = 0;
}
// Make text safe for the data file and the display: no commas/quotes/control or non-ASCII, single spaces, trimmed.
inline void cleanText(char *s) {
  char *w = s; bool sp = false;
  for (char *r = s; *r; ++r) {
    unsigned char c = (unsigned char)*r;
    if (c >= 128) c = '?';
    if (c == ',' || c == '"' || c < 32) c = ' ';
    if (c == ' ') { sp = true; continue; }
    if (sp && w != s) *w++ = ' ';
    sp = false; *w++ = (char)c;
  }
  *w = 0;
}

inline const char *checkRawLens(const char *iata, const char *icao, const char *cc, const char *tz, const char *city, const char *name) {
  if (strlen(iata) > 3) return "IATA code must be 3 characters";
  if (strlen(icao) > 4) return "ICAO code must be 4 characters max";
  if (strlen(cc) > 2) return "Country code must be 2 letters";
  if (strlen(tz) >= sizeof(Rec::tz)) return "Time zone name is too long";
  if (strlen(city) >= sizeof(Rec::city)) return "City name is too long (30 max)";
  if (strlen(name) >= sizeof(Rec::name)) return "Airport name is too long (35 max)";
  return nullptr;
}


// Cleans the record in place. Returns nullptr when it is acceptable, otherwise a message for the user.
inline const char *validateRec(Rec &r) {
  cleanText(r.city); cleanText(r.name); cleanText(r.tz);
  upperInPlace(r.iata); upperInPlace(r.icao); upperInPlace(r.cc);
  if (strlen(r.iata) != 3) return "IATA code must be exactly 3 letters or digits";
  for (const char *p = r.iata; *p; ++p) if (!isAlnumUpper(*p)) return "IATA code: letters and digits only";
  if (r.icao[0]) {
    if (strlen(r.icao) != 4) return "ICAO code must be 4 letters or digits (or leave it empty)";
    for (const char *p = r.icao; *p; ++p) if (!isAlnumUpper(*p)) return "ICAO code: letters and digits only";
  }
  if (strlen(r.cc) != 2 || r.cc[0] < 'A' || r.cc[0] > 'Z' || r.cc[1] < 'A' || r.cc[1] > 'Z') return "Country must be 2 letters, e.g. US";
  if (!r.tz[0]) return "Time zone is required, e.g. America/Chicago";
  for (const char *p = r.tz; *p; ++p) {
    char c = *p;
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '/' || c == '+' || c == '-'))
      return "Time zone name has invalid characters";
  }
  if (strstr(r.tz, "..") || r.tz[0] == '/') return "Time zone name is not valid";
  if (!r.city[0]) return "City is required";
  if (!r.name[0]) return "Airport name is required";
  return nullptr;
}
// Does 'needle' (already normalised, may end in a space) match at the start of any word of 'hay' (normalised)?
inline bool wordPrefixMatch(const char *hay, const char *needle, size_t nl) {
  if (nl == 0) return false;
  for (const char *p = hay; *p;) {
    if (strncmp(p, needle, nl) == 0) return true;
    const char *sp = strchr(p, ' ');
    if (!sp) break;
    p = sp + 1;
  }
  return false;
}
inline void normTrim(const char *in, char *out, size_t cap) {
  size_t n = normalizeKey(in, out, cap);
  while (n > 0 && out[n - 1] == ' ') out[--n] = 0;
}

struct UserAlias { char key[KEY_W + 1]; char iata[4]; };

struct UserDb {
  Rec rec[MAX_USER]; int nrec = 0;
  UserAlias alias[MAX_USER]; int nalias = 0;

  int findIata(const char *c) const { for (int i = 0; i < nrec; i++) if (!strcmp(rec[i].iata, c)) return i; return -1; }
  int findIcao(const char *c) const { for (int i = 0; i < nrec; i++) if (rec[i].icao[0] && !strcmp(rec[i].icao, c)) return i; return -1; }
  bool putRec(const Rec &r) {
    int i = findIata(r.iata);
    if (i < 0) { if (nrec >= MAX_USER) return false; i = nrec++; }
    rec[i] = r; return true;
  }
  bool putAlias(const char *keyText, const char *iata) {
    char k[KEY_W + 2]; normTrim(keyText, k, sizeof k);
    if (strlen(k) < 2 || strlen(k) > KEY_W) return false;
    if (strlen(iata) != 3) return false;
    for (int i = 0; i < nalias; i++) if (!strcmp(alias[i].key, k) && !strcmp(alias[i].iata, iata)) return true;
    if (nalias >= MAX_USER) return false;
    copyField(alias[nalias].key, sizeof alias[nalias].key, k);
    copyField(alias[nalias].iata, sizeof alias[nalias].iata, iata);
    nalias++; return true;
  }
  bool parseLine(const char *line) {
    char buf[220]; copyField(buf, sizeof buf, line);
    char *tok[8]; int nt = 0; char *p = buf; tok[nt++] = p;
    while (*p && nt < 8) { if (*p == ',') { *p = 0; tok[nt++] = p + 1; } ++p; }
    if (nt >= 7 && tok[0][0] == 'A' && !tok[0][1]) {
      Rec r; memset(&r, 0, sizeof r);
      copyField(r.iata, sizeof r.iata, tok[1]); copyField(r.icao, sizeof r.icao, tok[2]);
      copyField(r.cc, sizeof r.cc, tok[3]);     copyField(r.tz, sizeof r.tz, tok[4]);
      copyField(r.city, sizeof r.city, tok[5]); copyField(r.name, sizeof r.name, tok[6]);
      if (validateRec(r)) return false;
      return putRec(r);
    }
    if (nt >= 3 && tok[0][0] == 'N' && !tok[0][1]) { char ia[4]; copyField(ia, sizeof ia, tok[2]); upperInPlace(ia); return putAlias(tok[1], ia); }
    return false;
  }
  // Codes of user airports whose city/name (word start) or alias begins with the normalised search text.
  int match(const char *needle, size_t nl, char out[][4], int maxn) const {
    int n = 0; char k[80];
    auto add = [&](const char *code) {
      for (int i = 0; i < n; i++) if (!strcmp(out[i], code)) return;
      if (n < maxn) { copyField(out[n], 4, code); n++; }
    };
    for (int i = 0; i < nrec; i++) {
      normTrim(rec[i].city, k, sizeof k); bool hit = wordPrefixMatch(k, needle, nl);
      if (!hit) { normTrim(rec[i].name, k, sizeof k); hit = wordPrefixMatch(k, needle, nl); }
      if (hit) add(rec[i].iata);
    }
    for (int i = 0; i < nalias; i++) if (strncmp(alias[i].key, needle, nl) == 0 && nl > 0) add(alias[i].iata);
    return n;
  }
};

inline void formatRecLine(const Rec &r, char *out, size_t n) { snprintf(out, n, "A,%s,%s,%s,%s,%s,%s\n", r.iata, r.icao, r.cc, r.tz, r.city, r.name); }
inline void formatAliasLine(const char *key, const char *iata, char *out, size_t n) { snprintf(out, n, "N,%s,%s\n", key, iata); }

}  // namespace ac
