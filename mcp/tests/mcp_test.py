#!/usr/bin/env python3
"""mcp_test.py — Bruce MCP conformance check.

Verifies the JSON-RPC/MCP contract over HTTP against a running device:
initialize -> ping -> tools/list (count + required tools) -> tools/call
(bruce_help, bruce_events) -> notification handling. Exits 0 on pass.

Usage:
  python3 mcp_test.py --url http://bruce.local [--user admin] [--password bruce]
"""
import argparse
import json
import sys

import requests

REQUIRED_TOOLS = [
    "bruce_exec", "bruce_help", "bruce_options", "bruce_events",
    "bruce_screenshot", "bruce_nav", "bruce_led", "bruce_reboot",
    "bruce_arp_scan", "bruce_rfid_read", "bruce_badusb_file",
    "bruce_encrypt", "bruce_decrypt",
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default="http://bruce.local")
    ap.add_argument("--user", default="admin")
    ap.add_argument("--password", default="bruce")
    ap.add_argument("--min-tools", type=int, default=50)
    a = ap.parse_args()
    url = a.url.rstrip("/")

    s = requests.Session()
    r = s.post(url + "/login", data={"username": a.user, "password": a.password},
               allow_redirects=False, timeout=15)
    assert r.status_code in (200, 302), "login failed: %d" % r.status_code
    print("[ok] login")

    def rpc(payload):
        r = s.post(url + "/mcp", data={"body": json.dumps(payload)}, timeout=120)
        if r.status_code == 202:
            return None
        assert r.status_code == 200, "HTTP %d" % r.status_code
        return r.json()

    def call(method, params=None, rid=1):
        p = {"jsonrpc": "2.0", "id": rid, "method": method}
        if params is not None:
            p["params"] = params
        return rpc(p)

    # initialize
    init = call("initialize", {"protocolVersion": "2025-03-26",
                              "capabilities": {},
                              "clientInfo": {"name": "mcp_test", "version": "1.0"}})
    assert init and "result" in init, "initialize failed: %s" % init
    print("[ok] initialize:", init["result"].get("serverInfo", {}).get("name", "?"))

    # notification (notifications/initialized) must not error
    assert call("notifications/initialized") is None
    print("[ok] notifications/initialized")

    # ping
    p = call("ping")
    assert p and "result" in p, "ping failed"
    print("[ok] ping")

    # tools/list
    tl = call("tools/list")
    tools = tl["result"]["tools"]
    names = {t["name"] for t in tools}
    assert len(tools) >= a.min_tools, "only %d tools (want >= %d)" % (len(tools), a.min_tools)
    missing = [t for t in REQUIRED_TOOLS if t not in names]
    assert not missing, "missing tools: %s" % missing
    for t in tools:
        assert t.get("inputSchema", {}).get("type") == "object", "bad schema for %s" % t["name"]
    print("[ok] tools/list: %d tools" % len(tools))

    # tools/call — bruce_help (must return text content, isError false)
    tc = call("tools/call", {"name": "bruce_help", "arguments": {}})
    assert tc and "result" in tc and tc["result"]["content"][0]["type"] == "text"
    assert not tc["result"].get("isError"), tc
    print("[ok] tools/call bruce_help")

    # bruce_events must drain cleanly (no events -> empty list)
    ev = call("tools/call", {"name": "bruce_events", "arguments": {}})
    assert ev and "result" in ev and not ev["result"].get("isError")
    print("[ok] tools/call bruce_events")

    # unknown tool must produce a JSON-RPC-level tool error (isError true), not a crash
    unk = call("tools/call", {"name": "no_such_tool", "arguments": {}})
    assert unk and "result" in unk and unk["result"].get("isError"), unk
    print("[ok] unknown tool -> isError")

    print("PASS")


if __name__ == "__main__":
    try:
        main()
    except AssertionError as e:
        print("FAIL:", e)
        sys.exit(1)
