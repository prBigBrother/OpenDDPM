# ESP32 monitor controller

## Current local release 0.4.4 (2026-11-17)

The current C3 SuperMini controller uses GPIO4 SDA, GPIO5 SCL and GPIO10 CEC.
The S3 in the November 17 setup is a separate passive analyzer. Do not flash
it with the controller image. Verify the USB serial/chip before updating.
C3 updates use the existing partition table and write only the app at 0x20000;
Wi-Fi, API token, presets, HomeKit and BLE bonds are preserved. Recovery dumps
are private files under `local/`, never distributable firmware.

The shared transport requires 20 ms uninterrupted idle before every transfer.
After 100 ms without access, a known STOP plus 5 ms idle permits dense-source
access: the captured PS5 stream can leave only 11.27 ms between transactions.
UNKNOWN attachment still requires 100 ms idle; a known unfinished START cannot
be overridden by timeout. Hardware arbitration and final START checks remain
active; faults release pads without bus-clear clocks. This admission policy
cannot reserve the bus against an external controller starting later.

Authenticated `GET /api/v1/hdmi/silent` returns
`{"ok":true,"version":1,"enabled":false,"active":false}`.
`PUT` accepts exactly `{"version":1,"enabled":true}` (or false), commits NVS
before publishing success, and returns the confirmed state. Fresh configuration
defaults off. `active` means background state polling is suppressed because a
verified HDMI layout is visible. Presets/manual controls still execute and
verify; CEC and pairing are unaffected. External OSD changes may not appear in
cached HomeKit state while Silent HDMI is active. Full diagnostic DDC pause is
separate and volatile.

The release profile disables SCL mirror, fresh-STOP bench access and VCP stage
test flags. GPIO6 is not a release diagnostic output.

The shared monitor code resides in `shared/`. Both controller projects use its
CMake source list. Older development tools can still resolve the previous source
paths through relative symlinks. The C3 reports its monitor task's cumulative
CPU time in microseconds modulo 2³² alongside the sample time in microseconds.
Use deltas over short intervals to compare load across inputs.

## Historical S3 setup and protocol details

The selected S3 N16R8 runs the combined controller for a Dell U4025QW:
HDMI DDC/CI, an authenticated local API, persistent ordered presets, native HomeKit,
and a BLE HID keyboard service. The Mac selects this transport in OpenDDPM
Setup. DDC controls and whole-preset execution then run on ESP32; resolution,
refresh rate and the Mac's HDR preference remain macOS functions.

Testing showed three automatic two-Mac reconnects after ESP32 restart without new
pairing, plus both peers ready after user-confirmed Mac sleep/wake cycles.
Physical waking specifically by BLE key reports remains a separate test.
Apple Home commissioning and Mac Bluetooth pairing require the owner.
Console network wake has been removed. HDMI presets continue to control the
monitor. Experimental HDMI-CEC wake/standby follows monitor power and visible HDMI inputs, uses GPIO10. The current powered bench setup uses direct GPIO10 → HDMI13, with LV3/HV3 disconnected. PS5 wake and standby were physically confirmed for preset and monitor-power changes. Fresh firmware configuration defaults CEC off.

## Historical ESP32-S3 wiring

| HDMI breakout | Converter | ESP32-S3 |
|---|---|---|
| 15 · SCL | HV1 ↔ LV1 | GPIO9 |
| 16 · SDA | HV2 ↔ LV2 | GPIO8 |
| 17 · GND | GND | GND |
| 13 · CEC | Bypassed; L3/H3 disconnected | GPIO10, powered bench test |
| — | HV | USB-derived 4.9 V |
| — | LV | 3V3 |

HDMI 18 stays continuous PS5–Dell and has no branch to ESP32 power.
The existing DDC converter is the owner's MOSFET module with 10 kΩ pull-ups.
CEC bypasses channel 3. Reusing that channel would need resistor changes; do not
connect an unmodified HV3 to HDMI pin 13 while common HV is powered from 5 V.
Keep ESP32 powered while the signal branch is connected. Disconnect the
13/15/16 signal branches before removing ESP32 USB power.

`read-probe/main/shared_bus.c` is an ESP32-S3 / ESP-IDF 5.5.1 register backend.
It enables hardware arbitration, releases outputs between transactions,
never sends bus-clear clocks and never forces STOP after arbitration loss.
An ordinary owned NACK can finish with STOP. A lost-arbitration/timeout fault
releases the pads; bounded read retries reset only the local peripheral.
EDID uses 16-byte windows, not a 128-byte bus hold. Unknown attachment state
can synchronize after 5 ms of uninterrupted HIGH; a known START without STOP
stays busy. This heuristic does not establish compatibility with a foreign
controller paused HIGH indefinitely. Waveform/collision and long-run HDMI
coexistence validation remain incomplete; two early long-EDID tests caused
brief picture loss. The owner authorized continued active work.

## Historical ESP32-S3 build and provisioning

Use ESP-IDF **5.5.1**, target `esp32s3`. The selected `homekit-controller`
application uses HomeSpan **2.1.8** and Arduino-ESP32 **3.3.2** as IDF
components. The configuration uses 16 MB flash, octal 8 MB PSRAM,
DIO 40 MHz, three BLE connections and up to 100 stored preset inputs.
Resource/stability measurements below cover the owner's seven presets.
The earlier `controller` application remains the ESP-Matter **1.5.1** prototype;
its light endpoints do not implement the requested Television interface.

On a new controller, run from the repository root:

```sh
python3 scripts/configure-esp32-controller.py
```

It prompts for Wi-Fi credentials, generates a unique API token, HomeKit setup
identity and legacy Matter commissioning data, and writes ignored mode-0600 JSON/header files under
`local/esp32-monitor-2026-11-13/`. It refuses to replace existing credentials.
`--refresh-header` preserves existing credentials and rebuilds the header;
an older JSON is extended with missing HomeKit setup fields once.
Do not publish these files, onboarding codes or firmware containing them.
An alternate directory can be passed as
`idf.py -DOPENDDPM_PRIVATE_CONFIG_DIR=/absolute/private/directory build`.

Prepare pinned sources from the repository root, then source IDF's `export.sh`:

```sh
python3 scripts/bootstrap-homekit-controller.py
cd firmware/monitor-controller/homekit-controller
idf.py build
cd build
python -m esptool --chip esp32s3 --port /dev/cu.usbmodem2101 -b 460800 \
  --before usb_reset --after hard_reset write_flash @flash_args
```

Use the actual port on another machine. The full command above is for initial
provisioning. For routine updates, back up flash and verify the installed partition
table/active slot, then write **only the application image** to that slot. Do not
rewrite the partition table or OTA data on an existing controller.
**Do not erase flash/NVS for routine updates**: HomeKit pairings,
Wi-Fi credentials, Bluetooth bonds and preset identities must survive.
The dedicated 1 MB `storage` NVS partition holds presets;
HomeKit/BLE/Wi-Fi keep their own data in `nvs`. Old Matter data is left intact
when migrating. Two OTA slots are reserved, but
OTA upload/rollback is not implemented in this controller yet.

Preset documents use a bounded 64 KiB NVS blob (`document_v2`). The old string
key is migrated without deletion on boot, retaining revision and input IDs.
Endpoint tombstones remain bounded by the document size and endpoint range;
exhaustion is reported instead of recycling HomeKit identities silently.

The bootstrap script checks the archive SHA-256 hashes and retains upstream
MIT/LGPL license files. Its small adapters expose HomeSpan read failures as
HAP status errors, allow the Television SleepDiscoveryMode/InputSourceType
characteristics, and expose IDF mDNS to the Arduino component. The application
selects only its required Arduino libraries; upstream's unrelated registry
dependencies are disabled. Downloaded sources/build artifacts stay in ignored
directories. This experiment is not an Apple-certified accessory.

## Primary ESP32-C3 build and USB diagnostics

The `usb14` controller suppresses background State/EDID/VCP polling while a
physically confirmed, powered-on layout includes HDMI. HomeKit retains that
confirmed state instead of making the accessory unavailable after 12 seconds.
Explicit presets, power commands and diagnostic reads still use the DDC bus;
pending/new input generations and failed mutations cannot claim success from
the old snapshot. The cache is not persisted across reboot. Monitor-button or
other external changes are not automatically detected while HDMI is quiet.
An explicit command reads the monitor again, and leaving HDMI restores normal
background polling. Diagnostic DDC pause still blocks commands and HomeKit.

Status exposes `backgroundDDCQuiet`; DDC diagnostics exposes `backgroundQuiet`
and `invalidVcpReplies` separately from transport counters. A transport `ok`
does not imply a valid DDC/CI payload. Input/layout SETs have a 1000 ms settle
gap; confirmation retries use 200 ms gaps, and initial state reads retry within
a bounded 4-second window before any SET. These reduce polling during monitor
transitions but do not promise glitch-free HDMI during an explicit command.

Shared-bus investigation (`usb15`/`usb16`): NACK handling now waits for the
hardware-generated STOP instead of injecting a second STOP. Observed foreign
START/STOP events restart the idle guard, including when both GPIO samples
are HIGH. Rearm leaves the peripheral observing the bus when no hardware fault
was latched (BUS_BUSY/invalid DDC payload alone are not reasons to reset it).
DDC diagnostics includes the last eight transport failures with raw interrupts,
hardware status, command completion mask and receive byte count. This is a
register journal, not a waveform capture or proof of lossless arbitration.

For isolated bench reads, authenticated `POST /api/v1/ddc` accepts operation
`diagnostic_vcp_read`, a request UUID, previously validated monitor serial and
register `0x60`, `0xe8`, `0xe9` or `0xd6`. It performs fresh VCP reads at `0x37`
without checking EDID at `0x50`; replies explicitly mark `identityFromCache`.
It cannot write or change presets, requires an identity validated this boot,
and obeys global DDC pause. Ordinary reads and all write verification retain
their identity checks. This separates EDID traffic from DDC/CI for diagnosis;
it does not enable background polling or claim to fix shared-bus coexistence.

The primary C3 profile uses the HomeKit/API/BLE/preset application with 4 MiB
flash and no PSRAM. Its network name is `openddpm-c3.local`, HomeKit/BLE name
is `OpenDDPM C3`, and provisioning remains private. Silent HDMI remains the
owner-selected workaround for PS5 picture dropouts with background polling.
DDC is assigned to GPIO4/SDA and GPIO5/SCL, CEC to GPIO10. RGB is disabled
because the C3 board's LED hardware has not been identified.

Use an independent build directory **and** sdkconfig file. Do not run
`set-target` in the existing S3 build directory. From `homekit-controller`,
with IDF 5.5.1 exported:

```sh
idf.py -B /absolute/private/c3-build \
  -DIDF_TARGET=esp32c3 \
  -DSDKCONFIG=/absolute/private/c3-sdkconfig \
  -DSDKCONFIG_DEFAULTS=sdkconfig.defaults.c3 \
  -DOPENDDPM_PRIVATE_CONFIG_DIR=/absolute/private/c3-provisioning build
```

The standalone defaults select `partitions.c3.csv`: one 3 MiB application
slot, 64 KiB main NVS and 256 KiB preset storage. OTA upload/rollback remains
unimplemented. The C3 profile optimizes for size, reduces Wi-Fi buffer counts
and places Wi-Fi speed-optimized functions in flash to preserve heap. It
uses smaller NimBLE buffer pools and measured main/HTTP stack sizes, retaining
three BLE connection slots and the existing preset limit. Starting with `usb9`,
this SuperMini profile caps Wi-Fi TX power at 8.5 dBm before each connection
attempt; this restored auth/association on the tested board in USB-only use.
USB HomeKit/API and
pairing persistence have been checked with seven preset inputs. On `usb8`,
both Macs restored encrypted, bonded, subscribed HID links after three
consecutive resets without a recovery helper or new pairing. The owner also
confirmed one successful BLE wake of the Thunderbolt Mac after selecting
Sleep with its lid open. Physical DDC discovery and VCP reads passed; the
owner confirmed a preset change. On `usb10`, CEC GPIO10 address polling
found source 4 after reseating its loose wire. CEC wake from PS5 Rest Mode
was confirmed by the owner, who also reported periodic HDMI picture loss.
`usb11` adds a temporary DDC isolation gate. A repeated 25-second DDC on/off
comparison did not reproduce picture loss, so its cause remains unresolved.
CEC Standby was also physically confirmed, the original monitor preset was
restored, and normal DDC/CEC operation resumed. Waking the other Mac and
sustained operation remain separate tests.

First provisioning requires a verified backup of the actual C3 and an
explicitly prepared initial NVS/storage image. The selected device's private
test artifacts are under `local/c3-usb-test-2026-11-16/`. Never copy the S3
flash/NVS to C3 or erase the S3 for this test. Routine C3 application updates
write only the app at `0x20000` and preserve its own NVS/storage.


## Local API

Origin: `http://openddpm-esp32.local`. All routes require
`Authorization: Bearer <per-controller-token>`. HTTP is for the local experiment;
its bearer token is not encrypted in transit. The app refuses redirects and
never falls back to Mac DDC/native brightness on an ESP32 failure.

| Method/path | Purpose |
|---|---|
| POST `/api/v1/ddc` | `version:1`, UUID `requestID`, `operation:list/read/write`; read/write use EDID `serial` and integer `register`, writes add integer `value` |
| GET `/api/v1/presets` | Canonical ordered presets, serial, revision and stable input IDs (legacy field name `endpoint`) |
| PUT `/api/v1/presets` | UUID `requestID`, `version:1`, `expectedRevision`, `serial`, ordered `presets`; optional `wakeInputs` mapping and `wakeEnabled` flag |
| POST `/api/v1/presets/apply` | UUID `requestID`, `version:1`, `serial`, and either `presetID` or a numeric `target` object |
| GET `/api/v1/requests?id=UUID` | Poll an accepted asynchronous command; `queued` is not physical confirmation |
| POST `/api/v1/requests/cancel?id=UUID` | Supersede only that command's input generation; does not cancel a newer command |
| GET `/api/v1/observation` | Last verified layout, inputs, D6, age in milliseconds and input epoch. Reading this endpoint performs no DDC transaction. A stale snapshot stays available only during active Silent HDMI. |
| GET `/api/v1/status` | Firmware/build identity, reset reason, uptime, current/minimum/largest-block internal memory, PSRAM, input generation, transition and HomeKit state |
| POST `/api/v1/hdmi/cec/probe` | Empty body; authenticated address polling only, never sends power opcodes; 202 queues a probe, 409 when disabled or an intent is pending |
| GET `/api/v1/homekit/pairing` | Native HomeKit `X-HM://` QR payload, manual setup code, accessory ID and pairing state |
| GET `/api/v1/homekit/model` | Television/input metadata; actual encrypted HAP database is served separately on TCP 5556 |
| GET `/api/status` | BLE readiness, bonded/connected identities and wake sequence counters |
| POST `/api/wake?id=N&generation=G` | Queue a wake for the exact ready BLE connection generation |
| POST `/api/v1/wake/pairing` | Allow new keyboard bonds for two minutes |

CEC probe results appear in GET `/api/v1/hdmi/cec`: `source_found` confirms
one responding source; `no_source`, `multiple_sources`, `address_in_use` and
`bus_unavailable` distinguish unsuccessful discovery. `busHigh` is the GPIO's
instantaneous logical level, not a voltage measurement; `lastTxResult` reports
the last wire-engine result. Polls can acknowledge an address without waking
or sleeping its device. A probe does not overwrite queued monitor power intent.

GET/PUT `/api/v1/diagnostics/ddc` provides a volatile DDC isolation gate for
shared-HDMI diagnosis. PUT accepts exactly `{"version":1,"paused":true|false}`;
it rejects changes during a monitor transition. A running transfer may finish,
then new identity/VCP/preset jobs fail with `ddc_paused` before bus access.
Stored presets, status and CEC remain accessible. `ddcPaused` is also exposed
in status. The gate resets to false on boot; HomeKit telemetry becomes
unavailable while DDC is paused. Resume DDC before normal monitor control.
From `usb12`, this diagnostic reply also exposes GPIO numbers, instantaneous
SDA/SCL levels, hardware busy state and per-result transfer-attempt counts.
Reading it never clears hardware flags, resets the peripheral or drives a line.
The counts describe calls, including attempts refused before START, not the
number of packets physically transmitted. Fields are sampled independently;
pause DDC and allow an in-flight job to finish for a stable snapshot.

In the ESP32 profile, OpenDDPM selects a stored `presetID`; it sends no
transition plan or DDC preflight/readback commands. The controller resolves
that ID, performs the complete transition, verifies the monitor and queues
Wake. The completed receipt includes `state` (`layout`, `main`, `secondary`,
`power`), so the client displays the controller's observed result. Configure
and synchronize presets before selecting them. `target` remains available
for explicit diagnostics, not the application's preset-selection path.
Once accepted, a preset continues without its HTTP client. Closing OpenDDPM,
locking/sleeping the Mac or losing receipt polling does not cancel it. A
new accepted input/power intent can supersede it on the ESP32. Selection of
new presets in the Mac app still requires an available session.

Send `Prefer: respond-async` on preset apply and DDC power writes (`0xD6`).
Power receipts have a 40-second deadline: this monitor has taken about 27
seconds to report OFF. Power verification requires matching readbacks over
at least 500 ms, after a 350 ms settling interval. A transient echo is not
completion. Legacy synchronous DDC requests retain their five-second limit;
use asynchronous power writes for reliable confirmation of slow transitions.
A `202` reply accepts work; poll
until `queued` is absent and require `ok:true, verified:true`. Reusing a UUID
with different content is rejected. Receipts are bounded RAM state, not durable
across reboot. Power-client failures can cancel their exact UUID. Preset polling failures
do not cancel autonomous execution. Legacy synchronous commands use a maximum of three separate HTTP
tasks, leaving the server available for status, polling and cancellation.
HomeKit actions also enqueue work and expose unavailable status until a fresh
observation for the current input generation exists.

The ESP32 is the sole automatic Wake owner for its configured inputs. Observing
Macs do not send duplicate Wake to that same controller. Explicit power-on
verifies D6 and stable inputs before Wake; an unreadable D6 is unknown, not ON.
Manual Wake remains available. Automatic Wake after an external OSD-only change
is not implemented by the controller.

Preset rows contain UUID `id`, UTF-8 `name` (1–256 bytes), numeric `layout`,
`main`, `secondary`. Inputs: DP=15, HDMI=17, Thunderbolt=25. Layouts:
full=0, equal=36, large-left=42, large-right=41, small-PIP=33, large-PIP=34.
Split inputs must differ. Responses add a stable `endpoint` >=3.
`wakeInputs` maps `dp`/`hdmi`/`thunderbolt` to bonded BLE identity addresses.
Omitting it preserves existing assignments; `{}` clears them.

A stale preset revision is rejected with HTTP 409. The app preserves pending
local edits and offers an explicit reload; it does not overwrite another Mac's
list. Keyboard shortcuts/input assignment remain local to each Mac. UUIDs and
endpoint IDs survive rename/reorder/reboot; deleted IDs are retained as
tombstones and are not reassigned to another preset.

One bounded owner queue serializes all monitor traffic. Whole preset plans
run as one job and verify actual readback. Every SET is transmitted once;
missing acknowledgement is investigated through reads. Recent mutating UUIDs
and replies are cached in RAM (20 entries), with payload conflict rejection.
This cache is not a persistent exactly-once ledger. No unfinished action is
replayed at boot. Raw write acknowledgement alone is not value verification.

## HomeKit and wake behavior

The S3 runs one standalone HAP Television accessory in category 31. Each
preset is a linked InputSource; selecting it runs the entire preset through
the same owner queue used by OpenDDPM. UUID-derived identifiers and service
IIDs survive rename/reorder. DisplayOrder follows the canonical preset order;
creation/deletion rebuilds the HAP database and increments its configuration
number. ActiveIdentifier reflects fresh observed monitor state, with errors
for unavailable/transitioning state. Active controls power (VCP D6=1/4).
The Mac application is not needed for HomeKit control after setup.

Open **Apple Home** in OpenDDPM, or **Setup → Add ESP32 to Apple Home**, for
the native HomeKit QR. Remove the old Matter accessory from Apple Home and
add this new HAP accessory once. The old Matter QR is not the HomeKit QR.
BOOT no longer opens a Matter commissioning window in this firmware.
There is no automatic factory reset or pairing erase during migration.

Matter has a [Video Player application and Media Input cluster](https://project-chip.github.io/connectedhomeip-doc/examples/tv-app/README.html).
That is the protocol-level analogue, not evidence that Apple Home renders
the same input picker. The owner selected HAP to reproduce OpenDDPM's existing
Television UI; this build contains no Matter stack.

The HID keyboard uses one native NimBLE stack alongside HomeSpan Wi-Fi. Its
name is **OpenDDPM Wake**. Open its two-minute pairing window in Setup, pair it
in macOS Bluetooth settings, then assign each input's Mac identity. A wake is
five Shift press/release pairs, only on encrypted bonded subscribed links.
Generation checks prevent a disconnected slot being reused as the wake target.
BLE stack notification success is not proof that a sleeping Mac woke.
The older separate `bt-wakeup` firmware remains available and existing app
configuration for that board is preserved.

Wake assignments are keyed by physical input: in the current setup DP is
MacBook Pro, Thunderbolt is another Mac, and HDMI is PS5 (no BLE assignment).
The controller validates the preset/monitor identity, applies monitor changes,
then requires two complete target-matching snapshots spanning at least 200 ms
before it queues BLE Wake. An unavailable BLE target
produces a wake warning without claiming delivery. Saved peers get the old
bt-wakeup reconnect policy: advertising refresh every 30 seconds while a peer
is missing, a 200 ms restart pause, and no interruption of established links.
Outside explicit pairing, advertisements accept saved identities only.

The 50:50 layout submits one parallel BLE group: both different assigned Macs
receive five Shift press/release pairs in the same host ticks (~2.1 seconds
for the group). Other two-input layouts remain sequential. Duplicate addresses
are removed. Each target has its own generation/readiness checks and delivery
counters; one failed link does not stop the other. A newer accepted input intent
cancels older pending/active preset wake and releases any held Shift. Retries
of an already registered UUID do not create a new input intent.

Preset layout and input writes wait 1,000 ms before readback. Power verification waits 350 ms; the backend's
60 ms post-SET and 50+50 ms GET processing gaps remain. Intermediate commands
still get register readback, while the last write is checked by the final
whole-state confirmation instead of a redundant per-register read. Every SET
is sent once. State mismatch/read failure resets final confirmation.
The authenticated apply response includes monotonic timing diagnostics, and
BLE status includes per-target first-press/last-release times.


## On-board RGB indicator

The HomeKit firmware drives the large WS2812 on GPIO48 at deliberately low
brightness. The separate small red power LED is wired to power and stays on.

| RGB indication | Meaning |
|---|---|
| Dim steady green | Wi-Fi associated and HomeKit paired; not a claim of an active Home app session |
| Dim steady purple | Wi-Fi associated, HomeKit not paired |
| Dim red pulse every two seconds | Wi-Fi disconnected/starting |
| Yellow flash, 180 ms | A DDC/CI SET transaction was actually sent successfully |
| Cyan flash, 180 ms per press | A BLE Wake Shift-press notification was accepted by the BLE stack |

Idle channels are 2/255 (<1% scale); activity channels are 8/255 (~3% scale).
Background DDC reads and an already-matching no-op preset do not flash yellow.
Yellow is transmission acknowledgement, not value verification; cyan is stack
delivery, not proof that the Mac woke. Overlapping activity is serialized with
a short dark gap; bursts can coalesce. Only the dedicated RGB task touches
RMT. DDC/BLE tasks post nonblocking notifications and keep their original timing.
The authenticated status API includes indicator output/counters for diagnosis.

## Validation

`scripts/test.sh` runs existing app regression tests plus remote transport,
identity/reply/authentication validation, native-brightness bypass, hidden
input verification, preset schema/revision checks, DDC packet tests,
bus event policy and 1,521 planner state transitions.
These do not simulate electrical arbitration or sleeping device behavior.

Explicit opt-in hardware helpers are `scripts/ESP32HardwareCheck.swift`
(brightness/preset execution and restoration using the production engine) and
`scripts/ESP32PresetHardwareCheck.swift` (reversible preset CRUD/order/CAS and
stable endpoint checks). They are never run by the ordinary test suite.
`scripts/ESP32HomeKitHardwareCheck.cjs --allow-write` additionally performs
real temporary HAP pairing, encrypted service/input checks, reversible preset
CRUD and input selection, physical readback/restoration and removal of only
the test controller. Its development client is `hap-controller@0.10.2`,
installed under ignored `local/homekit-check`; it is not a runtime dependency
of OpenDDPM or the S3. Owner Apple Home rendering and physical BLE wake still
require separate confirmation.

The explicit `scripts/ESP32ParallelWakeHardwareCheck.py --private-config
<private-json> --allow-write` checks live two-Mac 50:50 timing, per-target
press/releases, final-confirmation ordering and original-state restoration.
It requires both peers to be ready and an active monitor. It is excluded from
the ordinary test suite and writes evidence only to the private directory.
