#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
mkdir -p build
swiftc -swift-version 5 Sources/OpenDDPM/HomeKitHealth.swift tests/HomeKitHealthTests.swift -o build/HomeKitHealthTests
build/HomeKitHealthTests
swiftc -swift-version 5 Sources/OpenDDPM/Core.swift Sources/OpenDDPM/Wakeup.swift Sources/OpenDDPM/Shortcut.swift Sources/OpenDDPM/PictureFeature.swift Sources/OpenDDPM/NativeBrightness.swift Sources/OpenDDPM/Engine.swift tests/CoreTests.swift -o build/CoreTests
build/CoreTests
swiftc -swift-version 5 Sources/OpenDDPM/Core.swift Sources/OpenDDPM/Wakeup.swift Sources/OpenDDPM/Shortcut.swift Sources/OpenDDPM/PictureFeature.swift Sources/OpenDDPM/NativeBrightness.swift Sources/OpenDDPM/Engine.swift Sources/OpenDDPM/Coordinator.swift Sources/OpenDDPM/HTTPRequest.swift tests/CoordinatorTests.swift -o build/CoordinatorTests
build/CoordinatorTests
clang -fobjc-arc -fmodules -framework Foundation -framework IOKit -framework CoreGraphics Sources/NativeDDC/main.m -o build/NativeDDCTests
build/NativeDDCTests --self-test

swiftc -swift-version 5 Sources/OpenDDPM/Core.swift Sources/OpenDDPM/Shortcut.swift Sources/OpenDDPM/Wakeup.swift tests/WakeupTests.swift -o build/WakeupTests
build/WakeupTests

swiftc -swift-version 5 Sources/OpenDDPM/Core.swift Sources/OpenDDPM/Shortcut.swift Sources/OpenDDPM/Wakeup.swift Sources/OpenDDPM/PictureFeature.swift Sources/OpenDDPM/NativeBrightness.swift Sources/OpenDDPM/Engine.swift tests/PictureTests.swift -o build/PictureTests
build/PictureTests

swiftc -swift-version 5 -framework AppKit Sources/OpenDDPM/BrightnessKeys.swift tests/BrightnessKeysTests.swift -o build/BrightnessKeysTests
build/BrightnessKeysTests

swiftc -swift-version 5 Sources/OpenDDPM/Core.swift Sources/OpenDDPM/Shortcut.swift Sources/OpenDDPM/Wakeup.swift Sources/OpenDDPM/PictureFeature.swift Sources/OpenDDPM/NativeBrightness.swift Sources/OpenDDPM/Engine.swift Sources/OpenDDPM/NativeBrightnessNotifications.swift Sources/OpenDDPM/MonitorPictureController.swift tests/MonitorPictureControllerTests.swift -o build/MonitorPictureControllerTests
build/MonitorPictureControllerTests

swiftc -swift-version 5 Sources/OpenDDPM/Core.swift Sources/OpenDDPM/Shortcut.swift Sources/OpenDDPM/Wakeup.swift Sources/OpenDDPM/PictureFeature.swift Sources/OpenDDPM/NativeBrightness.swift Sources/OpenDDPM/Engine.swift Sources/OpenDDPM/ESP32Transport.swift tests/ESP32TransportTests.swift -o build/ESP32TransportTests
build/ESP32TransportTests

clang -std=c11 -Wall -Wextra -Werror firmware/monitor-controller/protocol/ddc.c tests/ESP32DDCTests.c -o build/ESP32DDCTests
build/ESP32DDCTests

clang -std=c11 -Wall -Wextra -Werror tests/ESP32BusPolicyTests.c -o build/ESP32BusPolicyTests
build/ESP32BusPolicyTests

clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined firmware/monitor-controller/protocol/cec_wire.c tests/ESP32CECTests.c -o build/ESP32CECTests
build/ESP32CECTests

clang -std=c11 -Wall -Wextra -Werror firmware/monitor-controller/protocol/preset_plan.c tests/ESP32PresetPlanTests.c -o build/ESP32PresetPlanTests
build/ESP32PresetPlanTests

python3 -m unittest discover -s tests -p 'ddc_capture_*_test.py'
python3 tests/esp32_ble_retry_check.py
python3 tests/esp32_ble_advertising_check.py
python3 tests/esp32_ble_hid_security_check.py
python3 tests/esp32_ble_group_check.py
python3 tests/esp32_owner_storage_check.py
python3 tests/esp32_http_check.py
