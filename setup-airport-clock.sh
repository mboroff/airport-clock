#!/usr/bin/env bash
# =============================================================================
# setup-airport-clock.sh
# Prepares a Raspberry Pi (4 or 5, Raspberry Pi OS 64-bit with desktop) for the
# Airport / City Local Time + UTC lookup project.
#
# What it does:
#   1. Full system update (apt update + full-upgrade + cleanup)
#   2. Installs: Python 3 + venv + Tkinter, SQLite, git, chrony (NTP), tzdata,
#      Bluetooth tools, fonts, and handy utilities
#   3. Enables SSH and VNC (so you can work remotely / simulate the screen)
#   4. Sets the system clock timezone to UTC
#   5. Creates the project folder + Python virtual environment (Flask, tzdata)
#   6. Creates an update helper for the occasional "go online and resync" step
#   7. Runs a self-test of tricky time zones (Phoenix, Kathmandu, etc.)
#
# Usage:
#   chmod +x setup-airport-clock.sh
#   ./setup-airport-clock.sh                 # normal install
#   ./setup-airport-clock.sh --ds3231        # also configure a DS3231 I2C RTC (Pi 4)
#   ./setup-airport-clock.sh --pi5-rtc-charge  # enable trickle charge for a
#                                              # RECHARGEABLE battery on Pi 5 RTC
#
# Run as your normal user (NOT root). It will use sudo when needed.
# =============================================================================

set -euo pipefail

PROJECT_NAME="airport-clock"
PROJECT_DIR="$HOME/$PROJECT_NAME"
LOG_FILE="$HOME/${PROJECT_NAME}-setup.log"
DO_DS3231=0
DO_PI5_RTC_CHARGE=0

# ---- parse options ----------------------------------------------------------
for arg in "$@"; do
  case "$arg" in
    --ds3231)           DO_DS3231=1 ;;
    --pi5-rtc-charge)   DO_PI5_RTC_CHARGE=1 ;;
    -h|--help)
      sed -n '2,25p' "$0"; exit 0 ;;
    *) echo "Unknown option: $arg"; exit 1 ;;
  esac
done

# ---- sanity checks ----------------------------------------------------------
if [[ $EUID -eq 0 ]]; then
  echo "Please run as your normal user, not root (the script uses sudo)."
  exit 1
fi

# Log everything to screen and file
exec > >(tee -a "$LOG_FILE") 2>&1

say() { echo; echo "==> $*"; }

MODEL="unknown"
[[ -r /proc/device-tree/model ]] && MODEL="$(tr -d '\0' < /proc/device-tree/model)"
say "Starting setup on: $MODEL"
echo "Log file: $LOG_FILE"

# Bookworm and later keep boot files in /boot/firmware
BOOT_CONFIG="/boot/firmware/config.txt"
[[ -f "$BOOT_CONFIG" ]] || BOOT_CONFIG="/boot/config.txt"

sudo -v   # prompt for sudo password once up front

# ---- 1. full system update --------------------------------------------------
say "Updating package lists and performing a FULL upgrade"
sudo apt-get update
sudo DEBIAN_FRONTEND=noninteractive apt-get -y full-upgrade
sudo apt-get -y autoremove
sudo apt-get -y autoclean

# ---- 2. install packages ----------------------------------------------------
say "Installing required packages"
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y \
  git \
  sqlite3 \
  python3 python3-venv python3-pip python3-tk \
  tzdata \
  chrony \
  bluez bluez-tools \
  fonts-dejavu fonts-liberation \
  curl wget unzip jq \
  i2c-tools \
  vim htop

# Note: Apache is intentionally NOT installed. Flask (in the venv) is enough for
# the optional phone/web interface and keeps the attack surface small.

# ---- 3. enable SSH + VNC ----------------------------------------------------
say "Enabling SSH and VNC"
if command -v raspi-config >/dev/null 2>&1; then
  sudo raspi-config nonint do_ssh 0   || echo "  (could not enable SSH via raspi-config)"
  sudo raspi-config nonint do_vnc 0   || echo "  (could not enable VNC via raspi-config)"
  # Don't let the screen blank on a desk clock (may be a no-op on Wayland)
  sudo raspi-config nonint do_blanking 1 || true
else
  echo "  raspi-config not found; enable SSH/VNC manually."
fi

# ---- 4. clock / timezone ----------------------------------------------------
say "Setting system timezone to UTC and enabling chrony (NTP)"
sudo timedatectl set-timezone Etc/UTC
sudo systemctl enable --now chrony || sudo systemctl enable --now chronyd || true
# The app will use each airport's IANA zone (via Python zoneinfo), so the
# system zone being UTC does not affect the local-time lookups.

# ---- optional: external RTC (Pi has no battery-backed clock before Pi 5) ----
if [[ $DO_DS3231 -eq 1 ]]; then
  say "Configuring DS3231 I2C real-time clock"
  sudo raspi-config nonint do_i2c 0 || true
  if ! grep -q "dtoverlay=i2c-rtc,ds3231" "$BOOT_CONFIG"; then
    echo "dtoverlay=i2c-rtc,ds3231" | sudo tee -a "$BOOT_CONFIG" >/dev/null
  fi
  # Remove the fake hardware clock so the real one is used
  sudo apt-get -y remove fake-hwclock || true
  sudo update-rc.d -f fake-hwclock remove || true
  sudo systemctl disable fake-hwclock 2>/dev/null || true
  echo "  DS3231 enabled. REBOOT, then run: sudo hwclock -r"
  echo "  First time only, once NTP has synced:  sudo hwclock -w"
fi

if [[ $DO_PI5_RTC_CHARGE -eq 1 ]]; then
  say "Enabling Pi 5 RTC battery charging (RECHARGEABLE cells only!)"
  if ! grep -q "rtc_bbat_vchg" "$BOOT_CONFIG"; then
    echo "dtparam=rtc_bbat_vchg=3000000" | sudo tee -a "$BOOT_CONFIG" >/dev/null
  fi
fi

# ---- 5. project folder + virtual environment --------------------------------
say "Creating project at $PROJECT_DIR"
mkdir -p "$PROJECT_DIR"/{data,src,scripts,docs}

cat > "$PROJECT_DIR/requirements.txt" <<'EOF'
flask>=3.0          # optional, for local web tests
tzdata              # fallback IANA tz database if system tzdata is missing/old
timezonefinder      # airport lat/lon -> IANA zone (used by scripts/build_data.py)
EOF

if [[ ! -d "$PROJECT_DIR/venv" ]]; then
  # --system-site-packages lets the venv see the apt-installed tkinter
  python3 -m venv --system-site-packages "$PROJECT_DIR/venv"
fi
"$PROJECT_DIR/venv/bin/pip" install --upgrade pip
"$PROJECT_DIR/venv/bin/pip" install -r "$PROJECT_DIR/requirements.txt"

# .gitignore
cat > "$PROJECT_DIR/.gitignore" <<'EOF'
venv/
__pycache__/
*.pyc
*.log
# Rebuilt from source data by scripts/build_db.py - decide later whether to commit
# data/airports.db
EOF

# ---- 6. update helper (the only time the Pi needs internet) -----------------
say "Creating update helper: $PROJECT_DIR/scripts/update.sh"
cat > "$PROJECT_DIR/scripts/update.sh" <<'EOF'
#!/usr/bin/env bash
# update.sh - run this ONLY when the Pi is temporarily on a network.
# Refreshes the OS (including the IANA tz database, which carries DST rule
# changes), Python packages, and (later) the airport database.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"

echo "==> OS update (includes tzdata)"
sudo apt-get update
sudo DEBIAN_FRONTEND=noninteractive apt-get -y full-upgrade
sudo apt-get -y autoremove

echo "==> Python packages"
"$HERE/venv/bin/pip" install --upgrade -r "$HERE/requirements.txt"

# Rebuild the SD-card data set (airports + time zone files) from fresh sources
if [[ -f "$HERE/scripts/build_data.py" ]]; then
  echo "==> Rebuilding airport data"
  "$HERE/venv/bin/python" "$HERE/scripts/build_data.py" --refresh
fi

echo "==> Clock sync status"
chronyc tracking || true
echo "Done. Installed tzdata: $(dpkg-query -W -f='${Version}' tzdata)"
EOF
chmod +x "$PROJECT_DIR/scripts/update.sh"

# ---- git init ---------------------------------------------------------------
if [[ ! -d "$PROJECT_DIR/.git" ]]; then
  say "Initializing git repository"
  git -C "$PROJECT_DIR" init -b main >/dev/null
  echo "  Set your identity (once):"
  echo "    git config --global user.name  \"Your Name\""
  echo "    git config --global user.email \"you@example.com\""
fi

# ---- 7. self-test: can the Pi handle the tricky zones? ----------------------
say "Self-test: tricky time zones (using the tz database)"
"$PROJECT_DIR/venv/bin/python" - <<'PYEOF'
from datetime import datetime, timezone
from zoneinfo import ZoneInfo

tests = [
    ("Chicago (ORD)",        "America/Chicago"),
    ("Phoenix (PHX) no DST", "America/Phoenix"),
    ("Honolulu (HNL)",       "Pacific/Honolulu"),
    ("St. John's (YYT)",     "America/St_Johns"),      # UTC-3:30 / -2:30
    ("Delhi (DEL)",          "Asia/Kolkata"),          # +5:30
    ("Kathmandu (KTM)",      "Asia/Kathmandu"),        # +5:45
    ("Lord Howe Island",     "Australia/Lord_Howe"),   # 30-minute DST shift
    ("Sydney (SYD)",         "Australia/Sydney"),      # southern-hemisphere DST
    ("Tokyo (NRT)",          "Asia/Tokyo"),
    ("London (LHR)",         "Europe/London"),
]
now = datetime.now(timezone.utc)
print(f"UTC now: {now:%Y-%m-%d %H:%MZ}\n")
print(f"{'Location':<24}{'Local time':<22}{'Offset':<9}DST")
for label, zone in tests:
    local = now.astimezone(ZoneInfo(zone))
    off = local.utcoffset()
    mins = int(off.total_seconds() // 60)
    sign = "+" if mins >= 0 else "-"
    offs = f"{sign}{abs(mins)//60:02d}:{abs(mins)%60:02d}"
    dst = "yes" if local.dst() else "no"
    stamp = local.strftime("%Y-%m-%d %H:%M %Z")
    print(f"{label:<24}{stamp:<22}{offs:<9}{dst}")
PYEOF

# ---- done -------------------------------------------------------------------
say "Setup complete"
cat <<EOF

Project folder : $PROJECT_DIR
Virtual env    : $PROJECT_DIR/venv   (activate: source $PROJECT_DIR/venv/bin/activate)
Update helper  : $PROJECT_DIR/scripts/update.sh
Setup log      : $LOG_FILE

Next steps:
  * Reboot:  sudo reboot
  * VNC/SSH address after reboot:  $(hostname).local  (or: hostname -I)
  * Pair your Bluetooth keyboard from the desktop Bluetooth menu, or with:
        bluetoothctl   ->  scan on / pair <MAC> / trust <MAC> / connect <MAC>

EOF
