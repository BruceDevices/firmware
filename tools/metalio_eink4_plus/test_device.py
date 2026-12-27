#!/usr/bin/env python3
"""
Hardware-in-the-Loop (HIL) verification suite for Bruce firmware ported to
Metalio E-Ink4-Plus (ESP32-S31, 4.7" parallel e-paper).

Safety guarantees:
  - NEVER deletes, overwrites, or formats existing files on the user's microSD card.
  - SD R/W verification writes strictly inside /.Bruce/selftest/rw_check.txt.
  - Frontlight sweep strictly verifies the <=10% PWM duty cap (duty <= 102/1023).
  - I2C scan is address-probe-only (protects BQ27220 from clock-stretch lockups).

Usage:
  Automated suite:
    python tools/metalio_eink4_plus/test_device.py --port COM5

  Automated + interactive physical walkthrough (display, frontlight, touch, bezel, buttons):
    python tools/metalio_eink4_plus/test_device.py --port COM5 --interactive
"""

from __future__ import annotations

import argparse
import datetime
import json
import os
import re
import sys
import time
from pathlib import Path
from typing import Any

import serial


EXPECTED_I2C_BASE = {"0x20", "0x38", "0x51", "0x55", "0x6B"}
CRASH_PATTERNS = (
    "Guru Meditation Error",
    "Backtrace:",
    "Task watchdog got triggered",
    "abort() was called",
    "Load access fault",
    "Store access fault",
    "Instruction access fault",
    "assert failed:",
)


class DeviceSession:
    def __init__(self, port: str, baud: int = 115200, timeout: float = 0.25) -> None:
        self.port = port
        self.baud = baud
        self.ser = serial.Serial()
        self.ser.port = port
        self.ser.baudrate = baud
        self.ser.timeout = timeout
        self.ser.write_timeout = 2.0
        self.ser.dtr = False
        self.ser.rts = False
        self.ser.open()
        self.raw_log: list[str] = []

    def close(self) -> None:
        if self.ser.is_open:
            self.ser.close()

    def reset_board(self) -> None:
        """Toggle RTS to trigger a clean hardware reset via USB-Serial/JTAG."""
        self.ser.dtr = False
        self.ser.rts = True
        time.sleep(0.12)
        self.ser.rts = False
        time.sleep(0.1)
        self.ser.reset_input_buffer()

    def drain(self, duration_s: float = 0.6) -> list[str]:
        lines: list[str] = []
        deadline = time.time() + duration_s
        buf = b""
        while time.time() < deadline:
            chunk = self.ser.read(4096)
            if chunk:
                buf += chunk
                while b"\n" in buf:
                    raw, buf = buf.split(b"\n", 1)
                    line = raw.decode("utf-8", errors="replace").rstrip("\r")
                    lines.append(line)
                    self.raw_log.append(line)
            else:
                time.sleep(0.02)
        if buf:
            line = buf.decode("utf-8", errors="replace").rstrip("\r")
            lines.append(line)
            self.raw_log.append(line)
        return lines

    def send_cmd(self, cmd: str, wait_s: float = 2.0, stop_prefix: str | None = None) -> list[str]:
        self.ser.reset_input_buffer()
        self.ser.write((cmd.strip() + "\r\n").encode("utf-8"))
        self.ser.flush()
        lines: list[str] = []
        deadline = time.time() + wait_s
        buf = b""
        while time.time() < deadline:
            chunk = self.ser.read(4096)
            if chunk:
                buf += chunk
                while b"\n" in buf:
                    raw, buf = buf.split(b"\n", 1)
                    line = raw.decode("utf-8", errors="replace").rstrip("\r")
                    lines.append(line)
                    self.raw_log.append(line)
                    if stop_prefix and line.startswith(stop_prefix):
                        # Drain briefly for any trailing output
                        lines.extend(self.drain(0.15))
                        return lines
            else:
                time.sleep(0.02)
        if buf:
            line = buf.decode("utf-8", errors="replace").rstrip("\r")
            lines.append(line)
            self.raw_log.append(line)
        return lines

    def diag_json(self, subcmd: str, wait_s: float = 8.0) -> tuple[dict[str, Any] | None, list[str]]:
        lines = self.send_cmd(f"metalio_diag {subcmd}", wait_s=wait_s, stop_prefix="METALIO_DIAG_JSON:")
        for line in reversed(lines):
            if line.startswith("METALIO_DIAG_JSON:"):
                payload = line[len("METALIO_DIAG_JSON:") :].strip()
                try:
                    return json.loads(payload), lines
                except json.JSONDecodeError:
                    return None, lines
        return None, lines

    def wait_for_input_event(self, match_regex: str, timeout_s: float = 20.0) -> str | None:
        pattern = re.compile(match_regex)
        deadline = time.time() + timeout_s
        buf = b""
        while time.time() < deadline:
            chunk = self.ser.read(1024)
            if chunk:
                buf += chunk
                while b"\n" in buf:
                    raw, buf = buf.split(b"\n", 1)
                    line = raw.decode("utf-8", errors="replace").rstrip("\r")
                    self.raw_log.append(line)
                    if "[INPUT]" in line:
                        print(f"    observed: {line}")
                    if pattern.search(line):
                        return line
            else:
                time.sleep(0.03)
        return None


def record_result(results: list[dict[str, Any]], name: str, passed: bool, detail: str, data: Any = None) -> None:
    status = "PASS" if passed else "FAIL"
    print(f"[{status}] {name}: {detail}")
    entry: dict[str, Any] = {"name": name, "status": status, "passed": passed, "detail": detail}
    if data is not None:
        entry["data"] = data
    results.append(entry)


def check_crashes(lines: list[str]) -> list[str]:
    hits = []
    for ln in lines:
        for pat in CRASH_PATTERNS:
            if pat in ln:
                hits.append(ln)
                break
    return hits


def run_automated_suite(dev: DeviceSession, do_reset: bool) -> list[dict[str, Any]]:
    results: list[dict[str, Any]] = []

    print("\n=== 1. Boot Health & Serial CLI Readiness ===")
    boot_lines: list[str] = []
    if do_reset:
        print("Resetting device and capturing boot log (~9s to clear boot splash)...")
        dev.reset_board()
        boot_lines = dev.drain(9.0)
    else:
        boot_lines = dev.drain(1.0)

    # Probe serial CLI readiness (retry up to 5 times in case boot animation is still finishing)
    status_data: dict[str, Any] | None = None
    cli_lines: list[str] = []
    for attempt in range(5):
        status_data, cli_lines = dev.diag_json("status", wait_s=3.5)
        if status_data is not None:
            break
        # Send Esc via nav or wait briefly in case splash is active
        dev.send_cmd("nav esc", wait_s=0.5)
        time.sleep(1.5)

    crash_hits = check_crashes(boot_lines + cli_lines)
    record_result(
        results,
        "boot_no_crash",
        len(crash_hits) == 0,
        "Clean boot (0 panic/WDT lines)" if not crash_hits else f"Detected {len(crash_hits)} crash lines",
        {"crash_lines": crash_hits[:5]},
    )

    if status_data is None:
        record_result(results, "serial_cli_ready", False, "No METALIO_DIAG_JSON response from `metalio_diag status`")
        return results

    chip = str(status_data.get("chip", ""))
    cpu_mhz = int(status_data.get("cpu_mhz", 0))
    flash_mb = int(status_data.get("flash_bytes", 0)) // (1024 * 1024)
    psram_mb = int(status_data.get("psram_total", 0)) // (1024 * 1024)
    psram_free = int(status_data.get("psram_free", 0))
    heap_free = int(status_data.get("heap_free", 0))

    record_result(
        results,
        "chip_and_memory",
        ("S31" in chip.upper()) and flash_mb >= 16 and psram_mb >= 16 and psram_free > 4_000_000,
        f"chip={chip} @ {cpu_mhz}MHz, flash={flash_mb}MB, psram={psram_mb}MB (free={psram_free/1e6:.2f}MB), heap_free={heap_free/1e3:.1f}KB",
        {
            "chip": chip,
            "cpu_mhz": cpu_mhz,
            "flash_mb": flash_mb,
            "psram_mb": psram_mb,
            "psram_free": psram_free,
            "heap_free": heap_free,
        },
    )

    # Also test standard Bruce CLI commands (`info`, `free`)
    info_lines = dev.send_cmd("info", wait_s=1.5)
    info_ok = any("Metalio E-Ink4-Plus" in ln for ln in info_lines)
    record_result(
        results,
        "bruce_cli_info",
        info_ok,
        "Bruce `info` reported Metalio E-Ink4-Plus" if info_ok else f"Unexpected `info` output ({len(info_lines)} lines)",
    )

    print("\n=== 2. Shared I2C Bus Devices ===")
    norm_expected = {f"0x{int(a, 16):02X}" for a in EXPECTED_I2C_BASE}
    found_i2c = {f"0x{int(a, 16):02X}" for a in status_data.get("i2c", [])}
    missing = sorted(norm_expected - found_i2c)
    record_result(
        results,
        "i2c_bus_devices",
        len(missing) == 0,
        f"Found {sorted(found_i2c)}" + ("" if not missing else f" (missing {missing})"),
        {"found": sorted(found_i2c), "missing": missing},
    )

    print("\n=== 3. EPDiy Parallel E-Paper Display & PMIC ===")
    epd_info = status_data.get("epd", {})
    pat_data, _ = dev.diag_json("epd_pattern", wait_s=10.0)
    pat_ok = (
        pat_data is not None
        and bool(pat_data.get("pmic_ok"))
        and int(pat_data.get("err", -1)) == 0
        and str(pat_data.get("pmic", "NONE")) in ("TPS65185", "SY7636A")
    )
    record_result(
        results,
        "epd_pattern_refresh",
        pat_ok,
        (
            f"PMIC={pat_data.get('pmic')} ok={pat_data.get('pmic_ok')} err={pat_data.get('err')} "
            f"refresh={pat_data.get('refresh_ms')}ms ({epd_info.get('width')}x{epd_info.get('height')})"
            if pat_data
            else "No response from `metalio_diag epd_pattern`"
        ),
        pat_data,
    )

    print("\n=== 4. Frontlight Safety Cap (<=10% PWM) ===")
    fl_steps = []
    fl_ok = True
    for pct in (0, 50, 100, 0):
        fl_data, _ = dev.diag_json(f"frontlight {pct}", wait_s=2.0)
        if fl_data is None or not fl_data.get("safe") or int(fl_data.get("duty", 999)) > 102:
            fl_ok = False
        fl_steps.append(fl_data)
        time.sleep(0.15)
    record_result(
        results,
        "frontlight_pwm_cap",
        fl_ok,
        "Verified 0->50->100->0% with duty <= 102/1023 (10% hardware cap)"
        if fl_ok
        else f"Frontlight check failed: {fl_steps}",
        fl_steps,
    )

    print("\n=== 5. Touch Controller (FT6336U) ===")
    touch = status_data.get("touch", {})
    touch_ok = (
        bool(touch.get("ready"))
        and int(touch.get("g_mode", -1)) == 0
        and bool(touch.get("feed_ok"))
        and int(touch.get("sample_count", 0)) > 0
    )
    record_result(
        results,
        "touch_ft6336u_probe",
        touch_ok,
        (
            f"ready={touch.get('ready')} chip_id=0x{int(touch.get('chip_id', 0)):02X} "
            f"fw=0x{int(touch.get('fw_ver', 0)):02X} g_mode={touch.get('g_mode')} "
            f"feed={touch.get('feed_ok')} samples={touch.get('sample_count')} errs={touch.get('err_count')}"
        ),
        touch,
    )

    print("\n=== 6. Battery Gauge (BQ27220) & Charger (CX25601N) ===")
    bat = status_data.get("battery", {})
    mv = int(bat.get("mv", 0))
    soc = int(bat.get("soc", -1))
    bat_ok = bool(bat.get("bq_ok")) and (3000 <= mv <= 4500) and (0 <= soc <= 100) and bool(bat.get("cx_ok"))
    record_result(
        results,
        "battery_and_charger",
        bat_ok,
        f"BQ27220={mv}mV {bat.get('ma')}mA SoC={soc}%, CX25601N part=0x{int(bat.get('cx_part', 0)):02X} chg={bat.get('charging')} vbus={bat.get('vbus_stat')}",
        bat,
    )

    print("\n=== 7. PCF8563 RTC Ticking Check ===")
    rtc1 = status_data.get("rtc", {})
    sec1 = int(rtc1.get("sec", -1))
    time.sleep(2.2)
    status2, _ = dev.diag_json("status", wait_s=3.0)
    rtc2 = (status2 or {}).get("rtc", {})
    sec2 = int(rtc2.get("sec", -1))
    rtc_ticked = bool(rtc1.get("ok")) and bool(rtc2.get("ok")) and (sec2 != sec1)
    record_result(
        results,
        "rtc_pcf8563_tick",
        rtc_ticked,
        f"t1={rtc1.get('iso')} -> t2={rtc2.get('iso')}",
        {"t1": rtc1, "t2": rtc2},
    )

    print("\n=== 8. MicroSD 4-Bit SDMMC & LittleFS (Strictly inside /.Bruce/selftest/) ===")
    lfs_total = int(status_data.get("littlefs_total", 0))
    sd_data, _ = dev.diag_json("sd_test", wait_s=6.0)
    sd_ok = sd_data is not None and bool(sd_data.get("mounted")) and bool(sd_data.get("ok"))
    record_result(
        results,
        "storage_sdmmc_and_littlefs",
        sd_ok and lfs_total > 0,
        (
            f"SD mounted={sd_data.get('mounted')} rw_ok={sd_data.get('ok')} path={sd_data.get('path')} "
            f"root_entries={sd_data.get('root_entries')}, LittleFS={lfs_total//1024}KB"
            if sd_data
            else "No response from `metalio_diag sd_test`"
        ),
        {"sd": sd_data, "littlefs_total": lfs_total},
    )

    print("\n=== 9. Wi-Fi Radio Scan ===")
    wifi_data, _ = dev.diag_json("wifi_scan", wait_s=15.0)
    wifi_ok = wifi_data is not None and bool(wifi_data.get("ok")) and int(wifi_data.get("count", -1)) >= 0
    record_result(
        results,
        "wifi_sta_scan",
        wifi_ok,
        (
            f"Scanned {wifi_data.get('count')} AP(s), sample={[ap.get('ssid') for ap in wifi_data.get('aps', [])[:3]]}"
            if wifi_data
            else "No response from `metalio_diag wifi_scan`"
        ),
        wifi_data,
    )

    print("\n=== 10. BLE (NimBLE) Init & Advertising ===")
    ble_data, _ = dev.diag_json("ble_test", wait_s=10.0)
    ble_ok = ble_data is not None and bool(ble_data.get("ok"))
    record_result(
        results,
        "ble_nimble_adv",
        ble_ok,
        (
            f"init_ok={ble_data.get('init_ok')} adv_ok={ble_data.get('adv_ok')} addr={ble_data.get('addr')}"
            if ble_data
            else "No response from `metalio_diag ble_test`"
        ),
        ble_data,
    )

    # Restore Bruce live Main Menu on E-Paper (replace diagnostic pattern) & gentle frontlight
    dev.send_cmd("nav next", wait_s=0.6)
    dev.send_cmd("nav prev", wait_s=0.8)
    dev.diag_json("frontlight 50", wait_s=1.5)

    # Final post-suite crash scan across entire serial transcript
    all_crashes = check_crashes(dev.raw_log)
    record_result(
        results,
        "post_suite_stability",
        len(all_crashes) == 0,
        "0 crashes/panics/WDT resets across entire run" if not all_crashes else f"{len(all_crashes)} crash line(s)",
        {"crash_lines": all_crashes[:5]},
    )

    return results


def ask_yes_no(prompt: str) -> bool:
    while True:
        ans = input(f"  -> {prompt} [y/n]: ").strip().lower()
        if ans in ("y", "yes"):
            return True
        if ans in ("n", "no"):
            return False


def run_interactive_suite(dev: DeviceSession) -> list[dict[str, Any]]:
    results: list[dict[str, Any]] = []
    print("\n================ INTERACTIVE HARDWARE VERIFICATION ================")

    # 1. Visual check of EPD diagnostic pattern
    print("\n[Interactive 1/5] Displaying crisp landscape diagnostic pattern on E-Paper...")
    dev.diag_json("epd_pattern", wait_s=10.0)
    vis_ok = ask_yes_no(
        "Do you see 'BRUCE x METALIO E-INK4+', 16-step grayscale bar, solid TL square, and BR dot clearly in landscape?"
    )
    record_result(results, "interactive_epd_visual", vis_ok, "User confirmed EPD clarity & orientation")

    # 2. Frontlight visual ramp
    print("\n[Interactive 2/5] Ramping frontlight 0% -> 50% -> 100% (capped at 10% hardware duty) -> 30%...")
    for pct in (0, 50, 100):
        dev.diag_json(f"frontlight {pct}", wait_s=2.0)
        time.sleep(0.8)
    fl_ok = ask_yes_no("Did the frontlight turn on evenly and visibly brighten at 100%?")
    dev.diag_json("frontlight 0", wait_s=2.0)
    record_result(results, "interactive_frontlight_visual", fl_ok, "User confirmed frontlight visual illumination")

    # Enable live input telemetry monitor
    dev.diag_json("input_mon 1", wait_s=2.0)

    # 3. Touchscreen tap check
    print("\n[Interactive 3/5] Tap anywhere near the CENTER of the screen within 20s...")
    ev = dev.wait_for_input_event(r"\[INPUT\] touch ", timeout_s=20.0)
    record_result(
        results,
        "interactive_touch_screen",
        ev is not None,
        ev if ev else "Timed out waiting for screen touch",
    )

    # 4. Capacitive bezel virtual keys
    print("\n[Interactive 4/5] Tap each capacitive bezel key (HOME, PREV, NEXT)...")
    for key in ("HOME", "PREV", "NEXT"):
        print(f"  Tap bezel key '{key}' within 15s...")
        ev = dev.wait_for_input_event(rf"\[INPUT\] bezel={key}\b", timeout_s=15.0)
        record_result(
            results,
            f"interactive_bezel_{key.lower()}",
            ev is not None,
            ev if ev else f"Timed out waiting for bezel {key}",
        )

    # 5. Physical buttons (VOL+, VOL-, BOOT, short POWER)
    print("\n[Interactive 5/5] Press each physical button once (VOL+, VOL-, BOOT, short POWER)...")
    for key in ("VOL_UP", "VOL_DOWN", "BOOT", "POWER"):
        print(f"  Press '{key}' within 15s...")
        ev = dev.wait_for_input_event(rf"\[INPUT\] key={key}\b", timeout_s=15.0)
        record_result(
            results,
            f"interactive_key_{key.lower()}",
            ev is not None,
            ev if ev else f"Timed out waiting for physical {key}",
        )

    dev.diag_json("input_mon 0", wait_s=2.0)
    return results


def main() -> int:
    parser = argparse.ArgumentParser(description="HIL test suite for Bruce on Metalio E-Ink4-Plus")
    parser.add_argument("--port", default="COM5", help="Serial port (default: COM5)")
    parser.add_argument("--baud", type=int, default=115200, help="Baud rate (default: 115200)")
    parser.add_argument("--no-reset", action="store_true", help="Do not reset board before running checks")
    parser.add_argument("--interactive", action="store_true", help="Run interactive visual/touch/button walkthrough")
    parser.add_argument(
        "--out-dir",
        default=str(Path.cwd() / "test_results"),
        help="Directory to write JSON report",
    )
    args = parser.parse_args()

    print(f"Opening {args.port} @ {args.baud}...")
    dev = DeviceSession(args.port, args.baud)
    try:
        results = run_automated_suite(dev, do_reset=not args.no_reset)
        if args.interactive:
            results.extend(run_interactive_suite(dev))
    finally:
        dev.close()

    passed_n = sum(1 for r in results if r["passed"])
    total_n = len(results)
    all_pass = (passed_n == total_n) and total_n > 0

    ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    report_path = out_dir / f"metalio_eink4_plus_{ts}.json"
    report = {
        "timestamp": ts,
        "port": args.port,
        "interactive": args.interactive,
        "passed": passed_n,
        "total": total_n,
        "all_pass": all_pass,
        "results": results,
    }
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")

    print("\n" + "=" * 64)
    print(f"SUMMARY: {passed_n}/{total_n} checks PASSED -> {'ALL PASS' if all_pass else 'FAILED'}")
    print(f"Report saved to: {report_path}")
    print("=" * 64)
    return 0 if all_pass else 1


if __name__ == "__main__":
    sys.exit(main())
