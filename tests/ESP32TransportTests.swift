import Foundation

final class ESP32TestDiscovery: MonitorTransport {
    var calls = [[String]]()
    func run(_ arguments: [String], timeout: TimeInterval) throws -> String {
        calls.append(arguments)
        precondition(arguments == ["list"], "Local helper must never send monitor commands")
        return "[{\"serial\":\"TEST\",\"displayID\":42}]"
    }
}

final class ESP32TestNativeBrightness: NativeBrightnessControlling {
    var calls = 0
    func supports(_ displayID: UInt32) -> Bool { calls += 1; return true }
    func read(_ displayID: UInt32) throws -> Int { calls += 1; return 99 }
    func write(_ value: Int, displayID: UInt32) throws { calls += 1 }
}

actor ESP32IntentProbe {
    var calls = 0
    func current() -> Bool { calls += 1; return calls < 3 }
}

@main
struct ESP32TransportTests {
    static func rejects(_ body: () throws -> Void) {
        do { try body(); fatalError("Invalid input/reply was accepted") } catch {}
    }

    static func main() async throws {
        let settings = ESP32MonitorConfiguration(enabled: true, endpoint: "http://controller.local:8080", token: "test-token-1234567890")
        try settings.validate()
        for address in ["file:///tmp/controller", "http://user:pass@controller", "http://controller/api", "http://controller?secret=x", "http://controller#fragment", "http://controller:0"] {
            rejects { try ESP32MonitorConfiguration(enabled: true, endpoint: address, token: settings.token).validate() }
        }
        rejects { try ESP32MonitorConfiguration(enabled: true, endpoint: settings.endpoint, token: "short").validate() }
        var config = AppConfiguration()
        let legacy = try JSONDecoder().decode(AppConfiguration.self, from: JSONEncoder().encode(config))
        precondition(legacy.esp32Monitor == nil && legacy.presets == config.presets)
        config.esp32Monitor = settings
        let restored = try JSONDecoder().decode(AppConfiguration.self, from: JSONEncoder().encode(config))
        precondition(restored.esp32Monitor == settings && restored.presets == config.presets)

        var observationAvailable = true
        var identity = "TEST"
        let observations = ESP32MonitorTransport(configuration: settings, exchange: { request, _ in
            precondition(request.httpMethod == "GET" && request.url!.path == "/api/v1/observation")
            let fields: [String: Any] = ["version": 1, "available": observationAvailable, "quiet": true, "ageMs": 120_000,
                                         "inputEpoch": 7, "serial": identity, "main": 17, "layout": 0, "secondary": 25, "power": 1]
            let response = HTTPURLResponse(url: request.url!, statusCode: 200, httpVersion: nil, headerFields: nil)!
            return (try JSONSerialization.data(withJSONObject: fields), response)
        })
        let snapshot = try await observations.observation(serial: "TEST")
        precondition(snapshot?.inputEpoch == 7 && snapshot?.quiet == true && snapshot!.observedAt.timeIntervalSinceNow < -119)
        observationAvailable = false
        do { _ = try await observations.observation(serial: "TEST"); fatalError("Unavailable snapshot accepted") } catch {}
        observationAvailable = true; identity = "OTHER"
        do { _ = try await observations.observation(serial: "TEST"); fatalError("Wrong monitor accepted") } catch {}
        let mismatched = await observations.connection(serial: "TEST")
        precondition(mismatched == .rejected)
        observationAvailable = false
        let waiting = await observations.connection(serial: "TEST")
        precondition(waiting == .online, "An unavailable monitor snapshot is not a network outage")
        var probes = 0
        let probe = ESP32MonitorTransport(configuration: settings, exchange: { request, _ in
            precondition(request.httpMethod == "GET" && request.url!.path == "/api/v1/observation")
            precondition(request.value(forHTTPHeaderField: "Authorization") == "Bearer " + settings.token)
            probes += 1
            if probes <= 3 { throw URLError(.timedOut) }
            let code = probes == 4 ? 200 : 401
            let data = Data(#"{"version":1,"serial":"TEST","available":true}"#.utf8)
            return (data, HTTPURLResponse(url: request.url!, statusCode: code, httpVersion: nil, headerFields: nil)!)
        })
        let offline = await probe.connection(serial: "TEST")
        precondition(offline == .offline && probes == 2)
        let transient = await probe.connection(serial: "TEST")
        precondition(transient == .online && probes == 4)
        let unauthorized = await probe.connection(serial: "TEST")
        precondition(unauthorized == .rejected && probes == 5)
        print("PASS: offline detection, transient recovery, identity and authentication checks without DDC")
        var silentEnabled = false
        var silentFault = ""
        var silentMethods = [String]()
        let silent = ESP32MonitorTransport(configuration: settings, exchange: { request, _ in
            precondition(request.url!.path == "/api/v1/hdmi/silent")
            precondition(request.value(forHTTPHeaderField: "Authorization") == "Bearer " + settings.token)
            silentMethods.append(request.httpMethod!)
            if request.httpMethod == "PUT" {
                let body = try JSONSerialization.jsonObject(with: request.httpBody!) as! [String: Any]
                precondition(body.count == 2 && body["version"] as? Int == 1)
                silentEnabled = body["enabled"] as! Bool
            } else { precondition(request.httpMethod == "GET" && request.httpBody == nil) }
            let reply: [String: Any] = ["ok": silentFault != "rejected", "version": silentFault == "version" ? 2 : 1,
                "enabled": silentFault == "mismatch" ? !silentEnabled : silentEnabled,
                "active": silentFault == "invalidActive" ? true : false]
            return (try JSONSerialization.data(withJSONObject: reply), HTTPURLResponse(url: request.url!, statusCode: silentFault == "missing" ? 404 : 200, httpVersion: nil, headerFields: nil)!)
        })
        let silentOff = try silent.silentHDMI(); precondition(!silentOff.enabled)
        let silentOn = try silent.silentHDMI(enabled: true); precondition(silentOn.enabled)
        let otherMac = ESP32MonitorTransport(configuration: settings, exchange: silent.exchange)
        let sharedSilent = try otherMac.silentHDMI(); precondition(sharedSilent.enabled)
        let silentDisabled = try silent.silentHDMI(enabled: false); precondition(!silentDisabled.enabled)
        precondition(silentMethods == ["GET", "PUT", "GET", "PUT"])
        for fault in ["missing", "rejected", "version", "mismatch", "invalidActive"] {
            silentFault = fault; rejects { _ = try silent.silentHDMI(enabled: false) }
        }
        rejects { _ = try silent.silentHDMI(timeout: .infinity) }

        var cecEnabled = false
        var cecFault = ""
        var cecMethods = [String]()
        let cec = ESP32MonitorTransport(configuration: settings, exchange: { request, _ in
            precondition(request.url!.path == "/api/v1/hdmi/cec")
            precondition(request.value(forHTTPHeaderField: "Authorization") == "Bearer " + settings.token)
            cecMethods.append(request.httpMethod!)
            if request.httpMethod == "PUT" {
                let body = try JSONSerialization.jsonObject(with: request.httpBody!) as! [String: Any]
                precondition(body.count == 2 && body["version"] as? Int == 1)
                cecEnabled = body["enabled"] as! Bool
            } else { precondition(request.httpMethod == "GET" && request.httpBody == nil) }
            let reply: [String: Any] = ["ok": cecFault != "rejected", "version": cecFault == "version" ? 2 : 1,
                "enabled": cecFault == "mismatch" ? !cecEnabled : cecEnabled, "gpio": 10,
                "logicalAddress": cecFault == "address" ? 16 : -1, "targetAddress": -1,
                "state": cecEnabled ? "idle" : "disabled", "acknowledgedFrames": 0, "failures": 0]
            return (try JSONSerialization.data(withJSONObject: reply), HTTPURLResponse(url: request.url!, statusCode: cecFault == "missing" ? 404 : 200, httpVersion: nil, headerFields: nil)!)
        })
        let cecOff = try cec.hdmiCEC(); precondition(!cecOff.enabled)
        let cecOn = try cec.hdmiCEC(enabled: true); precondition(cecOn.enabled)
        let cecReload = try cec.hdmiCEC(); precondition(cecReload.enabled)
        let cecDisabled = try cec.hdmiCEC(enabled: false); precondition(!cecDisabled.enabled)
        precondition(cecMethods == ["GET", "PUT", "GET", "PUT"])
        for fault in ["missing", "rejected", "version", "address", "mismatch"] {
            cecFault = fault; rejects { _ = try cec.hdmiCEC(enabled: true) }
        }

        let local = ESP32TestDiscovery()
        var registers = [0xe9: 0, 0x60: 0x1119, 0xe8: 0x0f, 0xd6: 1, 0x10: 70, 0x66: 1]
        var writes = [(Int, Int)]()
        var mode = "normal"
        var controllerWarning: String? = "Test Mac is not connected"
        var requests = 0
        var selectedTarget: DisplayPreset?
        let transport = ESP32MonitorTransport(configuration: settings, localDiscovery: local, exchange: { request, timeout in
            requests += 1
            precondition(request.httpMethod == "POST" && ["/api/v1/ddc", "/api/v1/presets/apply"].contains(request.url!.path))
            precondition(request.value(forHTTPHeaderField: "Authorization") == "Bearer " + settings.token)
            precondition(timeout > 0)
            let command = try JSONSerialization.jsonObject(with: request.httpBody!) as! [String: Any]
            precondition(command["version"] as? Int == 1)
            var reply: [String: Any] = ["version": 1, "requestID": command["requestID"]!, "ok": true]
            if request.url!.path == "/api/v1/presets/apply" {
                let target = selectedTarget!
                precondition(command["presetID"] as? String == target.id.uuidString && command["target"] == nil)
                registers[0x60] = target.main.code; registers[0xe8] = target.secondary.code; registers[0xe9] = target.layout.code
                reply["state"] = ["layout": target.layout.code, "main": target.main.code, "secondary": target.secondary.code, "power": 1]
                reply["verified"] = true
                reply["wakeWarning"] = controllerWarning
            } else if command["operation"] as? String == "list" {
                reply["monitors"] = [["serial": "TEST", "name": "DELL U4025QW", "model": "U4025QW", "displayID": 999]]
            } else {
                let register = command["register"] as! Int
                reply["serial"] = command["serial"]
                reply["register"] = register
                if command["operation"] as? String == "write" {
                    let value = command["value"] as! Int
                    writes.append((register, value)); registers[register] = value
                } else { reply["value"] = registers[register] ?? 0 }
            }
            switch mode {
            case "wrong-id": reply["requestID"] = UUID().uuidString
            case "wrong-serial": reply["serial"] = "OTHER"
            case "wrong-register": reply["register"] = 255
            case "bad-value": reply["value"] = -1
            case "version": reply["version"] = 2
            case "rejected": reply["ok"] = false
            case "power-read-failure": if command["register"] as? Int == 0xd6 { throw URLError(.timedOut) }
            case "timeout": throw URLError(.timedOut)
            default: break
            }
            let status = mode == "unauthorized" ? 401 : 200
            return (try JSONSerialization.data(withJSONObject: reply), HTTPURLResponse(url: request.url!, statusCode: status, httpVersion: nil, headerFields: nil)!)
        })
        let discovered = try ConnectedMonitor.decode(transport.run(["list"], timeout: 1))
        precondition(discovered.count == 1 && discovered[0].displayID == 42, "Only local discovery supplies CG display identity")
        precondition(local.calls == [["list"]])
        for fault in ["wrong-id", "wrong-serial", "wrong-register", "bad-value", "version", "rejected", "timeout", "unauthorized"] {
            mode = fault
            rejects { _ = try transport.run(["read", "TEST", "0x10"], timeout: 0.1) }
        }
        precondition(local.calls == [["list"]], "Network failures must not fall back to native DDC")
        mode = "normal"
        let beforeInvalid = requests
        for arguments in [["erase"], ["read", "TEST", "256"], ["write", "TEST", "0x10", "65536"], ["read", "", "0x10"]] {
            rejects { _ = try transport.run(arguments, timeout: 1) }
        }
        precondition(requests == beforeInvalid)
        let native = ESP32TestNativeBrightness()
        let journal = TransitionJournal(url: FileManager.default.temporaryDirectory.appendingPathComponent("esp32-test-\(UUID()).jsonl"))
        defer { try? FileManager.default.removeItem(at: journal.url) }
        let engine = MonitorEngine(transport: transport, timing: EngineTiming(transition: 2, discovery: 1, command: 0.2, poll: 0.001, initialSettle: 0), journal: journal, nativeBrightness: native)
        let brightness = try await engine.writePicture(0x10, value: 45, serial: "TEST", displayID: 42)
        precondition(brightness == 45 && native.calls == 0 && writes.last?.0 == 0x10, "Remote brightness must bypass native macOS brightness")
        let sample = try await engine.sampleNativeBrightness(serial: "TEST", displayID: 42)
        precondition(sample == nil && native.calls == 0)
        let status = try await engine.status(serial: "TEST")
        precondition(status.localInput == nil, "HDMI control-port identity must not be suggested as this Mac's input")
        config.monitorSerial = "TEST"; config.inputConfirmed = true; config.localInput = .thunderbolt; config.keepLocalVisible = false
        let hidden = DisplayPreset(name: "HDMI only", layout: .full, main: .hdmi, secondary: .dp)
        selectedTarget = hidden
        let beforeApply = requests
        let result = try await engine.apply(hidden, configuration: config, request: UUID(), isCurrent: { true }, progress: { _ in })
        precondition(requests == beforeApply + 1, "Preset selection must only submit its ID; all DDC reads/writes and verification belong to ESP32")
        guard case .verified(let actual) = result, actual.matches(hidden) else { fatalError("A hidden Mac must still receive remote verification") }
        let controller: MonitorControlling = engine
        let wakeWarning = await controller.controllerWakeWarning()
        precondition(wakeWarning == controllerWarning)
        controllerWarning = nil
        _ = try await engine.apply(hidden, configuration: config, request: UUID(), isCurrent: { true }, progress: { _ in })
        let clearedWarning = await engine.controllerWakeWarning()
        precondition(clearedWarning == nil)
        precondition(local.calls == [["list"]])
        var pairingReply: [String: Any] = ["ok": true, "queued": true, "qrCode": "MT:DEVELOPMENT", "manualCode": "34970112332"]
        let pairing = ESP32MonitorTransport(configuration: settings, exchange: { request, _ in
            precondition(request.httpMethod == "POST")
            precondition(request.url?.absoluteString == "http://controller.local:8080/api/v1/matter/pairing")
            precondition(request.value(forHTTPHeaderField: "Authorization") == "Bearer " + settings.token)
            return (try JSONSerialization.data(withJSONObject: pairingReply), HTTPURLResponse(url: request.url!, statusCode: 200, httpVersion: nil, headerFields: nil)!)
        })
        let pairingInfo = try pairing.openMatterPairing()
        precondition(pairingInfo.manualCode == "34970112332")
        pairingReply["queued"] = false
        rejects { _ = try pairing.openMatterPairing() }
        pairingReply["queued"] = true
        pairingReply["manualCode"] = "short"
        rejects { _ = try pairing.openMatterPairing() }
        pairingReply["manualCode"] = "34970112332"
        pairingReply["qrCode"] = "https://unexpected.example/"
        rejects { _ = try pairing.openMatterPairing() }
        var nativePairing: [String: Any] = ["ok": true, "queued": true, "protocol": "homekit", "qrCode": "X-HM://000000000ABCD", "manualCode": "123-45-679", "paired": false]
        let nativeHome = ESP32MonitorTransport(configuration: settings, exchange: { request, _ in
            precondition(request.httpMethod == "GET" && request.url?.path == "/api/v1/homekit/pairing")
            precondition(request.value(forHTTPHeaderField: "Authorization") == "Bearer " + settings.token)
            return (try JSONSerialization.data(withJSONObject: nativePairing), HTTPURLResponse(url: request.url!, statusCode: 200, httpVersion: nil, headerFields: nil)!)
        })
        let nativeInfo = try nativeHome.openHomePairing()
        precondition(nativeInfo.homeProtocol == "homekit" && nativeInfo.paired == false)
        nativePairing["qrCode"] = "MT:wrong-protocol"
        rejects { _ = try nativeHome.openHomePairing() }
        nativePairing["qrCode"] = "X-HM://000000000ABCD"; nativePairing["manualCode"] = "123-45-short"
        rejects { _ = try nativeHome.openHomePairing() }
        let original = DisplayPreset(id: UUID(), name: "DP + HDMI", layout: .largeLeft, main: .dp, secondary: .hdmi)
        let remoteRow: [String: Any] = ["id": original.id.uuidString.lowercased(), "name": original.name, "layout": 42, "main": 15, "secondary": 17, "endpoint": 3]
        var document: [String: Any] = ["ok": true, "version": 1, "revision": 7, "serial": "TEST", "presets": [remoteRow]]
        var presetHTTPStatus = 200
        let presetClient = ESP32MonitorTransport(configuration: settings, exchange: { request, _ in
            precondition(request.url?.path == "/api/v1/presets")
            precondition(request.value(forHTTPHeaderField: "Authorization") == "Bearer " + settings.token)
            if request.httpMethod == "PUT" {
                let body = try JSONSerialization.jsonObject(with: request.httpBody!) as! [String: Any]
                precondition(body["expectedRevision"] as? Int == 7 && body["serial"] as? String == "TEST")
                precondition(UUID(uuidString: body["requestID"] as! String) != nil)
                precondition((body["presets"] as! [[String: Any]])[0]["layout"] as? Int == 42)
            } else { precondition(request.httpMethod == "GET") }
            return (try JSONSerialization.data(withJSONObject: document), HTTPURLResponse(url: request.url!, statusCode: presetHTTPStatus, httpVersion: nil, headerFields: nil)!)
        })
        let fetched = try presetClient.presets()
        let merged = try fetched.mergingShortcuts(from: [original])
        precondition(fetched.revision == 7 && merged == [original])
        let saved = try presetClient.savePresets([original], serial: "TEST", expectedRevision: 7)
        precondition(saved.presets.first?.id == original.id)
        presetHTTPStatus = 409
        rejects { _ = try presetClient.savePresets([original], serial: "TEST", expectedRevision: 7) }
        presetHTTPStatus = 200
        document["presets"] = [remoteRow, remoteRow]
        rejects { _ = try presetClient.presets() }
        document["presets"] = [remoteRow]; document["revision"] = -1
        rejects { _ = try presetClient.presets() }
        document["revision"] = 7; document["version"] = 2
        rejects { _ = try presetClient.presets() }
        rejects { _ = try presetClient.savePresets([original, original], serial: "TEST", expectedRevision: 7) }
        // Real protocol lifecycle: queued != verified, polling preserves UUID,
        // loss of the client never cancels the autonomous preset or replays SET.
        var applyPosts = 0, polls = 0, cancellations = 0
        var asyncID = UUID(), losePoll = false
        let asyncClient = ESP32MonitorTransport(configuration: settings, exchange: { request, _ in
            var reply: [String: Any] = ["version": 1, "ok": true]
            if request.url!.path == "/api/v1/presets/apply" {
                precondition(request.value(forHTTPHeaderField: "Prefer") == "respond-async")
                let body = try JSONSerialization.jsonObject(with: request.httpBody!) as! [String: Any]
                precondition(Set(body.keys) == ["version", "requestID", "serial", "presetID"])
                precondition(body["presetID"] as? String == original.id.uuidString)
                asyncID = UUID(uuidString: body["requestID"] as! String)!
                applyPosts += 1; reply["queued"] = true
            } else {
                precondition(URLComponents(url: request.url!, resolvingAgainstBaseURL: false)!.queryItems!.first!.value == asyncID.uuidString)
                if request.url!.path.hasSuffix("cancel") { cancellations += 1 }
                else {
                    if losePoll { throw URLError(.networkConnectionLost) }
                    polls += 1; reply["verified"] = true
                    reply["state"] = ["layout": original.layout.code, "main": original.main.code, "secondary": original.secondary.code, "power": 1]
                }
            }
            reply["requestID"] = asyncID.uuidString
            return (try JSONSerialization.data(withJSONObject: reply), HTTPURLResponse(url: request.url!, statusCode: reply["queued"] != nil ? 202 : 200, httpVersion: nil, headerFields: nil)!)
        })
        _ = try await asyncClient.applyPreset(original, serial: "TEST", request: UUID(), timeout: 1, isCurrent: { true })
        precondition(applyPosts == 1 && polls == 1 && cancellations == 0)
        let selection = ESP32IntentProbe()
        do {
            _ = try await asyncClient.applyPreset(original, serial: "TEST", request: UUID(), timeout: 1, isCurrent: { await selection.current() })
            fatalError("A superseded queued preset was accepted as verified")
        } catch is CancellationError {}
        precondition(applyPosts == 2 && polls == 1 && cancellations == 0)
        losePoll = true
        do {
            _ = try await asyncClient.applyPreset(original, serial: "TEST", request: UUID(), timeout: 1, isCurrent: { true })
            fatalError("Lost connection reported success")
        } catch {}
        precondition(applyPosts == 3 && cancellations == 0, "Loss of the Mac must not cancel the ESP32 preset")
        var powerID = UUID(), powerPosts = 0, powerPolls = 0, powerCancels = 0
        var powerFault = ""
        let powerClient = ESP32MonitorTransport(configuration: settings, exchange: { request, timeout in
            precondition(timeout > 0 && timeout <= 3)
            var reply: [String: Any] = ["version": 1, "ok": true]
            if request.url!.path == "/api/v1/ddc" {
                precondition(request.value(forHTTPHeaderField: "Prefer") == "respond-async")
                let body = try JSONSerialization.jsonObject(with: request.httpBody!) as! [String: Any]
                precondition(body["operation"] as? String == "write" && body["register"] as? Int == 214 && body["value"] as? Int == 4)
                powerID = UUID(uuidString: body["requestID"] as! String)!; powerPosts += 1
                reply["queued"] = true
            } else {
                precondition(URLComponents(url: request.url!, resolvingAgainstBaseURL: false)!.queryItems!.first!.value == powerID.uuidString)
                if request.url!.path.hasSuffix("cancel") { powerCancels += 1 }
                else {
                    powerPolls += 1
                    reply["verified"] = powerFault != "unverified"
                    if powerFault == "pending" { reply["queued"] = true }
                    if powerFault == "rejected" { reply["ok"] = false; reply["error"] = "power_not_verified" }
                }
            }
            reply["requestID"] = powerFault == "wrong-id" ? UUID().uuidString : powerID.uuidString
            return (try JSONSerialization.data(withJSONObject: reply), HTTPURLResponse(url: request.url!, statusCode: reply["queued"] != nil ? 202 : 200, httpVersion: nil, headerFields: nil)!)
        })
        let powerEngine = MonitorEngine(transport: powerClient, timing: EngineTiming(), journal: journal)
        try await powerEngine.setPower(false, serial: "TEST")
        precondition(powerPosts == 1 && powerPolls == 1 && powerCancels == 0)
        for fault in ["unverified", "rejected", "wrong-id", "pending"] {
            powerFault = fault
            do {
                _ = try await powerClient.setPower(false, serial: "TEST", request: UUID(), timeout: 0.2)
                fatalError("Invalid or expired power receipt accepted")
            } catch {}
        }
        precondition(powerPosts == 5 && powerCancels == 4, "Failed power operations must cancel their exact UUID without reposting SET")
        print("PASS: asynchronous power verification, rejection of unverified receipts, bounded timeout and exact cancellation")
        var canonical = try JSONDecoder().decode(ESP32MonitorTransport.PresetDocument.self, from: JSONSerialization.data(withJSONObject: ["ok": true, "version": 1, "revision": 8, "serial": "TEST", "presets": [remoteRow]]))
        precondition(canonical.matches([original], serial: "TEST", wakeInputs: nil))
        canonical.wakeInputs = ["dp": "AA:BB:CC:DD:EE:FF"]
        precondition(!canonical.matches([original], serial: "TEST", wakeInputs: [:]))
        precondition(canonical.matches([original], serial: "TEST", wakeInputs: ["dp": "aa:bb:cc:dd:ee:ff"]))
        mode = "power-read-failure"
        let unknownPower = try await engine.status(serial: "TEST")
        precondition(unknownPower.power == nil && !unknownPower.isPoweredOn)
        mode = "normal"
        print("PASS: preset-ID-only dispatch, controller-owned verification, client-loss isolation, queued receipts and unknown power")
        print("PASS: ordered ESP32 presets, stable UUIDs, schema rejection and concurrent-edit conflicts")
        print("PASS: ESP32 protocol, identity, configuration compatibility, failure isolation, native brightness bypass and hidden-input verification")

        // Optional real URLSession check against a local HTTP fixture. The normal
        // suite has no network/hardware dependency. Never point this at hardware:
        // it writes a test register and deliberately exercises failing requests.
        if let endpoint = ProcessInfo.processInfo.environment["OPENDDPM_TEST_ESP32_ENDPOINT"] {
            let fixture = ESP32MonitorTransport(configuration: ESP32MonitorConfiguration(enabled: true, endpoint: endpoint, token: settings.token))
            let before = try fixture.run(["read", "TEST", "0x10"], timeout: 1)
            precondition(before == "70")
            _ = try fixture.run(["write", "TEST", "0x10", "45"], timeout: 1)
            let after = try fixture.run(["read", "TEST", "0x10"], timeout: 1)
            precondition(after == "45")
            rejects { _ = try fixture.run(["read", "TEST", "0xfe"], timeout: 1) }
            let started = ProcessInfo.processInfo.systemUptime
            rejects { _ = try fixture.run(["read", "TEST", "0xfd"], timeout: 0.05) }
            precondition(ProcessInfo.processInfo.systemUptime - started < 0.5)
            print("PASS: real HTTP exchange, read/write/readback, redirect refusal and bounded timeout")
        }
    }
}
