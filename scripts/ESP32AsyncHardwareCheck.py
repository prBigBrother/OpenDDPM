#!/usr/bin/env python3
"""Explicit live check: submit the current layout and immediately cancel it.

Reads credentials from a local file; never prints them. No preset store writes,
pairing changes, or requested input changes. If cancellation cannot reach the
board, the same-layout request can finish and wake its configured targets.
"""
import argparse
import json
import socket
import time
import urllib.request
import uuid


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--private-config", required=True)
    parser.add_argument("--allow-cancel-check", action="store_true", required=True)
    args = parser.parse_args()
    with open(args.private_config) as source:
        credentials = json.load(source)
        token = credentials["API_TOKEN"]
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoRedirect())
    # Resolve once: repeated macOS mDNS/AAAA lookup can take seconds and would
    # incorrectly count resolver latency as a blocked controller status handler.
    base = "http://" + socket.gethostbyname(credentials.get("LAST_IP") or "openddpm-c3.local")

    def call(path, payload=None, asynchronous=False):
        headers = {"Authorization": "Bearer " + token, "Content-Type": "application/json"}
        if asynchronous:
            headers["Prefer"] = "respond-async"
        data = None if payload is None else json.dumps(payload).encode()
        request = urllib.request.Request(base + path, data, headers)
        with opener.open(request, timeout=6) as response:
            return response.status, json.load(response)

    saved = call("/api/v1/presets")[1]
    serial = saved["serial"]

    def read(code):
        result = call("/api/v1/ddc", {"version": 1, "requestID": str(uuid.uuid4()),
                      "operation": "read", "serial": serial, "register": code})[1]
        assert result["ok"], result
        return result["value"]

    assert read(0xD6) == 1, "Monitor must already be on; test will not power it on."
    target = {"layout": read(0xE9), "main": read(0x60) & 255, "secondary": read(0xE8)}
    before = call("/api/v1/status")[1]
    invalid = {"version": 1, "requestID": str(uuid.uuid4()), "serial": serial,
               "target": dict(target, layout=255)}
    rejected = call("/api/v1/presets/apply", invalid, True)[1]
    assert not rejected["ok"] and rejected["error"] == "invalid_preset", rejected
    assert call("/api/v1/status")[1]["inputEpoch"] == before["inputEpoch"]

    request_id = str(uuid.uuid4())
    began = False
    try:
        code, accepted = call("/api/v1/presets/apply", {"version": 1,
                             "requestID": request_id, "serial": serial, "target": target}, True)
        began = True
        assert code == 202 and accepted.get("queued") is True, accepted
        started = time.monotonic()
        during = call("/api/v1/status")[1]
        latency = time.monotonic() - started
        assert latency < 1, f"Status blocked for {latency:.2f}s"
        cancelled = call("/api/v1/requests/cancel?id=" + request_id, {})[1]
        assert cancelled["ok"], cancelled
        deadline = time.monotonic() + 8
        while True:
            receipt = call("/api/v1/requests?id=" + request_id)[1]
            if not receipt.get("queued"):
                break
            assert time.monotonic() < deadline, "Cancellation did not complete"
            time.sleep(0.1)
        assert receipt.get("error") == "superseded", receipt
        assert saved == call("/api/v1/presets")[1], "Preset store changed"
        actual = {"layout": read(0xE9), "main": read(0x60) & 255, "secondary": read(0xE8)}
        assert actual == target, (target, actual)
        print(json.dumps({"ok": True, "firmware": during["firmware"],
                          "statusLatencyMs": round(latency * 1000, 1),
                          "cancelResult": receipt["error"], "presetsUnchanged": True,
                          "monitorInputsUnchanged": True}))
    finally:
        if began:
            call("/api/v1/requests/cancel?id=" + request_id, {})


if __name__ == "__main__":
    main()
