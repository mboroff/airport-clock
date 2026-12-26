#!/usr/bin/env python3
"""
build_data.py - build the SD-card data set for the Airport Clock.

Runs on Windows 11, macOS, and the Raspberry Pi / Linux.

Windows 11 and macOS
  Install a current Python 3 from python.org, then:
      Windows:  py build_data.py
      macOS:    python3 build_data.py
  Everything goes in Documents/Airport_Data_V9:
      source/        downloaded airport data
      sdcard/ac/     copy this 'ac' folder to the SD card
      .venv/         private Python libraries, installed automatically on the first run
      aliases.csv, overrides.csv   (optional, you create these)

Raspberry Pi / Linux
  Same folders as before (data/ next to the scripts folder). Activate your venv first.

What it does
  1. Downloads the OurAirports airport list (public domain) unless a cached copy exists.
  2. Works out each airport's IANA time zone from its latitude/longitude
     (the 'timezonefinder' package; OurAirports itself has NO time zone column).
  3. Writes fixed-width, sorted files the ESP32 can binary-search straight off the SD card:
        ac/iata.dat    one 112-byte record per airport, sorted by IATA code
        ac/icao.dat    same records, sorted by ICAO code (airports that have one)
        ac/names.idx   36-byte records: search key (city / airport name / alias) + IATA, sorted
        ac/zones/...   the TZif time zone files for every zone used (from the OS tz database)
        ac/meta.txt    layout, counts, tzdata version, build date
        ac/testcases.csv   expected local times (from Python's zoneinfo) for ESP32 testing
  4. Verifies that a minimal TZif reader (the same algorithm the ESP32 will use) agrees with
     Python's zoneinfo at ~50,000 random moments plus every 2027 DST change.
  5. Cross-checks the time zones against OpenFlights (optional, informational).
  6. Writes ac/BUILD_REPORT.txt.

Usage
  python3 build_data.py                 # normal build (uses cached downloads if present)
  python3 build_data.py --refresh       # re-download source data first
  python3 build_data.py --no-crosscheck # skip the OpenFlights comparison

Optional hand-edited files (in Documents/Airport_Data_V9, or data/ on Linux):
  aliases.csv    alias,IATA;IATA   e.g.  "windy city,ORD;MDW"
  overrides.csv  IATA,Zone         e.g.  "URC,Asia/Shanghai"   (force a time zone)
"""
import argparse
import bisect
import csv
import datetime as dt
import os
import random
import re
import shutil
import ssl
import struct
import subprocess
import sys
import unicodedata
import urllib.request
import zoneinfo
from pathlib import Path

AIRPORTS_URL = "https://raw.githubusercontent.com/davidmegginson/ourairports-data/main/airports.csv"
OPENFLIGHTS_URL = "https://raw.githubusercontent.com/jpatokal/openflights/master/data/airports.dat"

# ---- file layout (keep in sync with the ESP32 sketch) ------------------------------------
W_IATA, W_ICAO, W_CC, W_TZ, W_CITY, W_NAME = 3, 4, 2, 32, 30, 35
REC_LEN = W_IATA + 1 + W_ICAO + 1 + W_CC + 1 + W_TZ + 1 + W_CITY + 1 + W_NAME + 1   # 112 incl. \n
KEY_W = 32
IDX_LEN = KEY_W + 3 + 1                                                             # 36 incl. \n
FORMAT_VERSION = 1

TYPE_RANK = {"large_airport": 0, "medium_airport": 1, "small_airport": 2,
             "seaplane_base": 3, "heliport": 4}

# Always give these airports test cases (the tricky ones from the original argument).
TRICKY = ["ORD", "PHX", "HNL", "YYT", "DEL", "KTM", "LDH", "SYD", "LHR", "NRT", "CMN", "AKL"]

# Hand-made search aliases: key -> IATA codes. Add your own in data/aliases.csv
# (two columns:  alias,IATA;IATA;IATA).
ALIASES = {
    "nyc": ["JFK", "LGA", "EWR"],
    "new york city": ["JFK", "LGA", "EWR"],
    "dc": ["IAD", "DCA", "BWI"],
    "washington dc": ["IAD", "DCA", "BWI"],
    "la": ["LAX"],
    "sf": ["SFO"],
    "san fran": ["SFO"],
    "bay area": ["SFO", "OAK", "SJC"],
    "vegas": ["LAS"],
    "philly": ["PHL"],
}

STOPWORDS = {"international", "intl", "airport", "airfield", "aerodrome", "regional", "municipal",
             "national", "county", "memorial", "field", "civil", "airpark", "aeroport",
             "aeropuerto", "aeroporto", "flughafen"}
SHORTEN = [("International Airport", "Intl"), ("International", "Intl"), ("Regional", "Rgnl"),
           ("Municipal", "Muni"), ("National", "Natl"), (" Airport", ""), (" Aerodrome", "")]
ABBR = [("saint", "st"), ("sainte", "ste"), ("fort", "ft"), ("mount", "mt")]

SPECIAL = str.maketrans({"ø": "o", "Ø": "O", "æ": "ae", "Æ": "AE", "ß": "ss", "ł": "l", "Ł": "L",
                         "đ": "d", "Đ": "D", "þ": "th", "Þ": "Th", "œ": "oe", "Œ": "OE",
                         "ı": "i", "ð": "d", "Ð": "D", "’": "'", "‘": "'"})


DESKTOP = sys.platform in ("win32", "darwin")               # Windows or macOS
APP_DIR_NAME = "Airport_Data_V9"
EPOCH = dt.datetime(1970, 1, 1, tzinfo=dt.timezone.utc)


# ---------------------------------------------------------------- platform helpers
def documents_dir():
    """The user's Documents folder. Windows may move it (for example into OneDrive), so ask Windows."""
    if sys.platform == "win32":
        try:
            import ctypes
            buf = ctypes.create_unicode_buffer(260)
            if ctypes.windll.shell32.SHGetFolderPathW(None, 5, None, 0, buf) == 0 and buf.value:
                return Path(buf.value)
        except Exception:                                   # noqa: BLE001
            pass
    return Path.home() / "Documents"


def ensure_libraries(app_dir):
    """Windows/macOS: install the libraries into a private venv and re-run the script inside it."""
    try:
        import certifi, timezonefinder, tzdata              # noqa: F401, E401
        return
    except ImportError:
        pass
    venv = app_dir / ".venv"
    py = venv / ("Scripts/python.exe" if sys.platform == "win32" else "bin/python")
    if Path(sys.prefix).resolve() == venv.resolve():
        sys.exit(f"Libraries are still missing. Delete {venv} and run again.")
    print(f"Setting up Python libraries in {venv} ...")
    try:
        if not py.exists():
            subprocess.check_call([sys.executable, "-m", "venv", str(venv)])
        subprocess.check_call([str(py), "-m", "pip", "install", "--upgrade",
                               "timezonefinder", "tzdata", "certifi"])
    except (OSError, subprocess.CalledProcessError) as e:
        sys.exit(f"Could not install the libraries ({e}). Check the internet connection and run again.")
    sys.exit(subprocess.call([str(py), str(Path(__file__).resolve())] + sys.argv[1:]))


def ssl_context():
    ctx = ssl.create_default_context()
    try:
        import certifi                                      # python.org Python on macOS needs this
        ctx.load_verify_locations(certifi.where())
    except ImportError:
        pass
    return ctx


# ---------------------------------------------------------------- text helpers
def to_ascii(s):
    s = s.translate(SPECIAL)
    s = unicodedata.normalize("NFKD", s)
    s = "".join(c for c in s if not unicodedata.combining(c))
    s = s.encode("ascii", "replace").decode("ascii")
    return re.sub(r"\s+", " ", s).strip()


def norm_key(s):
    """Search-key normalisation. The ESP32 must apply the SAME rules to what the user types:
    lower-case ASCII, apostrophes removed, any other punctuation becomes a space, spaces collapsed."""
    s = to_ascii(s).lower().replace("'", "")
    s = re.sub(r"[^a-z0-9]+", " ", s)
    return s.strip()


def variants(key):
    out = {key}
    words = key.split()
    for full, ab in ABBR:
        for a, b in ((full, ab), (ab, full)):
            if a in words:
                out.add(" ".join(b if w == a else w for w in words))
    return out


def display_name(name):
    n = to_ascii(name)
    for a, b in SHORTEN:
        n = n.replace(a, b)
    return re.sub(r"\s+", " ", n).strip()


def fixed(s, width):
    return to_ascii(s)[:width].ljust(width)


# ---------------------------------------------------------------- downloads
def fetch(url, dest, refresh):
    if dest.exists() and not refresh:
        return True
    try:
        print(f"Downloading {url}")
        req = urllib.request.Request(url, headers={"User-Agent": "airport-clock-build/1.0"})
        with urllib.request.urlopen(req, timeout=60, context=ssl_context()) as r:
            data = r.read()
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
        return True
    except Exception as e:                                   # noqa: BLE001
        print(f"  download failed: {e}")
        return dest.exists()


# ---------------------------------------------------------------- TZif reader
def parse_tzif(data):
    """Minimal TZif (RFC 8536) reader: version 2+ data block + footer. Mirrors the ESP32 code."""
    if data[:4] != b"TZif":
        raise ValueError("not a TZif file")
    ver = data[4:5]

    def counts(off):
        return struct.unpack(">6l", data[off + 20:off + 44])

    isut, isstd, leap, timecnt, typecnt, charcnt = counts(0)
    if ver == b"\0":
        off, tsize = 44, 4
    else:
        skip = 44 + timecnt * 4 + timecnt + typecnt * 6 + charcnt + leap * 8 + isstd + isut
        isut, isstd, leap, timecnt, typecnt, charcnt = counts(skip)
        off, tsize = skip + 44, 8
    fmt = ">%d%s" % (timecnt, "q" if tsize == 8 else "l")
    times = list(struct.unpack(fmt, data[off:off + timecnt * tsize]))
    off += timecnt * tsize
    idx = list(data[off:off + timecnt])
    off += timecnt
    raw_types = []
    for _ in range(typecnt):
        raw_types.append(struct.unpack(">lBB", data[off:off + 6]))
        off += 6
    chars = data[off:off + charcnt]
    off += charcnt
    off += leap * (tsize + 4) + isstd + isut
    footer = data[off:].decode("ascii", "replace").strip("\n") if tsize == 8 else ""
    types = []
    for utoff, isdst, ai in raw_types:
        types.append((utoff, isdst, chars[ai:chars.index(b"\0", ai)].decode()))
    return {"times": times, "idx": idx, "types": types, "footer": footer}


def tz_lookup(z, t):
    i = bisect.bisect_right(z["times"], t) - 1
    ti = 0 if i < 0 else z["idx"][i]
    return z["types"][ti]


def last_year(z):
    if not z["times"]:
        return None
    return (EPOCH + dt.timedelta(seconds=z["times"][-1])).year    # Windows-safe before 1970


def expand_slim(data, name, end_year=2038):
    """The clock reads only the stored DST changes, not the rule at the end of a TZif file.
    "Slim" files (the tzdata package used on Windows/macOS) stop early, so write the missing
    changes through 2037 into the file. Files that already have them are returned unchanged."""
    z = parse_tzif(data)
    foot = z["footer"]
    if ",M" not in foot and ",J" not in foot:
        return data
    if (last_year(z) or 0) >= end_year - 1:
        return data
    zone = zoneinfo.ZoneInfo(name)

    def state(t):
        d = (EPOCH + dt.timedelta(seconds=t)).astimezone(zone)
        return (int(d.utcoffset().total_seconds()), int(bool(d.dst())), d.tzname())

    times, idx, types = list(z["times"]), list(z["idx"]), list(z["types"])
    t = times[-1] if times else int((dt.datetime(2000, 1, 1, tzinfo=dt.timezone.utc) - EPOCH).total_seconds())
    end = int((dt.datetime(end_year, 1, 1, tzinfo=dt.timezone.utc) - EPOCH).total_seconds())
    prev = state(t)
    while t < end:
        nxt = t + 86400
        cur = state(nxt)
        if cur != prev:
            lo, hi = t, nxt                                  # find the exact second of the change
            while hi - lo > 1:
                mid = (lo + hi) // 2
                lo, hi = (mid, hi) if state(mid) == prev else (lo, mid)
            cur = state(hi)
            if cur not in types:
                types.append(cur)
            times.append(hi)
            idx.append(types.index(cur))
            prev, t = cur, hi
        else:
            t = nxt

    chars, where = b"", {}
    for _, _, abbr in types:
        if abbr not in where:
            where[abbr] = len(chars)
            chars += abbr.encode("ascii") + b"\0"

    def header(timecnt, typecnt, charcnt):
        return b"TZif2" + bytes(15) + struct.pack(">6l", 0, 0, 0, timecnt, typecnt, charcnt)

    v1 = header(0, 1, 4) + struct.pack(">lBB", 0, 0, 0) + b"UTC\0"
    body = struct.pack(">%dq" % len(times), *times) + bytes(idx)
    body += b"".join(struct.pack(">lBB", off, dst, where[ab]) for off, dst, ab in types) + chars
    return v1 + header(len(times), len(types), len(chars)) + body + b"\n" + foot.encode("ascii") + b"\n"


# ---------------------------------------------------------------- tz resolution
def load_zone_tab(zdir):
    out = {}
    p = Path(zdir) / "zone.tab"
    if p.exists():
        for line in p.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("#") or not line.strip():
                continue
            parts = line.split("\t")
            if len(parts) >= 3:
                out.setdefault(parts[0], []).append(parts[2])
    return out


def zone_ok(zdir, name):
    return bool(name) and (Path(zdir) / name).is_file()


def tzdata_version(zdir):
    p = Path(zdir) / "tzdata.zi"
    try:
        first = p.read_text(encoding="utf-8").splitlines()[0]
        m = re.search(r"version\s+(\S+)", first)
        if m:
            return m.group(1)
    except Exception:                                       # noqa: BLE001
        pass
    if DESKTOP:
        try:
            import tzdata
            if Path(zdir) == Path(tzdata.__file__).parent / "zoneinfo":
                return tzdata.IANA_VERSION
        except ImportError:
            pass
    return "unknown"


# ---------------------------------------------------------------- main build
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    if DESKTOP:
        base = documents_dir() / APP_DIR_NAME
        build = base
    else:
        base = Path(__file__).resolve().parent.parent / "data"
        build = base / "build"
    ap.add_argument("--src-dir", default=str(base / "source"))
    ap.add_argument("--out-dir", default=str(build / "sdcard"))
    ap.add_argument("--zoneinfo", default=None, help="tz database folder")
    ap.add_argument("--aliases", default=str(base / "aliases.csv"))
    ap.add_argument("--overrides", default=str(base / "overrides.csv"),
                    help="optional CSV: IATA,IANA-zone  (force an airport's time zone)")
    ap.add_argument("--refresh", action="store_true", help="re-download source data")
    ap.add_argument("--no-crosscheck", action="store_true")
    args = ap.parse_args()

    if DESKTOP:
        base.mkdir(parents=True, exist_ok=True)
        ensure_libraries(base)
    zdir = args.zoneinfo
    if not zdir:
        if DESKTOP:                                          # same files on Windows and macOS
            import tzdata
            zdir = str(Path(tzdata.__file__).parent / "zoneinfo")
        else:
            zdir = "/usr/share/zoneinfo"
    if not Path(zdir, "America", "Chicago").is_file():
        sys.exit(f"No tz database at {zdir}. Install tzdata or pass --zoneinfo PATH.")
    zoneinfo.reset_tzpath([zdir])                           # make zoneinfo read the SAME files we copy

    src = Path(args.src_dir)
    out = Path(args.out_dir) / "ac"
    report = []

    def log(msg=""):
        print(msg)
        report.append(msg)

    # ---- 1. source data
    apt_csv = src / "airports.csv"
    if not fetch(AIRPORTS_URL, apt_csv, args.refresh):
        sys.exit(f"Could not get {AIRPORTS_URL}\nDownload it by hand and save it as {apt_csv}")

    try:
        from timezonefinder import TimezoneFinder
    except ImportError:
        sys.exit("timezonefinder is not installed.  Run:  pip install timezonefinder")
    tf = TimezoneFinder()
    zone_tab = load_zone_tab(zdir)

    # ---- 2. read + filter airports
    airports = {}                                           # iata -> dict
    dup_iata, skipped_tz = [], []
    etc_fix = 0
    with open(apt_csv, encoding="utf-8", newline="") as f:
        for r in csv.DictReader(f):
            iata = (r["iata_code"] or "").strip().upper()
            if not re.fullmatch(r"[A-Z0-9]{3}", iata) or r["type"] == "closed":
                continue
            try:
                lat, lon = float(r["latitude_deg"]), float(r["longitude_deg"])
            except ValueError:
                continue
            cc = (r["iso_country"] or "").upper()
            icao = (r["icao_code"] or "").strip().upper()
            if not re.fullmatch(r"[A-Z0-9]{4}", icao):
                icao = ""
            tz = tf.timezone_at(lng=lon, lat=lat)
            single = zone_tab.get(cc, [])
            if (not tz or tz.startswith("Etc/")) and len(single) == 1:
                if tz != single[0]:
                    etc_fix += 1
                tz = single[0]
            if not zone_ok(zdir, tz):
                skipped_tz.append((iata, r["name"], tz))
                continue
            rec = {
                "iata": iata, "icao": icao, "cc": cc, "tz": tz,
                "city": r["municipality"] or r["name"], "name": display_name(r["name"]),
                "type": r["type"], "sched": r["scheduled_service"] == "yes", "lat": lat, "lon": lon,
            }
            old = airports.get(iata)
            if old:
                dup_iata.append(iata)
                rank = lambda a: (TYPE_RANK.get(a["type"], 9), not a["sched"])   # noqa: E731
                if rank(rec) >= rank(old):
                    continue
            airports[iata] = rec

    n_over = 0
    if Path(args.overrides).is_file():
        with open(args.overrides, encoding="utf-8-sig", newline="") as f:
            for row in csv.reader(f):
                if len(row) >= 2 and row[0].strip() and not row[0].startswith("#"):
                    code, zn = row[0].strip().upper(), row[1].strip()
                    if code in airports and zone_ok(zdir, zn):
                        airports[code]["tz"] = zn
                        n_over += 1
                    else:
                        print(f"  override ignored: {row}")
    iata_list = sorted(airports)
    log(f"Time zone overrides applied: {n_over}")
    log(f"Airports with an IATA code, not closed: {len(iata_list)}")
    log(f"  with an ICAO code: {sum(1 for a in airports.values() if a['icao'])}")
    log(f"  duplicate IATA codes resolved: {len(set(dup_iata))}")
    log(f"  time zone replaced by the country's only zone (was empty/Etc): {etc_fix}")
    log(f"  skipped (no usable time zone): {len(skipped_tz)}")
    for s in skipped_tz[:20]:
        log(f"    {s}")

    # ---- 3. write the data files
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)

    def rec_line(a):
        line = (f"{a['iata']} {a['icao']:<4} {fixed(a['cc'], W_CC)} {fixed(a['tz'], W_TZ)} "
                f"{fixed(a['city'], W_CITY)} {fixed(a['name'], W_NAME)}\n")
        assert len(line.encode("ascii")) == REC_LEN, (a, len(line))
        return line

    longest_tz = max(len(a["tz"]) for a in airports.values())
    assert longest_tz <= W_TZ, f"time zone name longer than {W_TZ}: raise W_TZ"

    with open(out / "iata.dat", "w", encoding="ascii", newline="\n") as f:
        for k in iata_list:
            f.write(rec_line(airports[k]))
    by_icao = sorted((a for a in airports.values() if a["icao"]), key=lambda a: a["icao"])
    with open(out / "icao.dat", "w", encoding="ascii", newline="\n") as f:
        for a in by_icao:
            f.write(rec_line(a))

    # names index
    entries = set()

    def add_key(text, iata):
        k = norm_key(text)
        if not k:
            return
        for v in variants(k):
            entries.add((v[:KEY_W], iata))

    for a in airports.values():
        add_key(a["city"], a["iata"])
        add_key(a["name"], a["iata"])
        add_key(a["name"].replace("Intl", "international"), a["iata"])
        words = [w for w in norm_key(a["name"]).split() if w not in STOPWORDS and w != "intl"]
        if words:
            add_key(" ".join(words), a["iata"])
    alias_map = dict(ALIASES)
    if Path(args.aliases).is_file():
        with open(args.aliases, encoding="utf-8-sig", newline="") as f:
            for row in csv.reader(f):
                if len(row) >= 2 and row[0] and not row[0].startswith("#"):
                    alias_map[row[0]] = [c.strip().upper() for c in row[1].split(";") if c.strip()]
    for key, codes in alias_map.items():
        for c in codes:
            if c in airports:
                add_key(key, c)
    with open(out / "names.idx", "w", encoding="ascii", newline="\n") as f:
        for key, iata in sorted(entries):
            line = f"{key:<{KEY_W}}{iata}\n"
            assert len(line) == IDX_LEN
            f.write(line)
    log(f"Name index entries: {len(entries)}")

    # ---- 4. time zone files + verification
    zones_used = sorted({a["tz"] for a in airports.values()})
    zdata = {}
    warnings = []
    for name in zones_used:
        data = expand_slim(Path(zdir, name).read_bytes(), name)
        z = parse_tzif(data)
        zdata[name] = z
        dest = out / "zones" / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
        ly = last_year(z)
        if ",M" in z["footer"] or ",J" in z["footer"]:
            if ly is None or ly < 2036:
                warnings.append(f"{name}: DST rules but table ends {ly} (slim file?) - needs footer rule")
    log(f"Time zone files copied: {len(zones_used)}  (tzdata {tzdata_version(zdir)})")
    for w in warnings[:20]:
        log("  WARNING " + w)

    def expected(name, t):
        d = dt.datetime.fromtimestamp(t, dt.timezone.utc).astimezone(zoneinfo.ZoneInfo(name))
        return d, int(d.utcoffset().total_seconds())

    rng = random.Random(1)
    lo, hi = int(dt.datetime(2000, 1, 1, tzinfo=dt.timezone.utc).timestamp()), \
        int(dt.datetime(2036, 12, 31, tzinfo=dt.timezone.utc).timestamp())
    bad, checked = [], 0
    for name in zones_used:
        for t in [rng.randint(lo, hi) for _ in range(150)]:
            _, exp_off = expected(name, t)
            got = tz_lookup(zdata[name], t)[0]
            checked += 1
            if got != exp_off:
                bad.append((name, t, got, exp_off))
    log(f"Reader check: {checked} random moments (2000-2036), mismatches: {len(bad)}")
    for b in bad[:10]:
        log(f"    {b}")

    # ---- 5. test cases for the ESP32
    rep = {}
    for a in airports.values():
        key = (TYPE_RANK.get(a["type"], 9), not a["sched"], a["iata"])
        if a["tz"] not in rep or key < rep[a["tz"]][0]:
            rep[a["tz"]] = (key, a["iata"])
    test_airports = {v[1] for v in rep.values()} | {c for c in TRICKY if c in airports}
    fixed_times = [dt.datetime(2026, 12, 18, 12, tzinfo=dt.timezone.utc),
                   dt.datetime(2027, 1, 15, 12, tzinfo=dt.timezone.utc),
                   dt.datetime(2027, 7, 15, 12, tzinfo=dt.timezone.utc)]
    y27a = int(dt.datetime(2027, 1, 1, tzinfo=dt.timezone.utc).timestamp())
    y27b = int(dt.datetime(2028, 1, 1, tzinfo=dt.timezone.utc).timestamp())
    n_cases, mism = 0, 0
    with open(out / "testcases.csv", "w", encoding="ascii", newline="\n") as f:
        f.write("iata,zone,utc_epoch,local,offset_sec,abbr\n")
        for iata in sorted(test_airports):
            name = airports[iata]["tz"]
            z = zdata[name]
            ts = [int(x.timestamp()) for x in fixed_times]
            for t in z["times"]:
                if y27a <= t < y27b:
                    ts += [t - 1, t]
            for t in sorted(set(ts)):
                d, off = expected(name, t)
                if tz_lookup(z, t)[0] != off:
                    mism += 1
                f.write(f"{iata},{name},{t},{d:%Y-%m-%d %H:%M:%S},{off},{d.tzname()}\n")
                n_cases += 1
    log(f"Test cases written: {n_cases} for {len(test_airports)} airports; reader mismatches: {mism}")

    # ---- 6. optional cross-check against OpenFlights
    if not args.no_crosscheck:
        of = src / "openflights_airports.dat"
        if fetch(OPENFLIGHTS_URL, of, args.refresh):
            probes = [int(dt.datetime(2027, 1, 15, 12, tzinfo=dt.timezone.utc).timestamp()),
                      int(dt.datetime(2027, 7, 15, 12, tzinfo=dt.timezone.utc).timestamp())]
            compared, differ = 0, []
            with open(of, encoding="utf-8", newline="") as f:
                for row in csv.reader(f):
                    if len(row) < 12:
                        continue
                    iata, tzn = row[4], row[11]
                    if iata in airports and tzn and tzn != "\\N" and zone_ok(zdir, tzn):
                        compared += 1
                        mine = airports[iata]["tz"]
                        if any(expected(mine, t)[1] != expected(tzn, t)[1] for t in probes):
                            differ.append((iata, mine, tzn))
            log(f"OpenFlights cross-check: {compared} airports compared, {len(differ)} differ in UTC offset "
                f"(Jan or Jul 2027).")
            log("  OpenFlights is an older data set, so differences are not necessarily errors. First 25:")
            for d in differ[:200]:
                log(f"    {d[0]}: ours {d[1]}  OpenFlights {d[2]}")
        else:
            log("OpenFlights cross-check skipped (download failed).")

    # ---- 7. meta + report
    now = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%d %H:%M:%SZ")
    meta = [
        f"format_version={FORMAT_VERSION}",
        f"built_utc={now}",
        f"tzdata={tzdata_version(zdir)}",
        f"airports={len(iata_list)}",
        f"icao_records={len(by_icao)}",
        f"name_entries={len(entries)}",
        f"zones={len(zones_used)}",
        f"rec_len={REC_LEN}",
        f"idx_len={IDX_LEN}",
        f"key_width={KEY_W}",
        "# iata.dat / icao.dat record: IATA(3) sp ICAO(4) sp CC(2) sp TZ(32) sp CITY(30) sp NAME(35) \\n",
        "# names.idx record: KEY(32, lower-case a-z0-9 and spaces, space padded) IATA(3) \\n",
        "# key rules: ASCII, lower-case, apostrophes removed, other punctuation -> space, spaces collapsed",
        "# zones/<IANA name>: TZif v2 files from the tz database, with DST changes stored through 2037",
    ]
    (out / "meta.txt").write_bytes(("\n".join(meta) + "\n").encode("ascii"))   # LF on Windows too

    total = sum(p.stat().st_size for p in out.rglob("*") if p.is_file())
    log(f"Output folder: {out}  ({total/1024/1024:.1f} MB)")
    ok = (not bad) and mism == 0
    log("RESULT: " + ("all checks passed" if ok else "CHECKS FAILED - see above"))
    (out / "BUILD_REPORT.txt").write_text("\n".join(report) + "\n", encoding="utf-8")
    print(f"\nCopy the whole 'ac' folder to the root of the SD card.")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="replace")             # odd airport names on Windows consoles
    main()
