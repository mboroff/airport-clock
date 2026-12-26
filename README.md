# Airport Clock

A standalone desk clock that looks up an airport (IATA or ICAO code) or a city name and shows
the **local time and UTC side by side**, with correct time zone offsets and daylight saving time
(DST). It runs without a network connection.

> Status: working. The data builder runs on a Pi/Linux PC and is written to also run on Windows 11 and macOS (not yet
> tried on real Windows or Mac hardware), and the ESP32 V9 firmware
> (`airport_clock_tft_V9`) runs on the hardware: touch keypad, DS3231 RTC, phone web page over the
> clock's own Wi-Fi access point, and optional NTP sync through a saved home network.

## Why this exists

A claim was made that a lookup from airport code to local time, with DST, "can't be done." It can.
The hard part, offsets and DST rules for every region, is solved by the IANA time zone database
(tzdata), which Linux, Android, iOS and Java already use. This project maps each airport to its
IANA zone and reads the real tz rules.

## Architecture

| Part | Role |
|------|------|
| Windows 11, macOS or Raspberry Pi/Linux PC | **Build workstation.** Downloads airport data, resolves time zones, writes the SD-card data set, and verifies it. |
| ESP32 (ESP-WROOM-32) | **The clock.** Reads the data set from the SD card; no internet needed. |
| 4" ST7796S SPI touch TFT (480x320, XPT2046 touch) | On-screen keypad plus big local and UTC times |
| DS3231 RTC module | Keeps UTC through power cycles |
| microSD card | Airport index and time zone files |

The ESP32 starts its own Wi-Fi access point on demand so a phone can use the same lookup page,
add or change airports, and send the phone's clock to set the time. It can optionally join a real
network for NTP time sync. Wi-Fi names and passwords are entered through the web page and stored
on the device; none are kept in the source code.

### Wiring

Shared SPI bus: SCK 18, MISO 19, MOSI 23 (TFT, touch and SD card).

| Device | Pins |
|--------|------|
| TFT | CS 5, DC 2, RST 4, backlight 32 |
| Touch (XPT2046) | CS 21 |
| SD card | CS 17 |
| DS3231 RTC (I2C) | SDA 25, SCL 26, 3V3, GND |

## Using the clock

Type on the touch keypad, or tap **PHONE** and use the web page (below).

- **CODE:** exact airport code lookup; 3 letters = IATA (`ORD`), 4 letters = ICAO (`KORD`).
- **NAME:** prefix search on city, airport name or alias (`chic` gives Chicago O'Hare and Midway).
  Accents are folded, so `zurich` finds Zürich and `sao paulo` finds São Paulo. A trailing space
  means whole-word matching: `new ` matches "New" and "New Town" but not "Newark".
- **ENTER** (digit page): tries a 3–4 character entry as a code first, then as a name.
- **ABC/123:** switches the keypad between letters and digits/punctuation.
- Several matches are shown as a tappable list. On the TFT, more than 6 matches page 5 at a time
  with a **MORE** cell; the phone page shows up to 20 at once.

The header shows the airport, city, country and IANA zone. The local panel shows the zone
abbreviation, UTC offset and a DST flag. **TZ!** next to the offset means the current date is past
the end of the zone file's transition table, so DST may be wrong until the SD data is rebuilt with
newer tzdata. The small tag at top right shows where the time came from: `RTC`, `NTP`, `MAN`
(serial), or `PHN` (phone). The last selected airport is remembered across power cycles.

### Time keeping

The DS3231 keeps UTC through power cycles and the ESP32 clock is aligned to its second tick. If
the RTC is missing or unset, set the time from the phone page, from Serial, or by NTP: save a
home Wi-Fi network on the phone page and sync. NTP sync runs in the background — touch, search
and the phone page stay live while it connects — and the SNTP service is stopped afterwards, so
there are no silent re-syncs later. If sync fails, the previous (RTC-derived) time is restored.

### Phone page

Tap **PHONE**. The screen shows the clock's own Wi-Fi network (`AirportClock-XXXX`), its
generated 8-character password, and a QR code to join. Then open `http://192.168.4.1` (it usually
opens by itself through the captive portal). The link closes after 10 idle minutes, or with the
STOP LINK button. Anyone who joins this network has full control of the clock, so treat the
password like a house key.

Three tabs:

- **Clock:** mirrors the TFT — search, pick from matches, see local and UTC time live.
- **Add / Change:** add an airport the data set missed, correct an existing one, or add an alias
  name (for example "windy city" → ORD). Entries are appended to `user.csv` in the `ac` folder on
  the SD card; the base data files are never modified. A later entry for the same IATA replaces
  the earlier one. There is deliberately no delete. Limits: 120 user airports and 120 aliases.
- **Time & Wi-Fi:** set the clock from the phone, scan for and save a home network, sync by NTP,
  and see status (time source, RTC health and temperature, tzdata version, counts).

### No SD card

Without a card (or with a bad one) the clock still boots as a UTC/RTC clock: the phone page,
phone time-setting and NTP sync all work, but airport lookup and saving entries do not. Inserting
a card recovers full data within about 30 seconds without a reboot, and pulling the card while
running is detected within about a minute; the displayed airport keeps its local time from the
cached zone file.

### Serial monitor (115200 baud)

| Command | Effect |
|---------|--------|
| `k` | Reboot into touch calibration |
| `utc` | Print current UTC |
| `phone` | Open the phone-link screen |
| `rtc` | Report RTC presence, validity, time and temperature |
| `rtcset` | Write the system clock into the RTC |
| `rtcsync` | Re-align the system clock to the RTC |
| `ntp` | Start an NTP sync using the saved network |
| `set YYYY-MM-DD HH:MM:SS` | Set UTC manually (real dates only, years 2024–2099) |
| anything else | Treated as a code (3–4 chars) or a name search |

Touch calibration is saved in flash and keyed to the display rotation/touch geometry, so
changing those constants in code forces one recalibration. Holding the screen at boot also
forces calibration.

## Building the firmware

Arduino IDE with the ESP32 board package and the **LovyanGFX** library. Open
`firmware/airport_clock_tft_V9/airport_clock_tft_V9.ino` with its companion headers
(`ac_core.h`, `ac_user.h`, `web_ui.h`) in the same folder, select your ESP32 board, and upload.
The full sketch runs only on the ESP32; it is not PC-runnable. If the Wi-Fi QR code will not
compile with your library versions, set `ENABLE_QR` to 0 at the top of the sketch.

The plain-C++ headers can be tested on a PC:

```bash
g++ -std=c++11 -Wall -Wextra -I. test_user.cpp -o test_user && ./test_user
```

`test_user.cpp` covers user-entry parsing/validation, whole-word and accent-folded matching, and
calendar/offset formatting.

## Building the data set

`scripts/build_data.py` runs on Windows 11, macOS and Raspberry Pi/Linux with Python 3.

### Windows 11 and macOS

Install a current Python 3 from [python.org](https://www.python.org/downloads/), open a terminal in
the `scripts` folder, then run:

```bash
py build_data.py         # Windows
python3 build_data.py    # macOS
```

The first run needs internet: the script installs `timezonefinder`, `tzdata` and `certifi` into its
own virtual environment. Everything goes in `Documents/Airport_Data_V9`:

```
Airport_Data_V9/
├── .venv/           # private Python libraries (created automatically)
├── source/          # downloaded source data
├── sdcard/ac/       # copy this folder to the SD card
├── aliases.csv      # optional, you create it
└── overrides.csv    # optional, you create it
```

### Raspberry Pi / Linux

Uses the system tz database (`/usr/share/zoneinfo`). Recent Raspberry Pi OS (Trixie) does not allow
`pip` to install into the system Python, so use a virtual environment. `setup-airport-clock.sh`
prepares the Pi.

```bash
cd ~/airport-clock
source venv/bin/activate
python scripts/build_data.py
```

Output goes to `data/build/sdcard/ac/`. To fetch it from a Mac:

```bash
scp -r user@airportclock.local:~/airport-clock/data/build/sdcard/ac ~/Desktop/
```

### Options and checks

Add `--refresh` to re-download the source data, or `--no-crosscheck` to skip the OpenFlights
comparison. Copy the whole `ac` folder to the root of the SD card, keeping your `user.csv`.

The clock reads only the DST changes stored in each zone file. Where a file stops early (as in the
`tzdata` package used on Windows and macOS), the script writes in the missing changes through 2037.

The script checks a minimal TZif reader (the algorithm the ESP32 uses) against Python's `zoneinfo`
at about 58,000 random moments, plus test cases around the 2027 DST changes, and compares zones
with OpenFlights for information. Details are in `ac/BUILD_REPORT.txt`.

### Hand-edited inputs (optional)

These go in `Documents/Airport_Data_V9` (Windows/macOS) or `data/` (Pi/Linux).

- `aliases.csv`: `alias,IATA;IATA` e.g. `windy city,ORD;MDW`
- `overrides.csv`: `IATA,Zone` e.g. `YYT,America/St_Johns` to force a time zone for one airport.

### SD card data format (version 1)

| File | Contents |
|------|----------|
| `iata.dat` | 112-byte text records sorted by IATA: `IATA(3) ICAO(4) CC(2) TZ(32) CITY(30) NAME(35)`, space-separated, ending in `\n` |
| `icao.dat` | Same records sorted by ICAO (airports that have one) |
| `names.idx` | 36-byte records: `KEY(32) IATA(3)\n`, sorted. Keys are lower-case ASCII; apostrophes removed, other punctuation becomes a space |
| `zones/<IANA name>` | TZif version 2 files from the tz database, with DST changes through 2037 |
| `meta.txt` | Format version, counts, tzdata version, build date |
| `testcases.csv` | Expected local times (from Python `zoneinfo`) for testing the ESP32 over serial |
| `user.csv` | Created by the clock: airports/aliases added from the phone page (append-only) |

Fixed-width sorted records let the ESP32 binary-search the card without loading anything into RAM.
The data files may also sit directly at the card root instead of in an `ac` folder.

One requirement on the builder: `names.idx` keys must fold accented letters to their ASCII base
(`zurich`, `sao paulo`, `malaga`), matching the firmware's search normalization. If the builder
keeps accented bytes in index keys, ASCII searches for those cities will not match until the data
is rebuilt. User entries added from the phone work either way.

## Keeping the rules current

DST rules change occasionally. With no network the clock uses the rules on its SD card. To update,
rebuild the data and copy the new `ac` folder to the card, keeping your `user.csv`.

- **Pi:** run `scripts/update.sh` (needs internet).
- **Windows/macOS:** delete `Documents/Airport_Data_V9/.venv` (so the newest `tzdata` is installed),
  then run `build_data.py --refresh`.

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
│   └── airport_clock_tft_V9/
│       ├── airport_clock_tft_V9.ino   # ESP32 sketch: TFT UI, RTC, phone page, NTP
│       ├── ac_core.h                  # plain C++11 core: calendar, TZif, search (no Arduino deps)
│       ├── ac_user.h                  # user.csv entries added from the phone
│       ├── web_ui.h                   # phone web page (HTML/CSS/JS in PROGMEM)
│       └── test_user.cpp              # PC test for the headers above
└── docs/
```

## Roadmap

- [x] Pi setup script
- [x] Data builder with built-in verification
- [x] Core lookup and time zone logic (`ac_core.h`), tested on a PC against the built data
- [x] ESP32: SD lookups and time zone math on hardware
- [x] DS3231 RTC support
- [x] 4" touch UI: keypad, search by code / by name, local + UTC display
- [x] Phone web page over the ESP32's own access point, including "set time from phone"
- [x] Optional Wi-Fi join and NTP
- [x] 3D-printed case and stand
- [ ] Optional: backlight dimming / night schedule, phone-link PIN

## 3D-printed parts

Case shell, back plate (with USB-C slot), 30° cradle stand with rear heel, PCB standoffs and stylus.

## Notes for contributors

- Keep Wi-Fi names, passwords and OTA passwords out of the repository. Put any such values in a
  `secrets.h` file listed in `.gitignore`. The clock itself stores the home Wi-Fi password and
  the access-point password in ESP32 flash (Preferences), never in source.

## Data sources and attribution

- Airports: [OurAirports](https://ourairports.com/data/) (public domain). It has no time zone column.
- Airport time zones: derived from coordinates with
  [timezonefinder](https://github.com/jannikmi/timezonefinder), which uses
  [timezone-boundary-builder](https://github.com/evansiroky/timezone-boundary-builder) data (ODbL).
  Check current licence terms before redistributing generated data.
- Time zone rules: [IANA Time Zone Database](https://www.iana.org/time-zones)
- Cross-check only: [OpenFlights](https://openflights.org/data.html) (Open Database License). Its data
  is not included in the output.
