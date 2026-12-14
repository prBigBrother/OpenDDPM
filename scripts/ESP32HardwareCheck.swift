import Foundation
import Darwin

/// Explicit hardware check of the production OpenDDPM transport/engine.
/// Not part of scripts/test.sh. --allow-write performs a one-point brightness
/// change and restores the value read immediately before the test.
/// --allow-power verifies OFF/ON and Wake for the current layout; it does not
/// establish whether either Mac was asleep. Keep the controller USB powered.
@main
struct ESP32HardwareCheck {
    static func main() async {
        setbuf(stdout, nil)
        do { try await run() }
        catch { fputs("ERROR: \(error.localizedDescription)\n", stderr); exit(1) }
    }

    static func run() async throws {
        let arguments = CommandLine.arguments
        guard let index = arguments.firstIndex(of: "--private-config"), index + 1 < arguments.count else {
            throw ControlError.message("Pass --private-config <controller-private.json>; optional --allow-write.")
        }
        let data = try Data(contentsOf: URL(fileURLWithPath: arguments[index + 1]))
        let privateConfig = try JSONSerialization.jsonObject(with: data) as! [String: Any]
        guard let token = privateConfig["API_TOKEN"] as? String else { throw ControlError.message("Missing private access token.") }
        let host = privateConfig["LAST_IP"] as? String ?? "openddpm-c3.local"
        let settings = ESP32MonitorConfiguration(enabled: true, endpoint: "http://" + host, token: token)
        let transport = ESP32MonitorTransport(configuration: settings)
        let monitors = try ConnectedMonitor.decode(transport.run(["list"], timeout: 5))
        guard let monitor = monitors.first else { throw ControlError.message("No live monitor.") }
        let journal = TransitionJournal(url: URL(fileURLWithPath: "local/esp32-monitor-2026-11-13/hardware-engine.jsonl"))
        let engine = MonitorEngine(transport: transport, timing: EngineTiming(), journal: journal)
        let status = try await engine.status(serial: monitor.serial)
        let original = try await engine.readPicture(0x10, serial: monitor.serial)
        print("Production transport: \(monitor.name) · \(monitor.serial)")
        print("Status: \(status.description); brightness: \(original)")
        if arguments.contains("--allow-power") {
            guard status.isPoweredOn else { throw ControlError.message("Start the power test with the monitor on.") }
            do {
                try await engine.setPower(false, serial: monitor.serial)
                print("Production engine verified stable OFF")
                try await Task.sleep(nanoseconds: 3_000_000_000)
            } catch {
                // A failed verification may still have switched the monitor off.
                try await engine.setPower(true, serial: monitor.serial)
                throw error
            }
            try await engine.setPower(true, serial: monitor.serial)
            let after = try await engine.status(serial: monitor.serial)
            guard after.isPoweredOn, after.mode == status.mode, after.main == status.main,
                  after.secondary == status.secondary else { throw ControlError.message("Power test did not preserve the original layout.") }
            if let warning = await engine.controllerWakeWarning() { throw ControlError.message(warning) }
            print("Production engine verified ON and preserved the current layout; physical Mac wake is a separate check")
        }
        if arguments.contains("--allow-write") {
            let target = original > 0 ? original - 1 : 1
            do {
                let changed = try await engine.writePicture(0x10, value: target, serial: monitor.serial)
                guard changed == target else { throw ControlError.message("Brightness was not verified.") }
                print("Production engine write/readback verified: \(changed)")
            } catch {
                _ = try await engine.writePicture(0x10, value: original, serial: monitor.serial)
                throw error
            }
            let restored = try await engine.writePicture(0x10, value: original, serial: monitor.serial)
            guard restored == original else { throw ControlError.message("Brightness restoration was not verified.") }
            print("Original brightness restored and verified: \(restored)")
        }
        if arguments.contains("--allow-picture") {
            let specific = arguments.contains("--picture-remaining")
            let fields = specific ? [(0x66, 0xc0), (0xe2, 0xffff)] : [(0x12, 0xffff), (0x62, 0xffff), (0x66, 3), (0x66, 0xc0), (0xe2, 0xffff)]
            for (register, mask) in fields {
                let saved = try await engine.readPicture(register, serial: monitor.serial)
                var baseline = saved
                if register == 0x66 && mask == 0xc0 && saved & 3 != 2 {
                    _ = try await engine.writePicture(register, value: 2, serial: monitor.serial, mask: 3)
                    baseline = try await engine.readPicture(register, serial: monitor.serial)
                }
                let target: Int
                if register == 0x66 {
                    target = mask == 3 ? (baseline & ~3) | (baseline & 3 == 1 ? 2 : 1) : (baseline & ~0xc0) | (((baseline >> 6) & 3 == 2 ? 1 : 2) << 6)
                }
                else if register == 0xe2 {
                    guard PictureFeature.colorCommand(saved) != nil else { throw ControlError.message("Unknown original color preset; not changing it.") }
                    target = saved == 0x0f ? 0x0d : 0x0f
                } else { target = saved > 0 ? saved - 1 : 1 }
                do {
                    let actual = try await engine.writePicture(register, value: target, serial: monitor.serial, mask: mask)
                    guard actual == target else { throw ControlError.message("Picture readback mismatch.") }
                    if register == 0xe2 {
                        let color = try await engine.readPicture(register, serial: monitor.serial)
                        guard color == target else { throw ControlError.message("Color identity did not change.") }
                    }
                } catch {
                    _ = try await engine.writePicture(register, value: saved, serial: monitor.serial, mask: mask)
                    if register == 0x66 && mask == 0xc0 { _ = try await engine.writePicture(register, value: saved, serial: monitor.serial, mask: 3) }
                    _ = try await engine.writePicture(0x10, value: original, serial: monitor.serial)
                    throw error
                }
                _ = try await engine.writePicture(register, value: saved, serial: monitor.serial, mask: mask)
                if register == 0x66 && mask == 0xc0 { _ = try await engine.writePicture(register, value: saved, serial: monitor.serial, mask: 3) }
                let restored = try await engine.readPicture(register, serial: monitor.serial)
                guard restored == saved else { throw ControlError.message("Picture restoration mismatch.") }
                if register == 0x66 { _ = try await engine.writePicture(0x10, value: original, serial: monitor.serial) }
                print(String(format: "Picture 0x%02x mask=0x%04x changed/read back/restored: %d → %d → %d", register, mask, saved, target, restored))
            }
            _ = try await engine.writePicture(0x10, value: original, serial: monitor.serial)
            print("Original brightness restored after automatic-brightness test.")
        }
        if arguments.contains("--allow-preset") {
            let saved = try transport.presets().presets.map { try $0.preset() }
            guard let restore = saved.first(where: { status.matches($0) }),
                  let target = saved.first(where: { $0.layout == .full && $0.main == .dp }) else {
                throw ControlError.message("Preset check requires saved presets matching the current state and DP-only target.")
            }
            var configuration = AppConfiguration()
            configuration.monitorSerial = monitor.serial
            configuration.localInput = .dp
            configuration.inputConfirmed = true
            configuration.keepLocalVisible = false
            func apply(_ preset: DisplayPreset) async throws {
                let result = try await engine.apply(preset, configuration: configuration, request: UUID(),
                    isCurrent: { true }, progress: { print("Preset: \($0)") })
                guard case .verified(let actual) = result, actual.matches(preset) else {
                    throw ControlError.message("Preset was not verified.")
                }
            }
            do {
                try await apply(target)
                let hiddenPortBrightness = try await engine.readPicture(0x10, serial: monitor.serial)
                print("DP-only preset verified; inactive HDMI control port still reads brightness \(hiddenPortBrightness)")
            } catch {
                try await apply(restore)
                throw error
            }
            try await apply(restore)
            print("Original preset restored and verified: \(restore.detail)")
        }
        let pairing = try transport.openHomePairing()
        guard pairing.queued else { throw ControlError.message("Apple Home pairing information was not ready.") }
        print("Apple Home pairing information received through production client (setup codes not printed).")
    }
}
