# Dedicated ESP32-S3 DDC analyzer

This is a separate USB instrument. The active ESP32-C3 remains the monitor
controller. The analyzer does not initialize Wi-Fi/Bluetooth, access NVS, or
send I2C/CEC commands. Samples are acquired by LCD_CAM/GDMA into PSRAM and
downloaded after acquisition, with a CRC32 and actual sample rate.

## Reliable USB sessions (0.2.1)

Use `scripts/s3_ddc_analyzer.py` / `scripts/s3_ddc_series.py` or import
`open_analyzer` from the former. On the tested Mac, ordinary pyserial opening
with DTR=false and RTS=false still caused a USB reset on every open: 20/20
boots had different bootNonce values. `AnalyzerSerial` suppresses the two
modem-control ioctls entirely and disables HUPCL. Do not replace it with
ordinary `serial.Serial` in diagnostic scripts; reserve reset-capable tools
for deliberate flashing/reset actions.

The instrument reports `bootNonce`, `uptimeMs`, `resetReason`, `captures`,
`usbRecoveries`, and `txTimeouts`. USB queue acceptance is not treated as
delivery: transfers have a total deadline and TX-completion checks. An idle
delivery probe uses blank protocol lines (ignored by the host); on failure
the command task detaches/reinitializes USB after capture cleanup. It does
not drive SDA/SCL or reset C3. Recovery stops probing an absent idle client
until another command. Capture waits are bounded; an unrecoverable HAL wait
restarts the analyzer. `usb_reconnect` acknowledges `reconnecting` before
detaching. This explicit command is only for recovery tests.

After flashing on this host, esptool's final hard-reset did not consistently
start a responsive application. A deliberate extra USB reset started it;
ordinary subsequent connections use the non-resetting client. Do not infer
an application boot from successful flash verification alone.

For shorter gaps between recordings use `--rle`, or the persistent series:

```sh
python scripts/s3_ddc_series.py --output local/ddc-series-unique --windows 6
```

Firmware compresses equal consecutive samples into little-endian uint32
length + uint8 sample runs only if smaller than raw. The wire header gives
`encoding` and `bytes`; `crc32` always covers the full uncompressed samples.
Host `.bin` files remain raw one-byte-per-sample data for existing decoders.
This reduces download gaps, but does not make acquisition continuous. Keep
the actual timestamps and do not infer traffic during the gaps.

## Board identity and wiring

Set `OPENDDPM_S3_SERIAL` to your analyzer’s USB serial before capture.
Check that the selected board is the ESP32-S3 analyzer. The separate
ESP32-C3 is the active controller.

| Analyzer pin | Connection | Capture bit |
|---|---|---|
| GPIO8, input, no pulls | Converter L2 / C3 GPIO4 / SDA | 0 |
| GPIO9, input, no pulls | Converter L1 / C3 GPIO5 / SCL | 1 |
| GPIO10, input, no pulls | Optional C3 GPIO6 SCL-output mirror with diagnostic usb17 | 2 |
| GND | Common C3 / converter ground | — |
| USB | Mac, power and data | — |

Use only the **3.3 V low side**. Do not connect GPIOs to HV/H1/H2/HDMI 5 V.
Do not join the boards' 5 V or 3V3 supply rails. GPIO16 is a sampling-clock
output used internally through the GPIO matrix; **leave it unconnected**.
GPIO18 is a 100 kHz self-test output only during a self-test; **leave it
unconnected**. GPIO8/9/10 remain inputs during self-tests as well.

### C3 usb17 hardware SCL mirror

Build the HomeKit C3 profile with `-DOPENDDPM_C3_SCL_MIRROR=ON` to select
version `0.4.2-c3-usb17`. The option is OFF by default and rejected for other
targets. It fans out I2C0's SCL **output** through the hardware GPIO matrix to
**C3 GPIO6 → S3 GPIO10**. This is a separate 3.3 V push-pull diagnostic lead,
not a connection to DDC. **C3 GPIO10 remains CEC**; do not confuse the boards.
No converter or additional pull-up is used on this lead. Connect with boards
unpowered and restore their USB supplies afterward; account for HDMI backfeed
when powering down. Existing SDA/SCL/common-ground connections remain as above.

During a transfer channel 2 follows the raw peripheral SCL output (LOW/drive,
HIGH/release request); it does not sample the shared GPIO5 bus voltage. Outside
transfers it is forced HIGH, including local peripheral rearm. Attach/release
uses software calls, so the transition boundaries are not a zero-latency trace
of the bus pad's output-enable. This lead also does not measure analog edges
or separately identify PS5 versus monitor pull-downs. Validate the mirror on
a clean transfer after wiring before interpreting conflicts.

The passive `/api/v1/diagnostics/ddc` response reports `sclMirrorGPIO` (-1 if
disabled), `sclMirrorHigh` and `sclMirrorRouted` (usually false between transfers).
Use ordinary untriggered captures with this wire; `marker-rising` now means
an SCL edge, not a distinct transaction-start marker. Existing `.bin` files
already include channel 2, so the S3 firmware needs no update.

### C3 usb18 experimental access window

`-DOPENDDPM_C3_FRESH_STOP_ACCESS=ON` selects usb18. Keep the mirror option ON
for independent measurement. Both options default OFF and are C3-only.
Each transfer waits for a freshly observed foreign STOP, then at least 20 us
of idle levels. It must start within 200 us of the observed STOP. A sampling
gap over 50 us or coalesced START/STOP cannot create a fresh window. The final
window/bus check and hardware START are protected against task switching;
an electrical race with another controller is still subject to arbitration.
If no traffic occurs, 100 ms of continuous idle permits a silent-bus fallback,
including when PS5 sleeps. A known START without STOP cannot use that fallback.
The overall bus-wait deadline remains 300 ms, bounded by the caller's budget.

Diagnostic fields: `accessStrategy`, `freshStopStarts`, `silentBusStarts`,
`expiredAccessWindows`, `lastStopToStartUs`. Counts describe actual local
starts; the last delay is measured from observed STOP to the final start
check, and is zero for fallback. Compare with the independent S3 timing.
This strategy schedules access; it does not guarantee protection from an
unscheduled foreign START, disable explicit reads, or change DDC clock speed.
The existing HDMI quiet setting remains separate. No preset/CEC change is
needed to test it with `diagnostic_vcp_read` and the analyzer.

## Capture

Run from the repository root with Python and `pyserial` installed (the pinned
ESP-IDF Python environment already has it):

```sh
python scripts/s3_ddc_analyzer.py info
python scripts/s3_ddc_analyzer.py selftest --samples 1000000 --rate 2000000
python scripts/s3_ddc_analyzer.py capture --samples 4000000 --rate 2000000 --output local/ddc-capture
```

The last command records two seconds. It prints `ARMED` once acquisition has
started. For a later optional marker wire, use `--trigger marker-rising`.
`--trigger sda-falling` is also available, but interrupt latency means the
initial START edge itself may be absent. There is no pre-trigger buffer.
Untriggered capture, followed by a controlled C3 read, is the initial bench
workflow. Unconnected inputs may float; don't interpret marker bit 2 until wired.

Supported rates are 1, 2 and 5 MS/s. The maximum buffer is 4,000,000 samples;
counts must be multiples of 32. A missing trigger times out after 10 seconds.
Repeated captures are separate windows, not a gapless continuous stream.

Outputs are `.bin` (one byte per sample, eight bits/channels) and `.json`
(actual rate, sample count, CRC and pin mapping). In PulseView import **raw
binary logic data**, 8 channels, with the rate from JSON. Select I2C decoder,
SDA = channel 0 and SCL = channel 1. Channels 3–7 are constant zero.

For a local decoder and waveform plot:

```sh
python scripts/ddc_decode_capture.py local/ddc-capture.bin
python tests/ddc_capture_decode_test.py
# matplotlib/numpy required; choose captures containing a malformed read:
python scripts/plot_ddc_capture.py local/ddc-probe-03.bin local/ddc-probe-16.bin --output local/ddc-conflicts.png
```

The decoder preserves byte ACKs, START/STOP boundaries and sample indexes.
It flags simultaneous sampled SDA/SCL transitions and incomplete frames.
The plot's expected PS5 request time is extrapolated from earlier HDCP polls,
not separately measured. Shared wire levels alone cannot identify every
individual output driver or measure analog signal quality.

The `selftest` command temporarily maps both first channels to the on-board
100 kHz PWM on GPIO18. It verifies CRC, matching channels, period lengths and
continuity across DMA descriptors. This validates digital acquisition and USB
transfer, **not** external GPIO8/9 wiring, voltage thresholds, analog rise time,
the PS5/C3 arbitration behavior or the eventual DDC diagnosis.

## Build and preservation

ESP-IDF 5.5.1. The capture HAL is
[`ok-home/logic_analyzer`](https://github.com/ok-home/logic_analyzer), pinned at
`c76b900b84594ba048346bd5c87a3466fedade98`, cloned under
`local/s3-ddc-analyzer-2026-11-16/upstream`. Only its HAL is enabled; the
upstream example's pin generators, CLI, Wi-Fi and web server are not used.
Our wrapper owns all input modes and restricts capture pins and parameters.

```sh
idf.py -C firmware/monitor-controller/ddc-analyzer \
  -B /private/tmp/openddpm-s3-analyzer-build \
  -DIDF_TARGET=esp32s3 \
  -DSDKCONFIG=/private/tmp/openddpm-s3-analyzer-sdkconfig build
```

A complete 16 MB backup was made before flashing, in the gitignored private
directory `local/s3-ddc-analyzer-2026-11-16/`. It contains credentials/keys;
do not publish it. `manifest.json` records its SHA256, board identity, app
SHA256 and upstream revision. The existing partition table matched the build.
OTA sequence 1 selected OTA0 at `0x20000`; only that app was written. Existing
bootloader, partitions, NVS, OTA metadata, storage and OTA1 were preserved.
Recheck selected OTA slot and board identity before a future flash or restore.
The active C3 was not flashed or restarted in this operation.
# usb19: раздельные стадии GET

Диагностическая опция C3 `OPENDDPM_C3_VCP_STAGES=ON` включает операции
`diagnostic_vcp_request` и `diagnostic_vcp_reply` в существующем авторизованном
POST `/api/v1/ddc`. Нужны обычные `version`, уникальный `requestID`, `serial`
ранее распознанного монитора и `register: 96` (0x60); остальные регистры
не разрешены. Опция по умолчанию выключена.

Каждое действие выполняет ровно один transfer: только GET WRITE на 0x37
или только READ 11 байт с 0x37. Ни EDID, ни SET, ни автоматических повторов
нет. Общая пауза DDC действует и на эти операции. Ответ `request_only`
подтверждает транспорт, а не результат чтения; `reply_only` проверяет
структуру/checksum, но возвращает `freshnessVerified: false`, поскольку
сам по себе не доказывает связь ответа с конкретным GET.

Для изоляции держать C3 на паузе между запросами, запускать только одно
действие в записываемом окне S3, затем возвращать паузу. Сверять прирост
attempts=1 и направление единственного обмена 0x37. Визуальный результат
владелец подтверждает отдельно от успешного API-ответа.

## Camera correlation (2026-11-17 bench)

`scripts/ddc_camera_monitor.py` uses FFmpeg AVFoundation and the physical
`Insta360 Link 2C` camera, without audio. Python needs NumPy and Pillow.
The loss detector is calibrated for the fixed red PS5 home screen and the
current framing; review saved candidate frames before calling a detection
an actual image loss. It is not appropriate for arbitrary gameplay.

`scripts/ddc_camera_experiment.py` coordinates camera/S3 readiness before
issuing a bounded sequence of authenticated C3 diagnostic requests. It uses
this bench's gitignored `local/c3-usb-test-2026-11-16/controller-private.json`
for the IP/token and the known monitor serial. It sends no SET, CEC or layout
commands. Example, from the repository root with the camera Python environment:

```sh
python scripts/ddc_camera_experiment.py \
  --output local/camera-ddc-2026-11-17/unique-session \
  --mode guarded_read --phase-seconds 180 --interval 4.4
```

Modes: `none` (full-pause passive baseline), `quiet` (no test requests, normal
command availability with HDMI quiet mode), `request`, `reply`, `read`,
`invalid_request` (GET with one checksum bit flipped), `guarded_read`.
The last two require the corresponding bench C3 firmware. usb23 guarded
GET and reply each wait for an ordered foreign STOP followed by 20 ms
quiet, with a 20–30 ms start window and no arbitrary silent-bus fallback.
This is experimental scheduling, not guaranteed multi-controller operation.

The runner preserves the first serious transport failure, keeps recording
recovery, and restores **full DDC pause** at completion. Full pause also blocks
preset commands; restore normal availability explicitly after the investigation.
A `STOP` file inside the session folder ends the active request phase.
Output contains video, timestamped metrics, before/loss/recovery frames,
CRC-checked raw S3 windows, HTTP results and diagnostic counter snapshots.
Camera timestamps represent delivery to the host, not sensor exposure.
S3's 2-second windows have about 1.34 seconds between them; a missing event
in those gaps is not evidence that the wire was idle. Keep recordings private.

Camera capture now defaults to 30 fps. The original chroma condition missed
blank panels lit by warm reflections; v2 uses the red-menu pixel fraction
and still requires visual review to reject glare. `scripts/ddc_camera_summary.py`
summarizes a completed experiment, including coverage and transport deltas.
Use `--analyzer-rate 1000000` for 4-second S3 windows with about 1.34 seconds
between windows; this trades 0.5 µs sampling resolution for 1 µs.
