#!/usr/bin/env python3
"""Create private controller provisioning files. Never prints credentials/codes."""
import argparse
import base64
import getpass
import json
import os
from pathlib import Path
import secrets
import string

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--directory", type=Path, default=root / "local/esp32-monitor-2026-11-13")
parser.add_argument("--refresh-header", action="store_true", help="Preserve existing JSON secrets and rewrite only the C header")
args = parser.parse_args()
directory = args.directory
directory.mkdir(parents=True, exist_ok=True)
private = directory / "controller-private.json"
if private.exists():
    if not args.refresh_header:
        parser.error("Existing provisioning is preserved. Use --refresh-header to rebuild its header without changing credentials.")
    settings = json.loads(private.read_text())
else:
    if args.refresh_header:
        parser.error("No existing provisioning JSON.")
    ssid = os.environ.get("OPENDDPM_WIFI_SSID") or input("Wi-Fi SSID: ")
    password = os.environ.get("OPENDDPM_WIFI_PASSWORD") or getpass.getpass("Wi-Fi password: ")
    if not 1 <= len(ssid.encode()) <= 32 or len(password.encode()) > 63:
        parser.error("SSID must fit 32 bytes and password 63 bytes.")
    forbidden = {int(str(i) * 8) for i in range(10)} | {12345678, 87654321}
    while True:
        pin = secrets.randbelow(99999998) + 1
        if pin not in forbidden:
            break
    settings = dict(WIFI_SSID=ssid, WIFI_PASSWORD=password, API_TOKEN=secrets.token_urlsafe(32),
                    MATTER_PIN=pin, MATTER_DISCRIMINATOR=secrets.randbelow(4096),
                    MATTER_SALT=base64.b64encode(secrets.token_bytes(16)).decode())
# HomeKit and Matter have independent setup identities. Add missing HomeKit
# provisioning when refreshing an older experiment, retaining all existing keys.
if "HOMEKIT_PIN" not in settings:
    forbidden = {str(i) * 8 for i in range(10)} | {"12345678", "87654321"}
    while True:
        homekit_pin = f"{secrets.randbelow(100000000):08d}"
        if homekit_pin not in forbidden:
            settings["HOMEKIT_PIN"] = homekit_pin
            break
if "HOMEKIT_SETUP_ID" not in settings:
    settings["HOMEKIT_SETUP_ID"] = "".join(secrets.choice(string.ascii_uppercase + string.digits) for _ in range(4))
descriptor = os.open(private, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
with os.fdopen(descriptor, "w") as stream:
    json.dump(settings, stream, indent=2)
    stream.write("\n")
os.chmod(private, 0o600)
header = directory / "controller_private.h"
fields = ["WIFI_SSID", "WIFI_PASSWORD", "API_TOKEN", "MATTER_PIN", "MATTER_DISCRIMINATOR", "MATTER_SALT", "HOMEKIT_PIN", "HOMEKIT_SETUP_ID"]
lines = ["#pragma once", "// Private provisioning. Never commit or share this file."]
for key in fields:
    value = settings[key]
    lines.append(f"#define {key} {json.dumps(value, ensure_ascii=False)}")
descriptor = os.open(header, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
with os.fdopen(descriptor, "w") as stream:
    stream.write("\n".join(lines) + "\n")
os.chmod(header, 0o600)
print(f"Private provisioning saved in {directory}. No credentials or setup codes printed.")
