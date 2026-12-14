#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
APP="${BUILD_DIR:-$ROOT/build}/OpenDDPM.app"
BUNDLE_VERSION="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$APP/Contents/Info.plist")"
if [[ ! "$BUNDLE_VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || [[ "${VERSION:-$BUNDLE_VERSION}" != "$BUNDLE_VERSION" ]]; then
  echo "Package version must match the bundle version ($BUNDLE_VERSION)." >&2
  exit 1
fi
VERSION="$BUNDLE_VERSION"
if [[ "${GITHUB_REF_TYPE:-}" == tag && "${GITHUB_REF_NAME:-}" != "v$VERSION" ]]; then
  echo "Release tag must match v$VERSION." >&2
  exit 1
fi
ACTUAL_ESP32_SETTINGS="$(/usr/libexec/PlistBuddy -c 'Print :OpenDDPMESP32Settings' "$APP/Contents/Info.plist")"
case "$ACTUAL_ESP32_SETTINGS" in
  false) OUTPUT="dist/$VERSION" ;;
  true)  OUTPUT="local/packages/$VERSION" ;;
  *) echo "Missing ESP32 settings build flag." >&2; exit 1 ;;
esac
if [ -n "${REQUIRE_ESP32_SETTINGS:-}" ]; then
  case "$REQUIRE_ESP32_SETTINGS" in
    0) EXPECTED_ESP32_SETTINGS=false ;;
    1) EXPECTED_ESP32_SETTINGS=true ;;
    *) echo "REQUIRE_ESP32_SETTINGS must be 0 or 1" >&2; exit 1 ;;
  esac
  if [ "$ACTUAL_ESP32_SETTINGS" != "$EXPECTED_ESP32_SETTINGS" ]; then
    echo "App ESP32 settings flag does not match packaging requirement." >&2
    exit 1
  fi
fi
mkdir -p "$OUTPUT"
ditto -c -k --sequesterRsrc --keepParent "$APP" "$OUTPUT/OpenDDPM-$VERSION-universal.zip"
STAGING="${BUILD_DIR:-$ROOT/build}/dmg-staging"
rm -rf "$STAGING"
mkdir -p "$STAGING"
ditto "$APP" "$STAGING/OpenDDPM.app"
ln -sfn /Applications "$STAGING/Applications"
cp docs/INSTALL.txt "$STAGING/Read me first.txt"
hdiutil create -volname "OpenDDPM $VERSION" -srcfolder "$STAGING" -ov -format UDZO "$OUTPUT/OpenDDPM-$VERSION-universal.dmg"
(cd "$OUTPUT" && shasum -a 256 "OpenDDPM-$VERSION-universal.zip" "OpenDDPM-$VERSION-universal.dmg") > "$OUTPUT/SHA256SUMS.txt"
if [ -n "${GITHUB_OUTPUT:-}" ]; then
  echo "version=$VERSION" >> "$GITHUB_OUTPUT"
fi
echo "Packaged ZIP and DMG in $OUTPUT/"
