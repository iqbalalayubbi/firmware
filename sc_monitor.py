#!/usr/bin/env python3
"""
sc_monitor.py — Serial monitor yang hanya menampilkan log [SC] dari Secure Channel.

Usage:
    python sc_monitor.py --port COM11
    python sc_monitor.py --port COM11 --baud 115200
    python sc_monitor.py --port COM11 --all   (tampilkan semua log, [SC] diberi highlight)

Requires: pyserial  →  pip install pyserial
"""

import argparse
import re
import sys

try:
    import serial
except ImportError:
    print("ERROR: pyserial tidak ditemukan. Install dengan: pip install pyserial")
    sys.exit(1)

# ============================================================
# ANSI color codes
# ============================================================
ANSI_ESCAPE   = re.compile(r'\x1b\[[0-9;]*m')
COLOR_GREEN   = "\033[92m"
COLOR_YELLOW  = "\033[93m"
COLOR_RED     = "\033[91m"
COLOR_CYAN    = "\033[96m"
COLOR_RESET   = "\033[0m"
COLOR_BOLD    = "\033[1m"

# ============================================================
# Kategori log [SC] untuk pewarnaan berbeda
# ============================================================
SC_PATTERNS = [
    (re.compile(r'\[SC\].*HMAC FAILED'),       COLOR_RED,    "❌ HMAC GAGAL"),
    (re.compile(r'\[SC\]\s+received HMAC'),    COLOR_RED,    "   ↳ diterima"),
    (re.compile(r'\[SC\]\s+computed HMAC'),    COLOR_RED,    "   ↳ dihitung"),
    (re.compile(r'\[SC\].*REPLAY ATTACK'),     COLOR_RED,    "🔁 REPLAY ATTACK"),
    (re.compile(r'\[SC\].*FC REJECTED'),       COLOR_YELLOW, "⚠️  FC DITOLAK"),
    (re.compile(r'\[SC\].*RX OK'),             COLOR_GREEN,  "✅ RX OK"),
    (re.compile(r'\[SC\].*TX:'),               COLOR_CYAN,   "📤 TX"),
    (re.compile(r'\[SC\].*Bootstrap'),         COLOR_CYAN,   "🆕 BOOTSTRAP"),
    (re.compile(r'\[SC\].*NVS'),               COLOR_YELLOW, "💾 NVS"),
    (re.compile(r'\[SC\]'),                    COLOR_RESET,  "ℹ️  SC"),
]


def classify_and_colorize(line: str) -> tuple[bool, str]:
    """
    Returns (is_sc, formatted_line).
    is_sc = True jika baris mengandung [SC]
    """
    clean = ANSI_ESCAPE.sub('', line)

    if '[SC]' not in clean:
        return False, line

    for pattern, color, label in SC_PATTERNS:
        if pattern.search(clean):
            clean_stripped = clean.strip()
            return True, f"{color}{COLOR_BOLD}{label}{COLOR_RESET} {color}{clean_stripped}{COLOR_RESET}"

    return True, line


def run_monitor(port: str, baud: int, show_all: bool):
    print(f"\n{COLOR_CYAN}{COLOR_BOLD}=== SC Monitor ==={COLOR_RESET}")
    print(f"Port : {port} | Baud : {baud}")
    if show_all:
        print(f"Mode : Semua log (baris [SC] di-highlight)\n")
    else:
        print(f"Mode : Hanya baris [SC] yang ditampilkan\n")

    print(f"{'─'*60}")
    print(f"  {COLOR_GREEN}✅ RX OK{COLOR_RESET}         → paket diterima & HMAC valid")
    print(f"  {COLOR_CYAN}📤 TX{COLOR_RESET}            → paket dikirim + nilai FC & HMAC")
    print(f"  {COLOR_CYAN}🆕 BOOTSTRAP{COLOR_RESET}     → node baru pertama kali terdeteksi")
    print(f"  {COLOR_RED}❌ HMAC GAGAL{COLOR_RESET}    → paket di-drop (DECODE_FATAL)")
    print(f"  {COLOR_RED}🔁 REPLAY ATTACK{COLOR_RESET} → FC ditolak (serangan replay)")
    print(f"  {COLOR_YELLOW}⚠️  FC DITOLAK{COLOR_RESET}   → frame counter di luar window")
    print(f"  {COLOR_YELLOW}💾 NVS{COLOR_RESET}           → simpan/muat FC dari flash")
    print(f"{'─'*60}\n")

    try:
        ser = serial.Serial(port, baud, timeout=1)
        print(f"Terhubung ke {port}. Tekan Ctrl+C untuk keluar.\n")
    except serial.SerialException as e:
        print(f"{COLOR_RED}ERROR: Tidak bisa membuka {port}: {e}{COLOR_RESET}")
        sys.exit(1)

    try:
        while True:
            try:
                raw = ser.readline()
                if not raw:
                    continue
                line = raw.decode('utf-8', errors='replace')
                is_sc, formatted = classify_and_colorize(line)

                if show_all:
                    if is_sc:
                        print(formatted, flush=True)
                    else:
                        print(ANSI_ESCAPE.sub('', line).rstrip(), flush=True)
                else:
                    if is_sc:
                        print(formatted, flush=True)

            except UnicodeDecodeError:
                continue

    except KeyboardInterrupt:
        print(f"\n{COLOR_YELLOW}Monitor dihentikan.{COLOR_RESET}")
    finally:
        ser.close()


def main():
    parser = argparse.ArgumentParser(
        description="Serial monitor — hanya tampilkan log [SC] Secure Channel"
    )
    parser.add_argument(
        "--port", "-p",
        required=True,
        help="Serial port, contoh: COM11 atau /dev/ttyUSB0"
    )
    parser.add_argument(
        "--baud", "-b",
        type=int,
        default=115200,
        help="Baud rate (default: 115200)"
    )
    parser.add_argument(
        "--all", "-a",
        action="store_true",
        dest="show_all",
        help="Tampilkan semua log, tapi baris [SC] diberi highlight"
    )
    args = parser.parse_args()
    run_monitor(args.port, args.baud, args.show_all)


if __name__ == "__main__":
    main()
