// Native test for ac_user.h.  Build: g++ -std=c++11 -I. test_user.cpp -o test_user && ./test_user
#include <cstdio>
#include "ac_user.h"
using namespace ac;
static int pass = 0, fail = 0;
#define CHECK(c, ...) do { if (c) pass++; else { fail++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)
static Rec mk(const char *i, const char *ic, const char *cc, const char *tz, const char *city, const char *name) {
  Rec r; memset(&r, 0, sizeof r);
  copyField(r.iata, sizeof r.iata, i); copyField(r.icao, sizeof r.icao, ic); copyField(r.cc, sizeof r.cc, cc);
  copyField(r.tz, sizeof r.tz, tz); copyField(r.city, sizeof r.city, city); copyField(r.name, sizeof r.name, name); return r;
}
int main() {
  static UserDb db;
  Rec a = mk("zzz", "kzzz", "us", "America/Chicago", "  New  Town,  ", "Zed \"Field\" Intl");
  CHECK(validateRec(a) == nullptr, "valid rec rejected");
  CHECK(!strcmp(a.iata, "ZZZ") && !strcmp(a.icao, "KZZZ") && !strcmp(a.cc, "US"), "upper-casing");
  CHECK(!strcmp(a.city, "New Town") && !strcmp(a.name, "Zed Field Intl"), "clean text '%s' '%s'", a.city, a.name);
  CHECK(db.putRec(a), "put");
  CHECK(db.findIata("ZZZ") == 0 && db.findIcao("KZZZ") == 0 && db.findIata("ABC") < 0, "find");
  // change = same IATA, replaces
  Rec b = a; copyField(b.name, sizeof b.name, "Zed Regional");
  CHECK(db.putRec(b) && db.nrec == 1 && !strcmp(db.rec[0].name, "Zed Regional"), "replace");
  // validation failures
  Rec bad;
  bad = mk("AB", "", "US", "America/Chicago", "X", "Y");          CHECK(validateRec(bad) != nullptr, "short iata");
  bad = mk("AB!", "", "US", "America/Chicago", "X", "Y");         CHECK(validateRec(bad) != nullptr, "iata chars");
  bad = mk("ABC", "KAB", "US", "America/Chicago", "X", "Y");      CHECK(validateRec(bad) != nullptr, "short icao");
  // Over-long raw fields must be rejected BEFORE copyField truncates them into valid
  // values ("USA" -> "US" used to slip through validateRec, which only sees the Rec).
  CHECK(checkRawLens("ABC", "", "USA", "America/Chicago", "X", "Y") != nullptr, "country too long");
  CHECK(checkRawLens("ABCD", "", "US", "America/Chicago", "X", "Y") != nullptr, "iata too long");
  CHECK(checkRawLens("ABC", "KABCD", "US", "America/Chicago", "X", "Y") != nullptr, "icao too long");
  bad = mk("ABC", "", "US", "../etc/passwd", "X", "Y");           CHECK(validateRec(bad) != nullptr, "tz traversal");
  bad = mk("ABC", "", "US", "America/Chi cago", "X", "Y");        CHECK(validateRec(bad) != nullptr, "tz space rejected");
  bad = mk("ABC", "", "US", "America/Chicago", "", "Y");          CHECK(validateRec(bad) != nullptr, "city empty");
  bad = mk("ABC", "", "US", "America/Chicago", "X", "");          CHECK(validateRec(bad) != nullptr, "name empty");
  // round trip through the file format
  char line[200]; formatRecLine(db.rec[0], line, sizeof line);
  static UserDb db2; line[strcspn(line, "\r\n")] = 0;
  CHECK(db2.parseLine(line) && !strcmp(db2.rec[0].name, "Zed Regional") && !strcmp(db2.rec[0].tz, "America/Chicago"), "round trip '%s'", line);
  CHECK(!db2.parseLine("garbage") && !db2.parseLine("A,ABC") && !db2.parseLine("A,AB,,US,America/Chicago,X,Y"), "bad lines rejected");
  // Over-long fields in the file are rejected, never truncated into a different airport.
  CHECK(!db2.parseLine("A,ABCD,KABCD,USA,America/Chicago,City,Name"), "over-long line rejected");
  CHECK(db2.findIata("ABC") < 0, "over-long line did not become ABC");
  CHECK(!db2.parseLine("A,QQQ,,US,America/Chicago,City,Name,Extra"), "extra field rejected");
  CHECK(!db2.parseLine("N,windy city,ORDX"), "over-long alias code rejected");
  CHECK(!db2.parseLine("N,windy city,ORD,extra"), "alias extra field rejected");
  // later line replaces earlier
  db2.parseLine("A,ZZZ,KZZZ,US,America/Denver,New Town,Zed Mountain");
  CHECK(db2.nrec == 1 && !strcmp(db2.rec[0].tz, "America/Denver"), "later line wins");
  // aliases + matching
  CHECK(db.putAlias("Windy City", "ZZZ") && db.putAlias("windy  city", "ZZZ") && db.nalias == 1, "alias dedupe");
  CHECK(!db.putAlias("x", "ZZZ") && !db.putAlias("windy", "ZZ"), "alias validation");
  char out[10][4]; char key[64]; size_t kl;
  kl = normalizeKey("new t", key, sizeof key);   CHECK(db.match(key, kl, out, 10) == 1 && !strcmp(out[0], "ZZZ"), "city prefix");
  kl = normalizeKey("regional", key, sizeof key); CHECK(db.match(key, kl, out, 10) == 1, "name word start");
  kl = normalizeKey("windy", key, sizeof key);   CHECK(db.match(key, kl, out, 10) == 1, "alias prefix");
  kl = normalizeKey("qq", key, sizeof key);      CHECK(db.match(key, kl, out, 10) == 0, "no match");
  // trailing space = whole word: exact city/alias must still match
  {
    static UserDb dbt;
    Rec r = mk("NEW", "", "US", "America/Chicago", "New", "Field");
    CHECK(validateRec(r) == nullptr && dbt.putRec(r), "trailing-space fixture");
    CHECK(dbt.putAlias("windy", "NEW"), "trailing-space alias fixture");
    kl = normalizeKey("new ", key, sizeof key);
    CHECK(dbt.match(key, kl, out, 10) == 1 && !strcmp(out[0], "NEW"), "exact city, trailing space");
    kl = normalizeKey("windy ", key, sizeof key);
    CHECK(dbt.match(key, kl, out, 10) == 1, "exact alias, trailing space");
    kl = normalizeKey("newx ", key, sizeof key);
    CHECK(dbt.match(key, kl, out, 10) == 0, "whole word does not over-match");
    kl = normalizeKey("fiel ", key, sizeof key);
    CHECK(dbt.match(key, kl, out, 10) == 0, "partial word + space does not match whole word");
  }
  // accents fold the same way in search keys and in stored text
  {
    char k2[64];
    normalizeKey("Zürich", k2, sizeof k2);       CHECK(!strcmp(k2, "zurich"), "normalize umlaut '%s'", k2);
    normalizeKey("São Paulo", k2, sizeof k2);    CHECK(!strcmp(k2, "sao paulo"), "normalize tilde '%s'", k2);
    normalizeKey("Straße", k2, sizeof k2);       CHECK(!strcmp(k2, "strasse"), "normalize eszett '%s'", k2);
    normalizeKey("Łódź", k2, sizeof k2);         CHECK(!strcmp(k2, "lodz"), "normalize polish '%s'", k2);
    normalizeKey("Zu\xCC\x88rich", k2, sizeof k2); CHECK(!strcmp(k2, "zurich"), "normalize combining mark '%s'", k2);
    Rec r = mk("ZRH", "LSZH", "CH", "Europe/Zurich", "Zürich", "Flughafen Zürich");
    CHECK(validateRec(r) == nullptr && !strcmp(r.city, "Zurich"), "cleanText folds city '%s'", r.city);
    Rec r2 = mk("XXX", "", "DE", "Europe/Berlin", "Straße", "Ærø Œuvre");
    CHECK(validateRec(r2) == nullptr && !strcmp(r2.city, "Strasse") && !strcmp(r2.name, "AEro OEuvre"),
          "cleanText expansions '%s' '%s'", r2.city, r2.name);
    static UserDb dba;
    CHECK(dba.parseLine("A,ZRH,LSZH,CH,Europe/Zurich,Zürich,Flughafen Zürich"), "accented user.csv line");
    kl = normalizeKey("zurich", key, sizeof key);
    CHECK(dba.match(key, kl, out, 10) == 1 && !strcmp(out[0], "ZRH"), "accented entry found by ASCII search");
  }
  // calendar validation for time-setting inputs
  CHECK(validCivil(2026, 12, 25, 14, 30, 0), "valid date");
  CHECK(validCivil(2024, 2, 29, 0, 0, 0) && !validCivil(2026, 2, 29, 0, 0, 0), "leap day");
  CHECK(!validCivil(2026, 2, 31, 0, 0, 0) && !validCivil(2026, 13, 1, 0, 0, 0), "impossible date");
  CHECK(!validCivil(2026, 1, 1, 24, 0, 0) && !validCivil(2026, 1, 1, 0, 60, 0) && !validCivil(2026, 1, 1, 0, 0, 60), "impossible time");
  CHECK(epochFromCivil(2099, 12, 31, 23, 59, 59) == EPOCH_MAX_RTC, "RTC max epoch");
  { char o[12]; fmtOffset(o, 20700); CHECK(!strcmp(o, "+05:45"), "offset hh:mm '%s'", o);
    fmtOffset(o, -17762); CHECK(!strcmp(o, "-04:56:02"), "offset with seconds '%s'", o);
    fmtOffset(o, 0); CHECK(!strcmp(o, "+00:00"), "offset zero '%s'", o); }
  // canPut* agrees with put*, without mutating (callers write to SD before committing)
  CHECK(db.canPutRec(db.rec[0]) && db.canPutAlias("windy city", "ZZZ"), "canPut existing");
  CHECK(!db.canPutAlias("x", "ZZZ") && !db.canPutAlias("windy", "ZZ"), "canPut invalid alias");
  // capacity
  static UserDb db3; bool ok = true;
  for (int i = 0; i < MAX_USER + 5; i++) { char c[4] = { (char)('A' + i / 26 % 26), (char)('A' + i % 26), 'X', 0 }; Rec r = mk(c, "", "US", "America/Chicago", "C", "N"); if (!db3.putRec(r)) ok = false; }
  CHECK(!ok && db3.nrec == MAX_USER, "capacity limit");
  { Rec r = mk("QQQ", "", "US", "America/Chicago", "C", "N"); CHECK(!db3.canPutRec(r), "canPut full, new code"); }
  CHECK(db3.canPutRec(db3.rec[0]), "canPut full, existing code replaces");
  printf("passed %d, failed %d\n", pass, fail);
  return fail ? 1 : 0;
}
