import Foundation
import CoreBluetooth
import IOBluetooth
import Darwin

// Explicit recovery of an existing macOS BLE HID connection. No pairing,
// bond deletion, GATT writes, keyboard reports or persistent background agent.
// Compile: swiftc -framework CoreBluetooth -framework IOBluetooth \
//          scripts/ESP32BLEReconnect.swift -o build/ESP32BLEReconnect
// Run with --address <saved Bluetooth address> --identifier <cached CB UUID>.
// C3 controller uses --name 'OpenDDPM C3'; legacy cached names remain supported.
// --auto-identifier reads this Mac's existing bluetoothd Device-ready records.
// Read-only by default; --connect requests one connection using existing keys.
setbuf(stdout, nil)

func fail(_ message: String) -> Never {
    fputs(message + "\n", stderr)
    exit(1)
}
func argument(_ flag: String) -> String? {
    guard let index = CommandLine.arguments.firstIndex(of: flag), index + 1 < CommandLine.arguments.count else { return nil }
    return CommandLine.arguments[index + 1]
}
func normalizedAddress(_ value: String) -> String {
    value.lowercased().replacingOccurrences(of: ":", with: "").replacingOccurrences(of: "-", with: "")
}
func cachedIdentifier(for name: String) -> UUID? {
    let process = Process(), output = Pipe()
    process.executableURL = URL(fileURLWithPath: "/usr/bin/log")
    process.arguments = ["show", "--last", "1d", "--style", "json", "--predicate",
        "process == \"bluetoothd\" AND eventMessage CONTAINS[c] \"\(name)\""]
    process.standardOutput = output
    process.standardError = FileHandle.nullDevice
    do {
        try process.run()
        let data = output.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        guard process.terminationStatus == 0,
              let records = try JSONSerialization.jsonObject(with: data) as? [[String: Any]] else { return nil }
        let pattern = "cbuuid: ([0-9A-Fa-f-]{36}), devicename: " + NSRegularExpression.escapedPattern(for: name) + ","
        let expression = try NSRegularExpression(pattern: pattern)
        for record in records.reversed() {
            guard let message = record["eventMessage"] as? String,
                  message.contains("Device ready -"),
                  let match = expression.firstMatch(in: message, range: NSRange(message.startIndex..., in: message)),
                  let range = Range(match.range(at: 1), in: message),
                  let identifier = UUID(uuidString: String(message[range])) else { continue }
            return identifier
        }
    } catch { return nil }
    return nil
}
let expectedName = argument("--name") ?? "OpenDDPM Wake"
guard ["OpenDDPM Wake", "OpenDDPM C3", "OpenDDPM C3 Test"].contains(expectedName) else {
    fail("The name must identify the existing OpenDDPM Wake or C3 test controller.")
}
guard let address = argument("--address"), normalizedAddress(address).count == 12,
      normalizedAddress(address).allSatisfy({ $0.isHexDigit }) else {
    fail("Pass --address <paired address>, --identifier <cached UUID> or --auto-identifier; optional --connect.")
}
guard CBManager.authorization == .allowedAlways else {
    fail("Bluetooth access is not authorized in this execution context. No permission request or pairing was started.")
}
let paired = (IOBluetoothDevice.pairedDevices() as? [IOBluetoothDevice] ?? []).contains {
    normalizedAddress($0.addressString ?? "") == normalizedAddress(address) &&
        $0.isPaired() && $0.name == expectedName
}
guard paired else { fail("The expected \(expectedName) address is not paired. Refusing to start a connection.") }
let suppliedIdentifier = argument("--identifier").flatMap(UUID.init(uuidString:))
let automaticIdentifier = CommandLine.arguments.contains("--auto-identifier") ? cachedIdentifier(for: expectedName) : nil
guard let identifier = suppliedIdentifier ?? automaticIdentifier else {
    fail("No saved CoreBluetooth UUID found on this Mac. Supply --identifier explicitly; pairing was not changed.")
}

final class Recovery: NSObject, CBCentralManagerDelegate {
    let identifier: UUID
    var manager: CBCentralManager!
    var peripheral: CBPeripheral?
    var started = false
    init(identifier: UUID) {
        self.identifier = identifier
        super.init()
        manager = CBCentralManager(delegate: self, queue: nil,
                                  options: [CBCentralManagerOptionShowPowerAlertKey: false])
    }
    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        guard !started else { return }
        guard central.state == .poweredOn else {
            if central.state != .unknown && central.state != .resetting { fail("Bluetooth is unavailable; no settings were changed.") }
            return
        }
        started = true
        guard let saved = central.retrievePeripherals(withIdentifiers: [identifier]).first,
              saved.name == expectedName else {
            fail("The cached UUID does not identify \(expectedName). Refusing discovery or new pairing.")
        }
        peripheral = saved
        print("Found paired address and cached peripheral \(identifier); state=\(saved.state.rawValue)")
        guard CommandLine.arguments.contains("--connect") else { exit(0) }
        central.connect(saved, options: nil)
    }
    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        print("BLE connected using the saved identity. Waiting for the system HID service.")
        DispatchQueue.main.asyncAfter(deadline: .now() + 12) {
            print("Diagnostic client finished. Verify encrypted/bonded/subscribed on ESP32, then test reconnect without this client.")
            exit(0)
        }
    }
    func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
        fail("BLE connection failed: \(error?.localizedDescription ?? "unknown error")")
    }
    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral, error: Error?) {
        fail("BLE disconnected before recovery completed: \(error?.localizedDescription ?? "no reason provided")")
    }
}
let recovery = Recovery(identifier: identifier)
DispatchQueue.main.asyncAfter(deadline: .now() + 45) { fail("BLE recovery timed out. Saved pairings were not changed.") }
RunLoop.main.run()
