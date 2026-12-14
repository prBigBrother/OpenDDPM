<p align="center"><img src="assets/logo.png" width="128" alt="OpenDDPM icon"></p>
<h1 align="center">OpenDDPM</h1>
<p align="center">Your screen. Your way.<br>A native Mac menu bar app for Dell monitor inputs and split layouts.</p>
<p align="center"><a href="https://github.com/prBigBrother/OpenDDPM/releases/latest">Download the latest release</a> · <a href="LICENSE">MIT license</a></p>

Pick a workspace from the menu bar. Create and edit presets in a separate native
configuration window. OpenDDPM applies the monitor's real Picture-by-Picture or
Picture-in-Picture layout and assigns each video source to the correct region.

## Features

- Quick monitor controls and preset switching from the menu bar icon.
- Brightness, contrast, speaker volume, color presets and HDR controls where supported.
- Editable monitor controls with queued writes and verified readback.
- Keyboard brightness, including NuPhy F14/F15, with a native Liquid Glass indicator on macOS 26+.
- Optional ESP32 Bluetooth wake support with per-input Mac assignments.
- Latest selection wins: change your target while switching without overlapping monitor commands.
- Adaptive readiness checks, a bounded transition deadline, and a local timing journal.
- Previous preset with a startup fallback and explicit retry verification.
- Apple Shortcuts URLs and authenticated loopback automation API.
- Optional Apple Home monitor with presets as inputs, connection controls and pairing QR codes.
- Native SwiftUI settings sidebar, grouped forms, and a preset list with drag reordering.
- System, light and dark appearance; settings appear in the Dock and app switcher.
- Global hotkeys: record, change, or clear a shortcut for each preset on the Hotkeys page.
- Standalone native DDC/CI driver; no external monitor-control app required.
- Quick presets in the menu bar, with **All presets…** opening the complete preset list.
- Visual preset editor: full screen, 50/50, 75/25, 25/75, and small/large PIP.
- DisplayPort, HDMI, and Thunderbolt input assignment.
- First-run setup discovers monitors and identifies this Mac's physical input.
- **Keep this Mac visible** blocks presets that would hide its input by default.
- Automatic configuration persistence, preset import/export, and launch at login.
- Applies only changed settings: matching presets send no writes, and layout-only changes send one layout write.
- Monitor readback verifies the resulting layout when this Mac stays visible.
- Universal binary for Apple Silicon and Intel; no Python or Homebrew required.

## Download and install

OpenDDPM 0.6.0 runs on macOS 13 or later on Apple Silicon and Intel.
It controls a supported Dell display directly through the Mac’s video cable.
The [release notes](docs/RELEASE-0.6.0.md) cover installation and compatibility.

1. Download the DMG or ZIP from the [release page](https://github.com/prBigBrother/OpenDDPM/releases/latest).
2. Drag **OpenDDPM.app** to **Applications**.
3. Open OpenDDPM and use **Monitor & inputs** to discover the monitor, select the
   cable connected to this Mac, and confirm it.
4. Pick a preset from the menu bar or create your own in the configuration window.

**Release signing:** this release is not Apple Developer ID signed or Apple notarized.
macOS may block a downloaded copy on first launch. After attempting to open it,
use **System Settings → Privacy & Security → Open Anyway** and confirm. Do not
disable Gatekeeper. Developer ID signing/notarization can be added when an Apple
Developer certificate is available.

## Using the redesigned Mac app

After setup, **Presets** opens first in the configuration window. The diagram
shows the last layout read from the monitor. The footer shows when it was read.
During Silent HDMI, a cached layout can be older than the current picture.
**Retry verification** requests a fresh reading without reapplying the preset.

- Use **New preset** to compare the six layouts. The preview follows your input
  choices. Saving a preset does not switch the monitor.
- Drag presets into order. The first four appear in the menu bar. **Show all**
  expands the menu, and **All presets…** opens the editor window. With more than
  six presets, search by preset name or input. Clear the search to reorder.
- **Blocked** opens **Monitor & inputs** so you can review which cable belongs
  to this Mac and whether **Keep this Mac visible** is enabled.
- **Previous** shows the last eligible preset. When there is no usable history,
  **Switch to** shows the fallback target before you select it.
- If another Mac changed a preset while you were editing, reopen the latest
  version before saving. For a controller sync conflict, export any local
  presets you want to keep before reloading from ESP32.

## Native monitor control and hotkeys

OpenDDPM includes its own small DDC/CI driver. Apple Silicon uses IOAVService;
Intel uses IOI2CInterface. Neither transport needs another monitor-control app
or a paid license. Monitor commands and preset hotkeys do not require
Accessibility or Input Monitoring permission. Intercepting keyboard brightness
keys requires Accessibility access.
The Apple Silicon discovery/transport implementation credits the MIT-licensed
[m1ddc](https://github.com/waydabber/m1ddc) project. See the bundled
[notice](Vendor/NativeDDC/NOTICE.md) for attribution and API limitations.

Open **Hotkeys**, click **Record…** beside a preset, then press a combination
with Command, Control, or Option. Escape cancels; **Clear** removes a binding.
Shortcuts work while another app has focus, as long as OpenDDPM is running.
Duplicate bindings are rejected and macOS registration conflicts are shown.
Presets blocked by **Keep this Mac visible** also have their hotkeys disabled.
Bindings are saved with your presets and included in preset export/import.

## Automatic Mac fallback

The public app uses an existing controller configuration if present. To set up
a new controller, [build from source](#build-from-source) with the ESP32 tab
enabled. Controller firmware 0.4.4 supports **ESP32 → Background checks → Silent HDMI**
to pause controller polling while HDMI is visible. See the
[controller guide](firmware/monitor-controller/README.md).

Leave **ESP32 → Control monitor through ESP32** on to prefer the controller.
After two failed network checks, OpenDDPM switches to DDC/CI over this Mac’s
display cable. The sidebar and menu show **Mac fallback**. Turn the setting
off to stay on Mac control without restarting the app.

OpenDDPM checks the controller’s cached status at startup, about every eight
seconds while unlocked, and before sending a preset or power command to ESP32.
It never repeats a dispatched command over the other connection. Authentication
and monitor identity errors require attention and do not trigger fallback.
When ESP32 returns, OpenDDPM syncs presets before handing control back.
Offline edits stay on the Mac if the controller’s copy has also changed.

Direct control needs a working DDC/CI connection to the configured monitor.
Some layouts disconnect the Mac, which can prevent verification or switching
back. **Keep this Mac visible** helps avoid that. The Mac cannot take over the
controller’s HDMI-CEC, Bluetooth wake or standalone Apple Home functions.

## Monitor support and switching behavior

The app is designed and hardware-tested with **Dell U4025QW**. Other
monitors may use different vendor-specific layout codes and are not yet supported
as validated models. Enable **DDC/CI** in the monitor's on-screen menu.

Each Mac has its own input assignment. OpenDDPM suggests the local connection
when reported by the monitor, but asks you to confirm the physical cable. Setup
does not switch the display. Preset export/import transfers layouts without
overwriting the second Mac's monitor/input setup.

Transitions wait for monitor readback instead of sleeping four seconds after every
write. A single coordinator owns all UI, hotkey and automation requests. A new
selection replaces the pending target; the current hardware operation finishes
before the next target is planned from actual state. Readiness checks and helper
calls share a 25-second budget for active monitor work. Monitor firmware and macOS display
rediscovery still determine the physical switching time.

The app distinguishes selected, applying, verified and unverified states.
A hidden Mac input is explicitly unverified. **Previous preset** prefers the
previous confirmed preset. After launch, or if that preset was deleted or is now
blocked, it selects the first other allowed preset in configuration order. With
two presets it toggles between them; before the first readback it selects the
first allowed preset. Presets that would hide this Mac are skipped while
**Keep this Mac visible** is enabled.

Preset commands and status refreshes check the live console session, so a missed
unlock notification does not leave control blocked until a restart. Commands
remain blocked while the Mac is asleep, locked, or in an inactive session.
Changing an input or split layout can briefly disconnect the Mac’s only display.
For a preset that keeps this Mac visible, the macOS unlock or session activation
event resumes the switch as soon as OpenDDPM confirms the session is active.
It checks the monitor’s response before continuing the same request. The
time spent waiting for unlock is separate from monitor work. Reconnection is
allowed for up to 60 seconds from the first local input or layout write, across
all steps of the preset. After that, unlock the Mac and select the preset again. OpenDDPM will plan the remaining steps from the
monitor’s current settings.

The local journal at `~/Library/Logs/OpenDDPM/transitions.jsonl` records request
IDs, the write plan, I/O timings, readback, session availability changes and
requests rejected because the session is unavailable; it rotates at 2 MB.

If you turn off **Keep this Mac visible**, an excluding preset prepares all writes
while retaining the local input, then hides this Mac with its final write. It
cannot promise readback or switching back over the now-hidden video connection.
Returning may require the monitor joystick or an independent USB control path.

## Build from source

Requirements: Xcode 26 or later with the macOS 26+ SDK. Built applications
run on macOS 13 or later; the glass indicator uses an older material fallback
before macOS 26.
The build has no package-manager or network dependencies. Native driver source
and its third-party license notices are included in this repository.

```sh
# Install Xcode 26 or later and select its command-line tools first.
git clone https://github.com/prBigBrother/OpenDDPM.git
cd OpenDDPM
./scripts/test.sh
./scripts/build.sh
./scripts/package.sh
```

ESP32 monitor, HomeKit pairing and Bluetooth wake settings are grouped in the
**ESP32** sidebar tab. Local builds include it by default. GitHub Actions builds
its distributable app without this tab, while preserving standard Mac-based
Apple Home support. To produce the same variant locally, use a separate output
directory:

```sh
ENABLE_ESP32_SETTINGS=0 BUILD_DIR="$PWD/build/no-esp32-settings" ./scripts/build.sh
```

`ENABLE_ESP32_SETTINGS=1` restores the tab. The flag hides its interface at
compile time; it does not remove ESP32 transport or Bluetooth wake support,
erase saved settings, or change an already configured controller. The two
variants share the same app identity and settings if installed for the same
macOS user.

When packaging a build for GitHub, set `REQUIRE_ESP32_SETTINGS=0` as well.
Packaging checks the built app's feature flag and fails if the tab was enabled.

Outputs:

- `build/OpenDDPM.app` — universal signed app; ad-hoc signing is the default
  unless a signing identity or an existing local development identity is configured.
- `dist/0.6.0/OpenDDPM-0.6.0-universal.dmg` — drag-to-Applications installer.
- `dist/0.6.0/OpenDDPM-0.6.0-universal.zip` — portable application bundle.
- `dist/0.6.0/SHA256SUMS.txt` — public asset checksums.
- `local/packages/0.6.0/` — packages built with the ESP32 settings tab enabled.

Set `VERSION=…` when building a new version. To sign with Developer ID, set
`SIGNING_IDENTITY="Developer ID Application: …"` before building; notarize the
result using your own Apple credentials. No signing credentials are in this repo.

For a read-only native-driver smoke test:

```sh
build/OpenDDPM.app/Contents/MacOS/OpenDDPM --diagnose
```

The GitHub Actions workflow builds both architectures and runs core and packet-validation tests.
Apple Silicon DDC control has been tested on a U4025QW. The Intel transport is
compiled and packaged, but has not yet been verified on physical Intel hardware.

## Configuration and privacy

Settings live at `~/Library/Application Support/OpenDDPM/configuration.json`.
Keep this file private. It can include controller credentials. With ESP32
monitor control enabled, OpenDDPM shares presets and the monitor serial with
the configured controller. Bluetooth wake assignments can also sync to it.

Use **Presets** and the actions menu next to **New preset** to export a JSON
file for another Mac. This build preserves preset names, identifiers, order,
layouts, inputs and hotkeys. It omits your monitor serial, controller credentials
and wake devices. Import replaces the preset list and hotkeys while preserving
the receiving Mac’s monitor setup. Export your current list first if you need
to keep it.

## License and credits

OpenDDPM is [MIT licensed](LICENSE). Native driver attribution and the upstream
MIT license are included under [Vendor/NativeDDC](Vendor/NativeDDC/NOTICE.md).
The generated icon's source and prompt are included under `assets/`.
OpenDDPM is independent software and is not affiliated with Dell.

## Apple Shortcuts and scripting

In **Settings → Presets**, choose **Set up Apple Shortcut…** for a preset. Use
its URL with the **URL** and **Open URLs** actions in Apple Shortcuts. URLs have
the form `openddpm://apply?id=PRESET-UUID`; they launch the app when needed.
`openddpm://previous` selects the previous confirmed preset. Opening a URL
acknowledges dispatch, not hardware verification.

With OpenDDPM running:

```sh
APP=/Applications/OpenDDPM.app/Contents/MacOS/OpenDDPM
"$APP" --list-presets
"$APP" --status
"$APP" --apply 'PRESET-UUID-OR-UNIQUE-NAME' --wait
"$APP" --previous --wait
```

`--wait` follows that exact request. Exit codes: 0 verified, 1 failed or unavailable,
3 sent but unverified (Mac hidden), 4 superseded by a newer request. A missing
`--wait` returns an accepted request ID immediately. `--status` requests fresh
readback; its `observedAt` field is absent when the state cannot be confirmed.

The API binds only to `127.0.0.1:57571`. Its bearer credential is stored with mode
0600 at `~/Library/Application Support/OpenDDPM/control.json`. Do not share or
commit that file. Commands: `GET /presets`, `GET /status`, `POST /apply` with
`{"preset":"UUID"}`, `GET /requests/UUID`, `POST /previous`, and `POST /refresh`.
`GET /power` reports `unknown` when a fresh power observation or the Mac session is unavailable.
`POST /power` accepts `{"active":true}` or `{"power":"standby"}` and returns HTTP 202
with a request ID. Poll its receipt for D6 verification. A quiet refresh with
`{"quiet":true}` uses the C3 observation and its original timestamp.
Request receipts retain the latest 100 requests for the current app session.

## Apple Home

Open **Configure OpenDDPM → Apple Home & Shortcuts → Install & start**. The optional
bridge uses an existing Node.js 22, 24 or 26 runtime and downloads pinned npm
dependencies. The native monitor app itself still needs no Node.js or Homebridge.

On iPhone, use **Home → + → Add Accessory** to scan the Monitor QR code displayed
in settings. Its inputs select whole OpenDDPM presets. Add the optional Scenes
QR code to expose one momentary switch per preset for scenes and automations.
HomeKit uses standard local HAP pairing. No pairing code is sent to a cloud
service. Pairing data stays in the local application support directory.

Monitor works independently of Scenes. For a Monitor-only installation, remove
Scenes in Apple Home and set `"publishScenes": false` in the local
`~/Library/Application Support/OpenDDPM/homekit/settings.json`, then restart the
HomeKit service. This preserves Monitor's identity and pairing; the Scenes QR
code is hidden and the Scenes bridge is no longer published. This preference
survives service reinstallations.

The bridge starts at login. **Stop** removes its login service but preserves
pairings. The Mac must be awake, OpenDDPM must be running, and its DDC control
channel must survive the selected layout when using native DDC. While ESP32 is active,
C3 verifies the monitor operation and the Mac reports its receipt. The optional
Mac TV exposes the first 98 presets as inputs. The Scenes bridge can expose
all 100 presets as switches.

HomeKit source and tests live in `homekit/`. To verify them with supported Node:

```sh
npm ci --prefix homekit --ignore-scripts
node --test homekit/bridge.test.mjs
```
