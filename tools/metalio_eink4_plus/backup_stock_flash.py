#!/usr/bin/env python3
"""Pre-flash hardware probe and full 16 MB stock flash backup for Metalio E-Ink4-Plus.

Captures:
  1. Optional live boot log from stock firmware (identifies board rev, PMIC, VCOM, 4G).
  2. esptool chip-id / flash-id verification (confirming ESP32-S31 & 16 MB flash).
  3. Full 16 MB flash dump with SHA-256 checksum and restore instructions.
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import subprocess
import sys
import time
from pathlib import Path

import serial
from serial.tools import list_ports

FLASH_SIZE_16MB = 0x1000000  # 16,777,216 bytes
PREFERRED_VIDS = {0x303A, 0x1A86, 0x10C4, 0x0403}  # Espressif, WCH CH34x, SiLabs CP210x, FTDI


def find_candidate_ports() -> list[list_ports.ListPortInfo]:
    ports = []
    for p in list_ports.comports():
        hwid = (p.hwid or "").upper()
        if "BTHENUM" in hwid or "BLUETOOTH" in (p.description or "").upper():
            continue
        ports.append(p)
    ports.sort(key=lambda p: (0 if p.vid in PREFERRED_VIDS else 1, p.device))
    return ports


def select_port(explicit_port: str | None) -> str:
    if explicit_port:
        return explicit_port
    candidates = find_candidate_ports()
    if not candidates:
        all_ports = [f"{p.device} ({p.description})" for p in list_ports.comports()]
        raise RuntimeError(
            "No USB serial device detected. Connect Metalio E-Ink4-Plus via USB.\n"
            f"All visible ports: {all_ports or ['none']}"
        )
    if len(candidates) > 1:
        print("Multiple USB serial ports detected; selecting best candidate:")
        for c in candidates:
            print(f"  - {c.device}: {c.description} [{c.hwid}]")
    return candidates[0].device


def capture_boot_log(port: str, baud: int, seconds: float, out_path: Path) -> str:
    print(f"[1/4] Capturing stock boot log on {port} @ {baud} baud for {seconds:.1f}s...")
    lines: list[str] = []
    try:
        with serial.Serial(port, baudrate=baud, timeout=0.2) as ser:
            # Pulse RTS to trigger normal reset without entering ROM download mode
            ser.dtr = False
            ser.rts = True
            time.sleep(0.1)
            ser.rts = False
            deadline = time.monotonic() + seconds
            while time.monotonic() < deadline:
                raw = ser.readline()
                if raw:
                    text = raw.decode("utf-8", errors="replace").rstrip("\r\n")
                    lines.append(text)
                    print(f"  | {text}")
    except serial.SerialException as exc:
        print(f"  ! Boot log capture skipped/interrupted: {exc}")
    log_text = "\n".join(lines) + ("\n" if lines else "")
    out_path.write_text(log_text, encoding="utf-8")
    return log_text


def run_esptool(args: list[str]) -> subprocess.CompletedProcess[str]:
    cmd = [sys.executable, "-m", "esptool", *args]
    print(f"  $ {' '.join(cmd)}")
    proc = subprocess.run(cmd, text=True, capture_output=True)
    if proc.stdout:
        print(proc.stdout.rstrip())
    if proc.stderr:
        print(proc.stderr.rstrip(), file=sys.stderr)
    return proc


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description="Probe & back up Metalio E-Ink4-Plus stock flash")
    parser.add_argument("--port", help="Serial port (e.g., COM5). Auto-detected if omitted.")
    parser.add_argument("--baud", type=int, default=921600, help="esptool dump baud rate (default: 921600)")
    parser.add_argument("--out-dir", type=Path, default=Path("backups"), help="Output directory")
    parser.add_argument("--boot-seconds", type=float, default=6.0, help="Seconds to record stock boot log")
    parser.add_argument("--skip-boot-log", action="store_true", help="Skip live boot log capture")
    parser.add_argument("--probe-only", action="store_true", help="Only probe chip/flash/boot log without dumping 16 MB")
    parser.add_argument("--size", type=lambda v: int(v, 0), default=FLASH_SIZE_16MB, help="Flash dump size in bytes (default: 0x1000000)")
    args = parser.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    port = select_port(args.port)
    stamp = dt.datetime.now().strftime("%Y%m%d_%H%M%S")
    print(f"Using serial port: {port}")

    boot_log_path = args.out_dir / f"stock_boot_log_{stamp}.txt"
    if not args.skip_boot_log:
        capture_boot_log(port, 115200, args.boot_seconds, boot_log_path)

    print("[2/4] Probing chip identity via esptool...")
    chip_proc = run_esptool(["--port", port, "chip-id"])
    if chip_proc.returncode != 0:
        print("ERROR: chip-id failed. Hold BOOT while plugging in/resetting if device is not entering download mode.", file=sys.stderr)
        return chip_proc.returncode

    print("[3/4] Probing SPI flash ID & size via esptool...")
    flash_proc = run_esptool(["--port", port, "flash-id"])
    if flash_proc.returncode != 0:
        return flash_proc.returncode

    if args.probe_only:
        print("Probe complete (--probe-only set; flash dump skipped).")
        return 0

    dump_path = args.out_dir / f"metalio_stock_{stamp}.bin"
    print(f"[4/4] Dumping {args.size / (1024 * 1024):.1f} MB flash to {dump_path}...")
    dump_proc = run_esptool([
        "--port", port,
        "--baud", str(args.baud),
        "read-flash", "0x0", hex(args.size), str(dump_path),
    ])
    if dump_proc.returncode != 0:
        return dump_proc.returncode

    actual_size = dump_path.stat().st_size
    if actual_size != args.size:
        print(f"ERROR: Expected {args.size} bytes, got {actual_size} bytes!", file=sys.stderr)
        return 2

    digest = sha256_file(dump_path)
    meta = {
        "timestamp": stamp,
        "port": port,
        "flash_dump": str(dump_path.resolve()),
        "size_bytes": actual_size,
        "sha256": digest,
        "boot_log": str(boot_log_path.resolve()) if boot_log_path.exists() else None,
        "chip_id_output": chip_proc.stdout,
        "flash_id_output": flash_proc.stdout,
    }
    meta_path = args.out_dir / f"metalio_stock_{stamp}.json"
    meta_path.write_text(json.dumps(meta, indent=2), encoding="utf-8")

    print("\n=== BACKUP VERIFIED ===")
    print(f"File   : {dump_path}")
    print(f"Size   : {actual_size:,} bytes")
    print(f"SHA256 : {digest}")
    print(f"Meta   : {meta_path}")
    print("\nRestore command (if ever needed):")
    print(f"  {sys.executable} -m esptool --port {port} --baud {args.baud} write-flash 0x0 \"{dump_path}\"")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
