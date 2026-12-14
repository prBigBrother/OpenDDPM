# OpenDDPM 0.6.0

OpenDDPM 0.6.0 brings a redesigned Mac app and more reliable preset switching when the display briefly disconnects.

## What changed

- Preview layouts and input order in the preset editor. Search long lists by preset or input, drag to reorder, and open the first four presets directly from the menu bar.
- See the last verified layout, the previous preset and which layouts would hide this Mac. Retry verification without sending the same command again.
- When a display change briefly locks the Mac, the app resumes on unlock, checks what the monitor accepted and continues the remaining steps. It skips a secondary input the display already restored. Reconnection is allowed for up to one minute from the first local input or layout change.
- An already configured ESP32 controller can go offline without taking monitor control with it. OpenDDPM falls back to the Mac over DDC/CI and returns to ESP32 after reconnection and preset sync.
- Updated the app icon, dark appearance, menu bar controls, hotkey editor and Apple Home settings.

## Installation and compatibility

Download the **DMG** and drag OpenDDPM to Applications, or extract the **ZIP** and move OpenDDPM.app there. Quit the previous version before replacing it. Keep your existing configuration to retain presets, hotkeys and monitor settings.

The universal Mac app requires macOS 13 or later. The Dell U4025QW was tested on Apple Silicon. The Intel build has not been tested on physical Intel hardware. Direct control requires DDC/CI and a working display connection. Keep **Keep this Mac visible** enabled if switching away disconnects your Mac.

The public download includes Mac-based Apple Home support. It uses saved ESP32 settings but omits the controller setup tab. To configure a new controller, [build from source](https://github.com/prBigBrother/OpenDDPM/tree/v0.6.0#build-from-source). No firmware update is bundled.

The app is ad-hoc signed and has no Apple notarization. If macOS blocks first launch, try opening the app once, then use **System Settings → Privacy & Security → Open Anyway**. Keep Gatekeeper enabled. SHA256SUMS.txt covers both downloads.
