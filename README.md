# Airport Clock

A standalone desk clock that looks up an airport (IATA or ICAO code) or a city name and shows
the **local time and UTC side by side**, with correct time zone offsets and daylight saving time
(DST). It runs without a network connection.

> Status: early development. The data builder is done and tested on a PC/Pi. The ESP32 firmware
> is next.

## Why this exists

A claim was made that a lookup from airport code to local time, with DST, "can't be done." It can.
The hard part, offsets and DST rules for every region, is solved by the IANA time zone database
(tzdata), which Linux, Android, iOS and Java already use. This project maps each airport to its
IANA zone and reads the real tz rules.

## Architecture

| Part | Role |
|------|------|
| Raspberry Pi (or any Linux/Mac) | **Build workstation.** Downloads airport data, resolves time zones, writes the SD-card data set, and verifies it. |
| ESP32 (ESP-WROOM-32) | **The clock.** Reads the data set from the SD card; no internet needed. |
| 4" ST7796S SPI touch TFT (480x320, XPT2046 touch) | On-screen keypad plus big local and UTC times |
| DS3231 RTC module | Keeps UTC through power cycles |
| microSD card | Airport index and time zone files |

The ESP32 starts its own Wi-Fi access point on demand so a phone can use the same lookup page and
send the phone's clock to set the time. It can optionally join a real network, using the same
portal approach as the companion WWV talking clock. Wi-Fi names and passwords are entered through the
web page and stored on the device; none are kept in the source code.

*(ESP32 firmware not written yet.)*

## Search behavior (planned)

One text box, two buttons:

- **Search by code:** exact match; 3 letters = IATA (`ORD`), 4 letters = ICAO (`KORD`).
- **Search by name:** prefix match on city, airport name or alias; shows a list when there are several
  matches (`chic` gives Chicago O'Hare and Midway).

## Building the data set

Requires Python 3.9+ and the tz database (`/usr/share/zoneinfo`). On the Pi, `setup-airport-clock.sh`
installs everything.

```bash
cd ~/airport-clock
source venv/bin/activate
python scripts/build_data.py            # normal build
python scripts/build_data.py --refresh  # re-download source data first
```

Output goes to `data/build/sdcard/ac/`. Copy the whole `ac` folder to the root of the SD card, for
example from your Mac:

```bash
scp -r user@airportclock.local:~/airport-clock/data/build/sdcard/ac ~/Desktop/
```

The script ends with checks: a minimal TZif reader (the algorithm the ESP32 will use) is compared
with Python's `zoneinfo` at about 58,000 random moments plus every 2027 DST change, and the zones are
compared with OpenFlights as an informational cross-check. Details are in `ac/BUILD_REPORT.txt`.

### Hand-edited inputs (optional, in `data/`)

- `aliases.csv`: `alias,IATA;IATA` e.g. `windy city,ORD;MDW`
- `overrides.csv`: `IATA,Zone` e.g. `YYT,America/St_Johns` to force a time zone for one airport.

Built-in remap: the tz database lists Asia/Urumqi (UTC+6) for Xinjiang, but China officially uses one time
(Beijing time, UTC+8) and flight schedules there follow it. The builder maps Asia/Urumqi to Asia/Shanghai
by default (30 airports). Use `--no-zone-remap` to keep the database's zone.

Alternate names: the name index also includes OurAirports' `keywords` column, so historical and local
names work (`peking`, `bombay`, `saigon`, `calcutta`, `leningrad`, `koln`).

### SD card data format (version 1)

| File | Contents |
|------|----------|
| `iata.dat` | 112-byte text records sorted by IATA: `IATA(3) ICAO(4) CC(2) TZ(32) CITY(30) NAME(35)`, space-separated, ending in `\n` |
| `icao.dat` | Same records sorted by ICAO (airports that have one) |
| `names.idx` | 36-byte records: `KEY(32) IATA(3)\n`, sorted. Keys are lower-case ASCII; apostrophes removed, other punctuation becomes a space |
| `zones/<IANA name>` | Standard TZif v2 files copied from the OS tz database |
| `meta.txt` | Format version, counts, tzdata version, build date |
| `testcases.csv` | Expected local times (from Python `zoneinfo`) for testing the ESP32 over serial |

Fixed-width sorted records let the ESP32 binary-search the card without loading anything into RAM.

## Keeping the rules current

DST rules change occasionally. With no network the clock uses the rules on its SD card. To update,
run `scripts/update.sh` on the Pi (needs internet), then copy the new `ac` folder to the SD card.
`meta.txt` records the tzdata version so the clock can display how current its rules are.

## Pi setup

`setup-airport-clock.sh` prepares a Raspberry Pi OS (64-bit, desktop) install: full OS update, Python
venv, `timezonefinder`, SQLite and git, chrony, SSH and VNC, and a self-test of tricky zones.

```bash
chmod +x setup-airport-clock.sh
./setup-airport-clock.sh
```

## Project layout

```
airport-clock/
├── README.md
├── setup-airport-clock.sh   # Pi setup
├── requirements.txt
├── data/
│   ├── source/              # downloaded source data (not committed)
│   ├── build/               # generated SD-card data (not committed)
│   ├── aliases.csv          # optional
│   └── overrides.csv        # optional
├── scripts/
│   ├── build_data.py
│   └── update.sh
├── firmware/
│   ├── airport_lookup_serial/   # ESP32 step 1: SD + lookup + time math over serial
│   └── test/test_core.cpp       # PC test of the same core logic against the built data
└── docs/
```

## Roadmap

- [x] Pi setup script
- [x] Data builder with built-in verification
- [x] Core lookup and time zone logic (`ac_core.h`), tested on a PC against the built data
- [ ] ESP32: SD lookups and time zone math on hardware, tested over the serial monitor (`firmware/airport_lookup_serial`)
- [ ] DS3231 RTC support
- [ ] 4" touch UI: keypad, search by code / by name, local + UTC display
- [ ] Phone web page over the ESP32's own access point, including "set time from phone"
- [ ] Optional Wi-Fi join and NTP
- [ ] Case

## Notes for contributors

- Keep Wi-Fi names, passwords and OTA passwords out of the repository. Put any such values in a
  `secrets.h` file listed in `.gitignore`.

## Data sources and attribution

- Airports: [OurAirports](https://ourairports.com/data/) (public domain). It has no time zone column.
- Airport time zones: derived from coordinates with
  [timezonefinder](https://github.com/jannikmi/timezonefinder), which uses
  [timezone-boundary-builder](https://github.com/evansiroky/timezone-boundary-builder) data (ODbL).
  Check current licence terms before redistributing generated data.
- Time zone rules: [IANA Time Zone Database](https://www.iana.org/time-zones)
- Cross-check only: [OpenFlights](https://openflights.org/data.html) (Open Database License). Its data
  is not included in the output.

## License

TBD (MIT is a common choice).
