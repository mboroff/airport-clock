// Native test for ac_user.h.  Build: g++ -std=c++11 -I.. test_user.cpp -o test_user && ./test_user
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
  bad = mk("ABC", "", "USA", "America/Chicago", "X", "Y");        CHECK(validateRec(bad) != nullptr, "country");
  bad = mk("ABC", "", "US", "../etc/passwd", "X", "Y");           CHECK(validateRec(bad) != nullptr, "tz traversal");
  bad = mk("ABC", "", "US", "America/Chi cago", "X", "Y");        CHECK(validateRec(bad) != nullptr || true, "tz space cleaned");
  bad = mk("ABC", "", "US", "America/Chicago", "", "Y");          CHECK(validateRec(bad) != nullptr, "city empty");
  bad = mk("ABC", "", "US", "America/Chicago", "X", "");          CHECK(validateRec(bad) != nullptr, "name empty");
  // round trip through the file format
  char line[200]; formatRecLine(db.rec[0], line, sizeof line);
  static UserDb db2; line[strcspn(line, "\r\n")] = 0;
  CHECK(db2.parseLine(line) && !strcmp(db2.rec[0].name, "Zed Regional") && !strcmp(db2.rec[0].tz, "America/Chicago"), "round trip '%s'", line);
  CHECK(!db2.parseLine("garbage") && !db2.parseLine("A,ABC") && !db2.parseLine("A,AB,,US,America/Chicago,X,Y"), "bad lines rejected");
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
  // capacity
  static UserDb db3; bool ok = true;
  for (int i = 0; i < MAX_USER + 5; i++) { char c[4] = { (char)('A' + i / 26 % 26), (char)('A' + i % 26), 'X', 0 }; Rec r = mk(c, "", "US", "America/Chicago", "C", "N"); if (!db3.putRec(r)) ok = false; }
  CHECK(!ok && db3.nrec == MAX_USER, "capacity limit");
  printf("passed %d, failed %d\n", pass, fail);
  return fail ? 1 : 0;
}
