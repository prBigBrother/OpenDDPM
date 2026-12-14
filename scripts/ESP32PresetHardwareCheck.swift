import Foundation
import Darwin

/// Explicit reversible hardware check; never part of the normal test suite.
@main struct ESP32PresetHardwareCheck {
    static func main() {
        setbuf(stdout, nil)
        do { try run() } catch { fputs("ERROR: \(error.localizedDescription)\n", stderr); exit(1) }
    }
    static func run() throws {
        let args = CommandLine.arguments
        guard let index = args.firstIndex(of: "--private-config"), index + 1 < args.count,
              args.contains("--allow-store-write") else { throw ControlError.message("Requires --private-config <path> --allow-store-write.") }
        let secret = try JSONSerialization.jsonObject(with: Data(contentsOf: URL(fileURLWithPath: args[index+1]))) as! [String: Any]
        let host = secret["LAST_IP"] as? String ?? "openddpm-c3.local"
        let client = ESP32MonitorTransport(configuration: ESP32MonitorConfiguration(enabled: true, endpoint: "http://"+host, token: secret["API_TOKEN"] as! String))
        let configURL = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support/OpenDDPM/configuration.json")
        let config = try ConfigurationFile.load(configURL)
        var snapshot = try client.presets()
        if snapshot.revision == 0 && snapshot.presets.isEmpty {
            snapshot = try client.savePresets(config.presets, serial: config.monitorSerial, expectedRevision: 0)
            print("Seeded \(snapshot.presets.count) existing OpenDDPM presets on ESP32.")
        }
        let initial = snapshot
        let original = try snapshot.mergingShortcuts(from: config.presets)
        func ids(_ doc: ESP32MonitorTransport.PresetDocument) -> [UUID: Int] {
            Dictionary(uniqueKeysWithValues: doc.presets.map { ($0.id, $0.endpoint!) })
        }
        var changed = original
        if !changed.isEmpty { changed[0].name += " · test" }
        changed.reverse()
        let temporary = DisplayPreset(name: "Temporary hardware check", layout: .full, main: .dp, secondary: .hdmi)
        changed.append(temporary)
        do {
            snapshot = try client.savePresets(changed, serial: config.monitorSerial, expectedRevision: snapshot.revision)
            precondition(snapshot.presets.map(\.id) == changed.map(\.id))
            for (id, endpoint) in ids(initial) { precondition(ids(snapshot)[id] == endpoint) }
            let prior = snapshot.revision
            do {
                _ = try client.savePresets(original, serial: config.monitorSerial, expectedRevision: initial.revision)
                throw ControlError.message("Stale revision was accepted.")
            } catch {
                guard error.localizedDescription.contains("another Mac") else { throw error }
            }
            precondition(tryRevision(client) == prior)
            snapshot = try client.savePresets(original, serial: config.monitorSerial, expectedRevision: snapshot.revision)
        } catch {
            let current = try client.presets()
            _ = try client.savePresets(original, serial: config.monitorSerial, expectedRevision: current.revision)
            throw error
        }
        let restored = try snapshot.mergingShortcuts(from: config.presets)
        precondition(restored == original && ids(snapshot) == ids(initial))
        print("PASS: create, rename, reorder, delete, stable Matter endpoint IDs and stale-revision rejection; original list restored (revision \(snapshot.revision)).")
        let encoder = JSONEncoder(); encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        struct Evidence: Encodable { var revision: Int; var presets: [ESP32MonitorTransport.PresetRow] }
        try encoder.encode(Evidence(revision: snapshot.revision, presets: snapshot.presets)).write(to: URL(fileURLWithPath: "local/esp32-monitor-2026-11-13/preset-store-check.json"), options: .atomic)
    }
    static func tryRevision(_ client: ESP32MonitorTransport) -> Int { (try? client.presets().revision) ?? -1 }
}
