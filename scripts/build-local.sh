#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SIGNING_DIRECTORY="$ROOT/local/signing"
export SIGNING_KEYCHAIN="$SIGNING_DIRECTORY/OpenDDPM.keychain-db"
export SIGNING_IDENTITY="OpenDDPM Local Development"
if [ ! -f "$SIGNING_KEYCHAIN" ] || [ ! -f "$SIGNING_DIRECTORY/password" ]; then
  echo "Local signing identity is missing. Restore the existing local/signing backup; do not regenerate an identity for each update." >&2
  exit 1
fi
if security unlock-keychain -p "$(cat "$SIGNING_DIRECTORY/password")" "$SIGNING_KEYCHAIN" 2>/dev/null; then
  exec "$ROOT/scripts/build.sh" "$@"
fi

# The original keychain can become unreadable after a macOS migration even
# though the backed-up identity still works. Import the same identity into a
# temporary keychain so the app retains its existing signing requirement.
if [ ! -f "$SIGNING_DIRECTORY/identity.p12" ]; then
  echo "Local signing keychain cannot be unlocked and identity.p12 is missing." >&2
  exit 1
fi
TEMP_SIGNING_DIR="$(mktemp -d "${TMPDIR:-/tmp}/openddpm-signing.XXXXXXXX")"
trap 'rm -rf "$TEMP_SIGNING_DIR"' EXIT
export SIGNING_KEYCHAIN="$TEMP_SIGNING_DIR/OpenDDPM.keychain-db"
security create-keychain -p "$(cat "$SIGNING_DIRECTORY/password")" "$SIGNING_KEYCHAIN"
security unlock-keychain -p "$(cat "$SIGNING_DIRECTORY/password")" "$SIGNING_KEYCHAIN"
security import "$SIGNING_DIRECTORY/identity.p12" -k "$SIGNING_KEYCHAIN" \
  -P "$(cat "$SIGNING_DIRECTORY/password")" -T /usr/bin/codesign >/dev/null
security set-key-partition-list -S apple-tool:,apple:,codesign: -s \
  -k "$(cat "$SIGNING_DIRECTORY/password")" "$SIGNING_KEYCHAIN" >/dev/null
"$ROOT/scripts/build.sh" "$@"
