import Foundation

/// Protocol v1 client. All monitor I/O uses the ESP32, with no local
/// DDC/native-brightness fallback. The helper is used only for display identity.
struct ESP32MonitorTransport: MonitorTransport {
    let configuration: ESP32MonitorConfiguration
    var localDiscovery: MonitorTransport?
    typealias Exchange = (URLRequest, TimeInterval) throws -> (Data, HTTPURLResponse)
    let exchange: Exchange
    private let asyncExchange: (URLRequest, TimeInterval) async throws -> (Data, HTTPURLResponse)
    init(configuration: ESP32MonitorConfiguration, localDiscovery: MonitorTransport? = nil, exchange: Exchange? = nil) {
        self.configuration = configuration
        self.localDiscovery = localDiscovery
        self.exchange = exchange ?? ESP32HTTP.exchange
        if let exchange { asyncExchange = { request, timeout in try exchange(request, timeout) } }
        else { asyncExchange = ESP32HTTP.asyncExchange }
    }

    private func observationResponse(timeout: TimeInterval) async throws -> (Data, HTTPURLResponse) {
        try configuration.validate()
        let base = configuration.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
        guard let url = URL(string: base + "/api/v1/observation") else { throw ControlError.message("Invalid ESP32 address.") }
        var request = URLRequest(url: url)
        request.setValue("Bearer " + configuration.token, forHTTPHeaderField: "Authorization")
        return try await asyncExchange(request, timeout)
    }

    enum Connection { case online, offline, rejected }

    // This endpoint serves controller memory only. Never poll DDC to test connectivity.
    func connection(serial: String) async -> Connection {
        struct Identity: Decodable { var version: Int; var available: Bool; var serial: String? }
        for attempt in 0..<2 {
            do {
                let (data, response) = try await observationResponse(timeout: 1.5)
                // Legacy firmware has no cached observation. Confirm its preset store instead.
                if response.statusCode == 404 {
                    let document = try await Task.detached { try presets(timeout: 2) }.value
                    return serial.isEmpty || document.serial.isEmpty || document.serial == serial ? .online : .rejected
                }
                guard response.statusCode == 200, data.count <= 4096 else { return .rejected }
                let identity = try JSONDecoder().decode(Identity.self, from: data)
                guard identity.version == 1, !identity.available || serial.isEmpty || identity.serial == serial else {
                    return .rejected
                }
                return .online
            } catch let error as URLError where [.timedOut, .cannotFindHost, .cannotConnectToHost,
                .networkConnectionLost, .dnsLookupFailed, .notConnectedToInternet].contains(error.code) {
                if attempt == 0 {
                    do { try await Task.sleep(nanoseconds: 200_000_000) } catch { return .rejected }
                }
            } catch { return .rejected }
        }
        return .offline
    }

    func observation(serial: String) async throws -> MonitorObservation? {
        let (data, response) = try await observationResponse(timeout: 3)
        if response.statusCode == 404 {
            try checkLegacyBackgroundAccess()
            return nil
        }
        struct Snapshot: Decodable {
            var version: Int; var available: Bool; var quiet: Bool
            var serial: String?; var inputEpoch: UInt32?; var ageMs: UInt64?
            var layout: Int?; var main: Int?; var secondary: Int?; var power: Int?
        }
        guard response.statusCode == 200, data.count <= 4096 else { throw ControlError.message("Controller observation unavailable.") }
        let snapshot = try JSONDecoder().decode(Snapshot.self, from: data)
        guard snapshot.version == 1, snapshot.available, snapshot.serial == serial, let epoch = snapshot.inputEpoch,
              let age = snapshot.ageMs, (snapshot.quiet || age <= 12_000),
              let layout = snapshot.layout, SplitLayout.allCases.contains(where: { $0.code == layout }),
              let primary = snapshot.main.flatMap(VideoInput.init(code:)),
              let power = snapshot.power, power == 1 || power == 4 else {
            throw ControlError.message("Waiting for a confirmed observation from the ESP32.")
        }
        let secondary = snapshot.secondary.flatMap(VideoInput.init(code:))
        guard layout == 0 || (secondary != nil && secondary != primary) else { throw ControlError.message("Invalid controller observation.") }
        let status = MonitorStatus(mode: layout, main: primary, secondary: layout == 0 ? nil : secondary, localInput: nil, power: power)
        let local = localDiscovery.flatMap { try? ConnectedMonitor.decode($0.run(["list"], timeout: 1)) } ?? []
        return MonitorObservation(status: status, observedAt: Date().addingTimeInterval(-Double(age) / 1000),
                                  inputEpoch: epoch, quiet: snapshot.quiet, localMonitor: local.first { $0.serial == serial })
    }

    private enum Compatibility: LocalizedError {
        case silentUnavailable
        var errorDescription: String? { "Update the ESP32 firmware to use Silent HDMI." }
    }
    private func checkLegacyBackgroundAccess() throws {
        do { if try silentHDMI().active { throw BackgroundMonitorError.quiet } }
        catch Compatibility.silentUnavailable { return }
    }
    var independentOfVideo: Bool { true }

    struct SilentHDMIStatus: Decodable, Equatable {
        var ok: Bool
        var version: Int
        var enabled: Bool
        var active: Bool
    }

    /// Shared and persisted by the controller; does not change CEC or presets.
    func silentHDMI(enabled: Bool? = nil, timeout: TimeInterval = 6) throws -> SilentHDMIStatus {
        try configuration.validate()
        guard timeout.isFinite, timeout > 0,
              let url = URL(string: configuration.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/")) + "/api/v1/hdmi/silent") else {
            throw ControlError.message("Invalid ESP32 address or timeout.")
        }
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: timeout)
        request.httpMethod = enabled == nil ? "GET" : "PUT"
        request.setValue("Bearer " + configuration.token, forHTTPHeaderField: "Authorization")
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        if let enabled { request.httpBody = try JSONSerialization.data(withJSONObject: ["version": 1, "enabled": enabled]) }
        let (data, response) = try exchange(request, timeout)
        guard response.statusCode == 200, data.count <= 4096 else {
            if response.statusCode == 404 { throw Compatibility.silentUnavailable }
            throw ControlError.message("Could not read or save Silent HDMI on ESP32.")
        }
        let status = try JSONDecoder().decode(SilentHDMIStatus.self, from: data)
        guard status.ok, status.version == 1, !status.active || status.enabled,
              enabled == nil || status.enabled == enabled else {
            throw ControlError.message("ESP32 did not confirm the Silent HDMI setting.")
        }
        return status
    }

    struct CECStatus: Decodable, Equatable {
        var ok: Bool
        var version: Int
        var enabled: Bool
        var gpio: Int
        var logicalAddress: Int
        var targetAddress: Int
        var state: String
        var acknowledgedFrames: Int
        var failures: Int

        var summary: String {
            switch state {
            case "disabled": return "HDMI-CEC is off."
            case "idle": return "Ready. ESP32 follows monitor power and HDMI visibility."
            case "discovering": return "Looking for the HDMI-CEC source…"
            case "wake_acknowledged": return "The HDMI source acknowledged the wake command."
            case "standby_acknowledged": return "The HDMI source acknowledged the standby command."
            case "standby_not_acknowledged": return "The HDMI source did not acknowledge the standby command."
            case "standby_unsupported": return "The HDMI source does not support CEC standby."
            case "no_source": return "No HDMI-CEC source responded. Check the connection and the device’s CEC setting."
            case "multiple_sources": return "Several HDMI-CEC sources responded. Automatic power control was skipped."
            case "address_in_use": return "The CEC controller address is already in use."
            case "power_on_unsupported": return "The HDMI source does not support this CEC wake command."
            case "cancelled": return "The previous HDMI power command was cancelled."
            case "bus_unavailable": return "The CEC bus is unavailable. Check the interface and wiring."
            case "driver_error": return "ESP32 could not start HDMI-CEC."
            default: return "The HDMI source did not acknowledge the wake command."
            }
        }
    }

    /// The ESP32 owns this shared setting; neither Mac keeps a separate copy.
    func hdmiCEC(enabled: Bool? = nil, timeout: TimeInterval = 6) throws -> CECStatus {
        try configuration.validate()
        guard timeout > 0, let url = URL(string: configuration.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/")) + "/api/v1/hdmi/cec") else {
            throw ControlError.message("Invalid ESP32 address or timeout.")
        }
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: timeout)
        request.httpMethod = enabled == nil ? "GET" : "PUT"
        request.setValue("Bearer " + configuration.token, forHTTPHeaderField: "Authorization")
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        if let enabled { request.httpBody = try JSONSerialization.data(withJSONObject: ["version": 1, "enabled": enabled]) }
        let (data, response) = try exchange(request, timeout)
        guard response.statusCode == 200, data.count <= 4096 else {
            throw ControlError.message(response.statusCode == 404 ? "Update the ESP32 firmware to use HDMI-CEC." : "Could not read or save HDMI-CEC on ESP32.")
        }
        let result = try JSONDecoder().decode(CECStatus.self, from: data)
        guard result.ok, result.version == 1, (0...48).contains(result.gpio),
              (-1...14).contains(result.logicalAddress), (-1...14).contains(result.targetAddress),
              result.acknowledgedFrames >= 0, result.failures >= 0, result.state.utf8.count <= 64,
              enabled == nil || result.enabled == enabled else {
            throw ControlError.message("ESP32 did not confirm the HDMI-CEC setting.")
        }
        return result
    }

    func applyPreset(_ preset: DisplayPreset, serial: String, request id: UUID, timeout: TimeInterval,
                     isCurrent: @escaping @Sendable () async -> Bool) async throws -> RemotePresetResult? {
        _ = try PresetRow(preset).preset()
        struct Apply: Encodable { var version = 1; var requestID: UUID; var serial: String; var presetID: UUID }
        let body = try JSONEncoder().encode(Apply(requestID: id, serial: serial, presetID: preset.id))
        let result = try await verifiedCommand(path: "/api/v1/presets/apply", body: body, serial: serial,
                                         id: id, timeout: timeout, cancelOnFailure: false, isCurrent: isCurrent)
        guard result.monitor != nil else { throw ControlError.message("ESP32 did not return its verified monitor state. Update the controller firmware.") }
        return result
    }

    func setPower(_ on: Bool, serial: String, request id: UUID, timeout: TimeInterval) async throws -> RemotePresetResult? {
        struct Power: Encodable { var version = 1; var requestID: UUID; var operation = "write"; var serial: String; var register = 0xd6; var value: Int }
        let body = try JSONEncoder().encode(Power(requestID: id, serial: serial, value: on ? 1 : 4))
        return try await verifiedCommand(path: "/api/v1/ddc", body: body, serial: serial,
                                         id: id, timeout: timeout, isCurrent: { true })
    }

    private func verifiedCommand(path: String, body: Data, serial: String, id: UUID, timeout: TimeInterval,
                                 cancelOnFailure: Bool = true,
                                 isCurrent: @escaping @Sendable () async -> Bool) async throws -> RemotePresetResult {
        try configuration.validate()
        guard timeout > 0, !serial.isEmpty, serial.utf8.count <= 63,
              !serial.unicodeScalars.contains(where: { $0.value < 32 || $0.value == 127 }) else {
            throw ControlError.message("Invalid monitor identity or timeout.")
        }
        let base = configuration.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
        let deadline = ProcessInfo.processInfo.systemUptime + timeout
        func request(_ path: String, method: String) throws -> URLRequest {
            guard let url = URL(string: base + path) else { throw ControlError.message("Invalid ESP32 address.") }
            var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: min(3, timeout))
            request.httpMethod = method
            request.setValue("Bearer " + configuration.token, forHTTPHeaderField: "Authorization")
            request.setValue("application/json", forHTTPHeaderField: "Content-Type")
            return request
        }
        func send(_ request: URLRequest) async throws -> (Data, HTTPURLResponse) {
            let remaining = min(3, deadline - ProcessInfo.processInfo.systemUptime)
            guard remaining > 0 else { throw URLError(.timedOut) }
            // Release the engine actor while the network is waiting. The owner on
            // ESP32 serializes hardware; this client remains able to cancel intent.
            return try await asyncExchange(request, remaining)
        }
        func cancel() async {
            guard let cancellation = try? request("/api/v1/requests/cancel?id=" + id.uuidString, method: "POST") else { return }
            _ = try? await asyncExchange(cancellation, 2)
        }
        struct VerifiedState: Decodable {
            var layout: Int; var main: Int; var secondary: Int; var power: Int?
            func monitor() throws -> MonitorStatus {
                guard SplitLayout.allCases.contains(where: { $0.code == layout }),
                      let primary = VideoInput(code: main), let other = VideoInput(code: secondary),
                      layout == 0 || primary != other, power == nil || power == 1 || power == 4 else {
                    throw ControlError.message("ESP32 returned an invalid monitor state.")
                }
                return MonitorStatus(mode: layout, main: primary, secondary: layout == 0 ? nil : other, localInput: nil, power: power)
            }
        }
        struct Reply: Decodable { var version: Int; var requestID: UUID; var ok: Bool; var queued: Bool?; var verified: Bool?; var error: String?; var wakeWarning: String?; var state: VerifiedState? }
        var command = try request(path, method: "POST")
        command.setValue("respond-async", forHTTPHeaderField: "Prefer")
        command.httpBody = body
        guard await isCurrent(), !Task.isCancelled else { throw CancellationError() }
        do {
            var response = try await send(command)
            while true {
                guard await isCurrent(), !Task.isCancelled else { throw CancellationError() }
                guard [200, 202].contains(response.1.statusCode), response.0.count <= 4096 else {
                    throw ControlError.message("ESP32 monitor request failed. Refresh monitor state.")
                }
                let reply = try JSONDecoder().decode(Reply.self, from: response.0)
                guard reply.version == 1, reply.requestID == id, reply.ok else {
                    throw ControlError.message("ESP32 did not verify the monitor operation (\(reply.error ?? "unknown result")). Refresh monitor state before retrying.")
                }
                if reply.queued != true {
                    guard reply.verified == true else { throw ControlError.message("ESP32 monitor operation is not verified.") }
                    return RemotePresetResult(wakeWarning: reply.wakeWarning, monitor: try reply.state?.monitor())
                }
                try await Task.sleep(nanoseconds: 150_000_000)
                guard await isCurrent(), !Task.isCancelled else { throw CancellationError() }
                response = try await send(request("/api/v1/requests?id=" + id.uuidString, method: "GET"))
            }
        } catch {
            // Preset execution belongs to ESP32. Losing this client must not
            // stop a half-applied layout; a new accepted intent supersedes it.
            if cancelOnFailure { await cancel() }
            throw error
        }
    }

    struct PresetRow: Codable, Equatable {
        var id: UUID
        var name: String
        var layout: Int
        var main: Int
        var secondary: Int
        var endpoint: Int? = nil
        init(_ preset: DisplayPreset) {
            id = preset.id; name = preset.name; layout = preset.layout.code
            main = preset.main.code; secondary = preset.secondary.code
        }
        func preset(shortcut: PresetShortcut? = nil) throws -> DisplayPreset {
            guard let mode = SplitLayout.allCases.first(where: { $0.code == layout }),
                  let primary = VideoInput(code: main), let other = VideoInput(code: secondary),
                  name.utf8.count <= 256, !name.unicodeScalars.contains(where: { $0.value < 32 || $0.value == 127 }) else {
                throw ControlError.message("ESP32 returned an invalid preset.")
            }
            let result = DisplayPreset(id: id, name: name, layout: mode, main: primary, secondary: other, shortcut: shortcut)
            try result.validate(); return result
        }
    }
    struct PresetDocument: Decodable {
        var ok: Bool
        var version: Int
        var revision: Int
        var serial: String
        var presets: [PresetRow]
        var wakeInputs: [String: String]? = nil
        var wakeEnabled: Bool? = nil
        func validate() throws {
            guard ok, version == 1, (0...2_147_483_646).contains(revision), presets.count <= 100,
                  Set(presets.map(\.id)).count == presets.count, serial.utf8.count <= 63 else {
                throw ControlError.message("ESP32 returned an invalid preset list.")
            }
            for row in presets { _ = try row.preset() }
            guard presets.allSatisfy({ (3...65_533).contains($0.endpoint ?? 0) }), Set(presets.compactMap(\.endpoint)).count == presets.count else {
                throw ControlError.message("ESP32 returned invalid preset input identities.")
            }
        }
        func matches(_ local: [DisplayPreset], serial: String, wakeInputs: [String: String]?, wakeEnabled: Bool? = nil) -> Bool {
            guard self.serial == serial, presets.count == local.count else { return false }
            let contentMatches = zip(presets, local).allSatisfy { row, preset in
                var remote = row; remote.endpoint = nil
                return remote == PresetRow(preset)
            }
            return contentMatches && (wakeEnabled == nil || self.wakeEnabled == wakeEnabled) && (wakeInputs == nil || self.wakeInputs?.mapValues { $0.uppercased() } == wakeInputs?.mapValues { $0.uppercased() })
        }
        func mergingShortcuts(from local: [DisplayPreset]) throws -> [DisplayPreset] {
            let shortcuts = Dictionary(uniqueKeysWithValues: local.map { ($0.id, $0.shortcut) })
            return try presets.map { try $0.preset(shortcut: shortcuts[$0.id] ?? nil) }
        }
    }
    func presets(timeout: TimeInterval = 6) throws -> PresetDocument {
        try presetExchange(method: "GET", body: nil, timeout: timeout)
    }
    func savePresets(_ presets: [DisplayPreset], serial: String, expectedRevision: Int, wakeInputs: [String: String]? = nil, wakeEnabled: Bool? = nil, timeout: TimeInterval = 7) throws -> PresetDocument {
        guard presets.count <= 100, Set(presets.map(\.id)).count == presets.count,
              !serial.isEmpty, serial.utf8.count <= 63, (0...2_147_483_645).contains(expectedRevision) else {
            throw ControlError.message("Invalid preset list or controller revision.")
        }
        let rows = presets.map(PresetRow.init)
        for row in rows { _ = try row.preset() }
        struct Put: Encodable { var version = 1; var requestID = UUID(); var expectedRevision: Int; var serial: String; var presets: [PresetRow]; var wakeInputs: [String: String]?; var wakeEnabled: Bool? }
        return try presetExchange(method: "PUT", body: JSONEncoder().encode(Put(expectedRevision: expectedRevision, serial: serial, presets: rows, wakeInputs: wakeInputs, wakeEnabled: wakeEnabled)), timeout: timeout)
    }
    private func presetExchange(method: String, body: Data?, timeout: TimeInterval) throws -> PresetDocument {
        try configuration.validate()
        let base = configuration.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
        guard let url = URL(string: base + "/api/v1/presets") else { throw ControlError.message("Invalid ESP32 address.") }
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: timeout)
        request.httpMethod = method; request.httpBody = body
        request.setValue("Bearer " + configuration.token, forHTTPHeaderField: "Authorization")
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        let (data, response) = try exchange(request, timeout)
        if response.statusCode == 409 { throw ControlError.message("Presets changed on another Mac. Your edits are saved locally. Reload ESP32 presets to use the controller's version.") }
        guard response.statusCode == 200, data.count <= 65_536 else { throw ControlError.message("Could not synchronize ESP32 presets (HTTP \(response.statusCode)).") }
        let document = try JSONDecoder().decode(PresetDocument.self, from: data)
        try document.validate(); return document
    }

    struct HomePairingInfo: Decodable {
        var ok: Bool
        var queued: Bool
        var qrCode: String
        var manualCode: String
        var homeProtocol: String? = nil
        var paired: Bool? = nil
        enum CodingKeys: String, CodingKey { case ok, queued, qrCode, manualCode, paired; case homeProtocol = "protocol" }
    }
    typealias MatterPairingInfo = HomePairingInfo

    func openHomePairing(timeout: TimeInterval = 5) throws -> HomePairingInfo {
        try configuration.validate()
        let base = configuration.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
        guard let url = URL(string: base + "/api/v1/homekit/pairing") else { throw ControlError.message("Invalid ESP32 address.") }
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: timeout)
        request.httpMethod = "GET"
        request.setValue("Bearer " + configuration.token, forHTTPHeaderField: "Authorization")
        let (data, response) = try exchange(request, timeout)
        if response.statusCode == 404 { return try openMatterPairing(timeout: timeout) }
        guard response.statusCode == 200, data.count <= 4096 else { throw ControlError.message("Could not read ESP32 HomeKit pairing information.") }
        let info = try JSONDecoder().decode(HomePairingInfo.self, from: data)
        let digits = info.manualCode.filter { $0 != "-" }
        guard info.ok, info.queued, info.homeProtocol == "homekit", info.qrCode.hasPrefix("X-HM://"), info.qrCode.count == 20,
              info.manualCode.count == 10, digits.count == 8, digits.allSatisfy({ $0.isASCII && $0.isNumber }) else {
            throw ControlError.message("ESP32 did not return valid HomeKit setup information.")
        }
        return info
    }

    func openMatterPairing(timeout: TimeInterval = 5) throws -> MatterPairingInfo {
        try configuration.validate()
        let base = configuration.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
        guard let url = URL(string: base + "/api/v1/matter/pairing") else { throw ControlError.message("Invalid ESP32 address.") }
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: timeout)
        request.httpMethod = "POST"
        request.setValue("Bearer " + configuration.token, forHTTPHeaderField: "Authorization")
        let (data, response) = try exchange(request, timeout)
        guard response.statusCode == 200, data.count <= 4096 else { throw ControlError.message("Could not prepare Apple Home pairing on the ESP32.") }
        let info = try JSONDecoder().decode(MatterPairingInfo.self, from: data)
        guard info.ok, info.queued, info.qrCode.hasPrefix("MT:"), info.qrCode.count <= 256,
              [11, 21].contains(info.manualCode.count), info.manualCode.allSatisfy({ $0.isNumber }) else {
            throw ControlError.message("ESP32 did not return valid Apple Home setup codes.")
        }
        return info
    }

    func run(_ arguments: [String], timeout: TimeInterval) throws -> String {
        let started = ProcessInfo.processInfo.systemUptime
        try configuration.validate()
        guard timeout > 0, let operation = arguments.first,
              ["list", "read", "background_read", "write"].contains(operation),
              arguments.count == (operation == "list" ? 1 : operation == "write" ? 4 : 3) else {
            throw ControlError.message("Invalid ESP32 monitor command.")
        }
        let requestID = UUID().uuidString
        var body: [String: Any] = ["version": 1, "requestID": requestID, "operation": operation]
        func number(_ text: String, maximum: Int) throws -> Int {
            let value = text.lowercased().hasPrefix("0x") ? Int(text.dropFirst(2), radix: 16) : Int(text)
            guard let value, (0...maximum).contains(value) else { throw ControlError.message("Invalid ESP32 register or value.") }
            return value
        }
        if operation != "list" {
            guard !arguments[1].isEmpty, arguments[1].count < 200, !arguments[1].contains("\n") else {
                throw ControlError.message("Invalid ESP32 monitor identity.")
            }
            body["serial"] = arguments[1]
            body["register"] = try number(arguments[2], maximum: 255)
            if operation == "write" { body["value"] = try number(arguments[3], maximum: 65535) }
        }
        let base = configuration.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
        guard let url = URL(string: base + "/api/v1/ddc") else { throw ControlError.message("Invalid ESP32 address.") }
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: timeout)
        request.httpMethod = "POST"
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        request.setValue("Bearer " + configuration.token, forHTTPHeaderField: "Authorization")
        request.httpBody = try JSONSerialization.data(withJSONObject: body, options: [.sortedKeys])
        let (data, response) = try exchange(request, timeout)
        if operation == "background_read", response.statusCode == 400 {
            try checkLegacyBackgroundAccess()
            return try run(["read"] + Array(arguments.dropFirst()), timeout: timeout)
        }
        guard response.statusCode == 200 else {
            throw ControlError.message("ESP32 monitor request failed (HTTP \(response.statusCode)). Check the controller and access token.")
        }
        guard data.count <= 65_536 else { throw ControlError.message("ESP32 monitor reply is too large.") }
        let reply = try JSONDecoder().decode(Reply.self, from: data)
        if operation == "background_read", reply.version == 1, reply.requestID == requestID, reply.error == "background_quiet" {
            throw BackgroundMonitorError.quiet
        }
        guard reply.version == 1, reply.requestID == requestID, reply.ok else {
            throw ControlError.message("ESP32 did not confirm this monitor request. Refresh its state before retrying.")
        }
        if operation == "list" {
            guard let rows = reply.monitors, rows.count <= 8,
                  rows.allSatisfy({ !$0.serial.isEmpty && $0.serial.count < 200 && !$0.serial.contains("\n") }),
                  Set(rows.map(\.serial)).count == rows.count else {
                throw ControlError.message("ESP32 returned an invalid monitor list.")
            }
            // Native discovery enumerates macOS display identities only; no DDC
            // reads/writes are allowed here. An absent Mac display is normal.
            let remaining = timeout - (ProcessInfo.processInfo.systemUptime - started)
            let local = remaining > 0 ? (localDiscovery.flatMap { try? ConnectedMonitor.decode($0.run(["list"], timeout: remaining)) } ?? []) : []
            let merged: [[String: Any]] = rows.map { row in
                var item: [String: Any] = ["serial": row.serial, "name": row.name, "model": row.model]
                let matches = local.filter { $0.serial == row.serial }
                if matches.count == 1, let id = matches.first?.displayID { item["displayID"] = id }
                return item
            }
            return String(decoding: try JSONSerialization.data(withJSONObject: merged), as: UTF8.self)
        }
        guard reply.serial == arguments[1], reply.register == (body["register"] as? Int) else {
            throw ControlError.message("ESP32 reply belongs to a different monitor or register.")
        }
        if operation == "read" || operation == "background_read" {
            guard let value = reply.value, (0...65535).contains(value) else { throw ControlError.message("ESP32 returned an invalid register value.") }
            return String(value)
        }
        // An acknowledgement is not a confirmed setting. MonitorEngine performs
        // the same readback verification used by the built-in transport.
        return ""
    }

    private struct Reply: Decodable {
        struct Monitor: Decodable { var serial: String; var name: String; var model: String }
        var version: Int
        var requestID: String
        var ok: Bool
        var serial: String?
        var `register`: Int?
        var value: Int?
        var error: String?
        var monitors: [Monitor]?
    }
}

private final class ESP32HTTP: NSObject, URLSessionTaskDelegate {
    // A redirect must never replay a monitor command to another service.
    func urlSession(_ session: URLSession, task: URLSessionTask,
                    willPerformHTTPRedirection response: HTTPURLResponse,
                    newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void) {
        completionHandler(nil)
    }

    private final class ReplyBox {
        let lock = NSLock()
        private var result: Result<(Data, HTTPURLResponse), Error>?
        func set(_ value: Result<(Data, HTTPURLResponse), Error>) { lock.lock(); defer { lock.unlock() }; result = value }
        func get() -> Result<(Data, HTTPURLResponse), Error>? { lock.lock(); defer { lock.unlock() }; return result }
    }

    private static let session: URLSession = {
        let settings = URLSessionConfiguration.ephemeral
        settings.httpShouldSetCookies = false
        settings.urlCache = nil
        return URLSession(configuration: settings, delegate: ESP32HTTP(), delegateQueue: nil)
    }()

    static func asyncExchange(_ input: URLRequest, timeout: TimeInterval) async throws -> (Data, HTTPURLResponse) {
        var request = input
        request.timeoutInterval = timeout
        return try await withThrowingTaskGroup(of: (Data, HTTPURLResponse).self) { group in
            group.addTask {
                let (data, reply) = try await session.data(for: request)
                guard let http = reply as? HTTPURLResponse else { throw URLError(.badServerResponse) }
                return (data, http)
            }
            group.addTask {
                try await Task.sleep(nanoseconds: UInt64(timeout * 1_000_000_000))
                throw URLError(.timedOut)
            }
            defer { group.cancelAll() }
            return try await group.next()!
        }
    }

    static func exchange(_ request: URLRequest, timeout: TimeInterval) throws -> (Data, HTTPURLResponse) {
        let semaphore = DispatchSemaphore(value: 0), box = ReplyBox()
        let task = session.dataTask(with: request) { data, response, error in
            if let error { box.set(.failure(error)) }
            else if let data, let response = response as? HTTPURLResponse { box.set(.success((data, response))) }
            else { box.set(.failure(ControlError.message("ESP32 returned no HTTP response."))) }
            semaphore.signal()
        }
        task.resume()
        guard semaphore.wait(timeout: .now() + timeout) == .success, let result = box.get() else {
            task.cancel()
            throw ControlError.message("ESP32 monitor request timed out. Its result may be unknown; refresh monitor state.")
        }
        return try result.get()
    }
}
