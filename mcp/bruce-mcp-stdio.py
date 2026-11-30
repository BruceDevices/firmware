#!/usr/bin/env python3
"""
bruce-mcp-stdio.py — MCP stdio shim for the Bruce firmware.

Speaks MCP JSON-RPC 2.0 over stdio (one JSON object per line) and forwards
each request to the Bruce device over HTTP (POST /mcp) or USB serial
(newline-delimited JSON-RPC). Logs to stderr only — stdout carries the
protocol stream.

Env:
  BRUCE_URL       e.g. http://192.168.1.50   (HTTP transport; default if no serial)
  BRUCE_SERIAL    e.g. /dev/ttyACM0           (serial transport; wins over URL)
  BRUCE_USER      WebUI username (default: bruce)
  BRUCE_PASSWORD  WebUI password (default: bruce)
  BRUCE_BAUD      serial baud rate (default 115200)
  BRUCE_TIMEOUT   seconds (default 120)

Usage:
  hermes mcp add bruce --command python3 -- python3 /root/bruce-firmware/mcp/bruce-mcp-stdio.py
"""
import base64
import json
import os
import sys
import time

import requests

TIMEOUT = float(os.environ.get("BRUCE_TIMEOUT", "120"))
URL = os.environ.get("BRUCE_URL", "").rstrip("/")
USER = os.environ.get("BRUCE_USER", "bruce")
PASSWORD = os.environ.get("BRUCE_PASSWORD", "bruce")
SERIAL = os.environ.get("BRUCE_SERIAL", "")
BAUD = int(os.environ.get("BRUCE_BAUD", "115200"))


def log(*a):
    print(*a, file=sys.stderr, flush=True)


def err_response(rid, msg, code=-32000):
    return {"jsonrpc": "2.0", "id": rid, "error": {"code": code, "message": msg}}


# ---------------- HTTP transport ----------------
class HttpTransport:
    def __init__(self):
        self.sess = requests.Session()
        self.logged_in = False

    def login(self):
        r = self.sess.post(
            URL + "/login",
            data={"username": USER, "password": PASSWORD},
            allow_redirects=False,
            timeout=15,
        )
        self.logged_in = r.status_code in (200, 302)
        return self.logged_in

    def ensure_login(self):
        if not self.logged_in:
            self.login()

    def call(self, req):
        self.ensure_login()
        data = {"body": json.dumps(req, separators=(",", ":"))}
        r = self.sess.post(URL + "/mcp", data=data, timeout=TIMEOUT)
        if r.status_code == 401:
            self.logged_in = False
            self.login()
            r = self.sess.post(URL + "/mcp", data=data, timeout=TIMEOUT)
        if r.status_code == 202:
            return None  # notification — no response
        if r.status_code != 200:
            return err_response(req.get("id"), "HTTP %d from device" % r.status_code)
        return json.loads(r.text)

    def screenshot(self):
        self.ensure_login()
        r = self.sess.get(URL + "/getscreen", timeout=TIMEOUT)
        if r.status_code == 401:
            self.logged_in = False
            self.login()
            r = self.sess.get(URL + "/getscreen", timeout=TIMEOUT)
        if r.status_code != 200:
            return None
        b64 = base64.b64encode(r.content).decode()
        return {
            "jsonrpc": "2.0",
            "id": None,
            "result": {
                "content": [
                    {"type": "image", "data": b64, "mimeType": "image/png"}
                ],
                "isError": False,
            },
        }


# ---------------- Serial transport ----------------
class SerialTransport:
    def __init__(self):
        import serial  # pyserial
        self.ser = serial.Serial(SERIAL, BAUD, timeout=TIMEOUT, write_timeout=TIMEOUT)

    def call(self, req):
        self.ser.reset_input_buffer()
        payload = (json.dumps(req, separators=(",", ":")) + "\n").encode()
        if self.ser.write(payload) != len(payload):
            return err_response(req.get("id"), "incomplete serial write")
        if "id" not in req or req.get("method", "").startswith("notifications/"):
            return None
        deadline = time.monotonic() + TIMEOUT
        original_timeout = self.ser.timeout
        try:
            while time.monotonic() < deadline:
                self.ser.timeout = max(0.001, deadline - time.monotonic())
                line = self.ser.readline()
                if not line:
                    break
                try:
                    response = json.loads(line)
                except (ValueError, UnicodeError):
                    continue  # Boot/native logs are not JSON-RPC responses.
                if not isinstance(response, dict) or response.get("jsonrpc") != "2.0":
                    continue
                if "id" not in response and response.get("method", "").startswith("notifications/"):
                    print(json.dumps(response, separators=(",", ":")), flush=True)
                    continue
                if response.get("id") == req["id"]:
                    return response
            return err_response(req.get("id"), "no correlated response from device (timeout)")
        finally:
            self.ser.timeout = original_timeout

    def screenshot(self):
        return None  # serial returns the firmware's hint text


def pick_transport():
    if SERIAL:
        t = SerialTransport()
        log("bruce-mcp-stdio: serial transport on", SERIAL)
        return t
    if URL:
        t = HttpTransport()
        log("bruce-mcp-stdio: HTTP transport to", URL)
        return t
    log("bruce-mcp-stdio: ERROR set BRUCE_URL or BRUCE_SERIAL")
    return None


def main():
    t = pick_transport()
    if t is None:
        sys.exit(1)
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except Exception as e:
            out = err_response(None, "parse error: %s" % e, code=-32700)
            print(json.dumps(out, separators=(",", ":")), flush=True)
            continue

        method = req.get("method", "")
        rid = req.get("id")
        is_notification = "id" not in req or method.startswith("notifications/")

        # MCP servers must answer ping locally
        if method == "ping":
            out = {"jsonrpc": "2.0", "id": rid, "result": {}}
            print(json.dumps(out, separators=(",", ":")), flush=True)
            continue

        # bruce_screenshot over HTTP: fetch the real PNG
        if (
            not is_notification
            and method == "tools/call"
            and isinstance(req.get("params"), dict)
            and req["params"].get("name") == "bruce_screenshot"
            and hasattr(t, "screenshot")
            and not SERIAL
        ):
            sc = t.screenshot()
            if sc is not None:
                sc["id"] = rid
                print(json.dumps(sc, separators=(",", ":")), flush=True)
                continue
            # fall through to normal handling on failure

        try:
            out = t.call(req)
        except Exception as e:
            if is_notification:
                continue
            out = err_response(rid, "transport error: %s" % e)
        if out is None:
            continue
        print(json.dumps(out, separators=(",", ":")), flush=True)


if __name__ == "__main__":
    main()
