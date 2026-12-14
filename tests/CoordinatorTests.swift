import Foundation

final class ModelTransport: MonitorTransport {
    var state = MonitorStatus(mode: 0x24, main: .dp, secondary: .thunderbolt, localInput: .dp)
    var writes: [Int] = []
    var onWrite: (() -> Void)?
    var reads = 0
    var invalidReads = 0
    var offline = false
    var ambiguousWrite = false
    var readsAfterHidden = 0
    var hidden = false
    func run(_ args: [String], timeout: TimeInterval) throws -> String {
        if offline { throw ControlError.message("offline") }
        if args[0] == "list" { return "[]" }
        let register = Int(args[2].dropFirst(2), radix: 16)!
        if args[0] == "read" {
            reads += 1
            if hidden { readsAfterHidden += 1; throw ControlError.message("hidden") }
            if invalidReads > 0 { invalidReads -= 1; return "65535" }
            switch register {
            case 0xe9: return String(state.mode)
            case 0x60: return String(0x0f00 | state.main.code)
            case 0xd6: return String(state.power ?? 1)
            default: return String(state.secondary?.code ?? 0xffff)
            }
        }
        writes.append(register)
        let value = Int(args[3].dropFirst(2), radix: 16)!
        switch register {
        case 0xe9: state.mode = value
        case 0xd6: state.power = value
        case 0x60:
            let input = VideoInput(code: value)!
            if state.secondary == input { state.secondary = state.main }
            state.main = input
        default: state.secondary = VideoInput(code: value)
        }
        hidden = state.main != .dp && (state.mode == 0 || state.secondary != .dp)
        onWrite?()
        if ambiguousWrite { ambiguousWrite = false; throw ControlError.message("reply lost after accepted write") }
        return ""
    }
}

actor GatedEngine: MonitorControlling {
    nonisolated let completesPresetWithoutMacSession: Bool
    init(remote: Bool = false) { completesPresetWithoutMacSession = remote }
    var started: [UUID] = []
    var active = 0
    var maxActive = 0
    var gate: CheckedContinuation<Void, Never>?
    var fail = false
    var current = MonitorStatus(mode: 0, main: .dp, secondary: nil, localInput: .dp)
    func discover() -> [ConnectedMonitor] { [] }
    func status(serial: String) -> MonitorStatus { current }
    var stalePowerReadback = false
    func useStalePowerReadback() { stalePowerReadback = true }
    func changeObservedInput() { current.main = .thunderbolt; current.secondary = .dp; current.mode = 0x24 }
    func setPower(_ on: Bool, serial: String) async throws { if !stalePowerReadback { current.power = on ? 1 : 4 } }
    func apply(_ preset: DisplayPreset, configuration: AppConfiguration, request: UUID,
               isCurrent: @escaping @Sendable () async -> Bool,
               willWrite: @escaping @Sendable () async -> Bool,
               progress: @escaping @Sendable (String) async -> Void) async throws -> ApplyResult {
        active += 1; maxActive = max(active, maxActive); started.append(preset.id)
        await withCheckedContinuation { gate = $0 }
        active -= 1
        if fail { fail = false; throw ControlError.message("stale failure") }
        guard await isCurrent() else { return .superseded }
        current = MonitorStatus(mode: preset.layout.code, main: preset.main, secondary: preset.layout == .full ? nil : preset.secondary, localInput: .dp)
        return .verified(current)
    }
    func release(failure: Bool = false) { fail = failure; let continuation = gate; gate = nil; continuation?.resume() }
}

actor CurrentSwitch {
    var checks = 0
    func current() -> Bool { checks += 1; return checks < 4 }
}

@main
@MainActor
struct CoordinatorTests {
    static var count = 0
    static func check(_ condition: @autoclosure () -> Bool, _ text: String) {
        count += 1
        if !condition() { fputs("FAIL: \(text)\n", stderr); exit(1) }
    }
    static func waitForStart(_ engine: GatedEngine, _ count: Int) async {
        for _ in 0..<200 { if await engine.started.count >= count { return }; try? await Task.sleep(nanoseconds: 5_000_000) }
        check(false, "worker starts")
    }
    static func drain(_ coordinator: PresetCoordinator) async {
        for _ in 0..<200 { if !coordinator.busy { return }; try? await Task.sleep(nanoseconds: 5_000_000) }
        check(false, "worker drains")
    }
    static func checkLocalReconnect(configuration: AppConfiguration, journal: TransitionJournal) async throws {
        // The Dell swaps the split inputs before it can turn off split mode.
        // Either step may disconnect the only display and lock the Mac.
        let target = configuration.presets[0]
        for timeout in [false, true] {
            let transport = ModelTransport()
            transport.state = MonitorStatus(mode: 0x24, main: .thunderbolt, secondary: .dp, localInput: .dp)
            let timing = EngineTiming(transition: 2, discovery: 0.2, command: 0.1, poll: 0.002, initialSettle: 0.04)
            let engine = MonitorEngine(transport: transport, timing: timing, journal: journal)
            let coordinator = PresetCoordinator(engine: engine, journal: journal,
                                                reconnectWindow: timeout ? .milliseconds(250) : .seconds(12))
            transport.onWrite = { [weak coordinator] in
                Task { @MainActor in coordinator?.setAvailability("Display detached") }
            }
            let id = try coordinator.submit(target, configuration: configuration)
            for step in 1...(timeout ? 1 : 2) {
                for _ in 0..<150 {
                    if coordinator.waitingForUnlock { break }
                    try await Task.sleep(for: .milliseconds(5))
                }
                check(coordinator.waitingForUnlock && coordinator.state.phase == "unavailable",
                      "Reconfiguration suspends the local operation until an unlock event")
                let before = transport.reads
                if !timeout && step == 1 {
                    coordinator.setAvailability(nil)
                    coordinator.setAvailability("Locked again")
                }
                try await Task.sleep(for: .milliseconds(10))
                check(transport.writes.count == step && transport.reads == before, "No DDC activity during lock")
                do {
                    _ = try coordinator.submit(configuration.presets[1], configuration: configuration)
                    check(false, "Locked Mac accepted a new preset")
                } catch { check(true, "Lock still rejects other commands") }
                if timeout { break }
                coordinator.setAvailability(nil)
                coordinator.setAvailability(nil) // Wake and unlock can both report an active session.
                for _ in 0..<100 where coordinator.waitingForUnlock { await Task.yield() }
                check(!coordinator.waitingForUnlock, "Unlock releases the pending step without waiting for a timer tick")
            }
            await drain(coordinator)
            if timeout {
                coordinator.setAvailability(nil)
                coordinator.refresh(configuration: configuration)
                await drain(coordinator)
                check(transport.writes == [0x60], "Late unlock never continues the expired request")
                check(coordinator.receipts.first?.phase == "failed", "Timeout has a terminal receipt")
            } else {
                check(transport.writes == [0x60, 0xe9], "Each step executes exactly once across two reconnects")
                check(coordinator.receipts.count == 1 && coordinator.receipts.first?.id == id &&
                      coordinator.receipts.first?.phase == "verified", "The original request completes")
                check(coordinator.state.monitor?.matches(target) == true, "Verified full-screen DisplayPort")
            }
        }
    }
    static func checkSplitReconnect(configuration: AppConfiguration, journal: TransitionJournal) async throws {
        // The Dell restores a remembered Thunderbolt secondary when split mode
        // is enabled. Only the main input swap is still needed after unlocking.
        let target = DisplayPreset(name: "Work + personal", layout: .equal, main: .thunderbolt, secondary: .dp)
        let transport = ModelTransport()
        transport.state = MonitorStatus(mode: 0, main: .dp, secondary: .thunderbolt, localInput: .dp)
        let timing = EngineTiming(transition: 0.35, discovery: 0.2, command: 0.1, poll: 0.002, initialSettle: 0.02)
        let engine = MonitorEngine(transport: transport, timing: timing, journal: journal)
        let coordinator = PresetCoordinator(engine: engine, journal: journal)
        transport.onWrite = { [weak coordinator] in
            Task { @MainActor in coordinator?.setAvailability("Display detached") }
        }
        let id = try coordinator.submit(target, configuration: configuration)
        for step in 1...2 {
            for _ in 0..<200 {
                if coordinator.waitingForUnlock { break }
                try await Task.sleep(for: .milliseconds(5))
            }
            check(coordinator.waitingForUnlock, "Switch to split mode suspends during display changes")
            try await Task.sleep(for: .milliseconds(240))
            check(transport.writes.count == step, "No step runs before unlock")
            coordinator.setAvailability(nil)
        }
        await drain(coordinator)
        check(transport.writes == [0xe9, 0x60], "Skip the secondary input already restored by the Dell")
        check(coordinator.state.monitor?.matches(target) == true, "Verify both inputs in order after the split")
        check(coordinator.receipts.first?.id == id && coordinator.receipts.first?.phase == "verified",
              "Unlock time does not exhaust the active monitor budget")
    }
    static func checkSessionRecovery(configuration: AppConfiguration, journal: TransitionJournal) async throws {
        let engine = GatedEngine(), coordinator = PresetCoordinator(engine: engine, journal: journal)
        let preset = configuration.presets[1]
        var liveReason: String? = "Mac locked"
        coordinator.availabilityProvider = { liveReason }
        coordinator.setAvailability("Mac asleep")
        // didWake arrived while locked; the subsequent unlock notification is lost.
        coordinator.refresh(configuration: configuration)
        check(coordinator.state.phase == "unavailable", "wake while locked stays unavailable")
        do { _ = try coordinator.submit(preset, configuration: configuration); check(false, "live lock rejects requests") }
        catch { check(error.localizedDescription == "Mac locked", "request checks the current lock reason") }
        let beforeUnlock = await engine.started
        check(beforeUnlock.isEmpty && coordinator.receipts.isEmpty, "locked requests never reach the engine")
        liveReason = nil
        let recovered = try coordinator.submit(preset, configuration: configuration)
        await waitForStart(engine, 1); await engine.release(); await drain(coordinator)
        check(coordinator.receipts.first { $0.id == recovered }?.phase == "verified", "first request after missed unlock succeeds")
        check(coordinator.state.error == nil, "recovery clears the stale lock error")

        // A fresh lock must be enforced even when its notification was also lost.
        liveReason = "Session off console"
        do { _ = try coordinator.submit(preset, configuration: configuration); check(false, "inactive session rejects requests") }
        catch { check(error.localizedDescription == liveReason, "live session overrides previously available state") }
        coordinator.refresh(configuration: configuration)
        check(coordinator.state.phase == "unavailable", "refresh cannot clear a real session restriction")
        liveReason = nil
        coordinator.refresh(configuration: configuration); await drain(coordinator)
        check(coordinator.state.phase == "verified", "refresh also recovers after a missed unlock")
        let afterRecovery = await engine.started
        check(afterRecovery == [preset.id], "recovery never replays a preset automatically")
        let trace = try String(contentsOf: journal.url, encoding: .utf8)
        check(trace.contains("request-rejected") && trace.contains("session-available") && trace.contains("session-unavailable"), "journal records session changes and rejected requests without an in-flight transition")
    }
    static func checkRemoteSessionLoss(configuration: AppConfiguration, journal: TransitionJournal) async throws {
        let engine = GatedEngine(remote: true), coordinator = PresetCoordinator(engine: engine, journal: journal)
        var clientWakeQueries = 0
        coordinator.wakeConfigurationProvider = { clientWakeQueries += 1; return nil }
        let a = configuration.presets[0], b = configuration.presets[1]
        let id = try coordinator.submit(b, configuration: configuration)
        await waitForStart(engine, 1)
        coordinator.setAvailability("Display transition locked Mac")
        check(coordinator.busy, "dispatched remote preset survives session loss")
        do { _ = try coordinator.submit(a, configuration: configuration); check(false, "new remote request while locked") }
        catch { check(true, "session loss still rejects new requests") }
        await engine.release(); await drain(coordinator)
        check(coordinator.receipts.first { $0.id == id }?.phase == "verified", "remote receipt completes after session loss")
        check(coordinator.state.phase == "unavailable" && coordinator.state.observedAt == nil, "remote completion does not pretend the Mac is unlocked")
        coordinator.setAvailability(nil); coordinator.refresh(configuration: configuration); await drain(coordinator)
        check(coordinator.state.verifiedPresetID == b.id, "unlock refresh reconciles the completed preset")
        let started = await engine.started
        check(started == [b.id], "unlock does not replay the remote preset")
        check(clientWakeQueries == 0, "ESP32 transitions and observed changes never run Mac-side Wake")

        let old = try coordinator.submit(a, configuration: configuration)
        await waitForStart(engine, 2); coordinator.setAvailability("locked")
        coordinator.setAvailability(nil)
        let newer = try coordinator.submit(b, configuration: configuration)
        await engine.release(); await waitForStart(engine, 3); await engine.release(); await drain(coordinator)
        check(coordinator.receipts.first { $0.id == old }?.phase == "superseded", "new intent still cancels the old remote preset")
        check(coordinator.receipts.first { $0.id == newer }?.phase == "verified", "new remote intent wins after unlock")

        var waiting = true
        coordinator.beforeTransition = { while waiting { try? await Task.sleep(nanoseconds: 1_000_000) } }
        let queued = try coordinator.submit(a, configuration: configuration)
        await Task.yield(); coordinator.setAvailability("locked before dispatch"); waiting = false
        await drain(coordinator)
        check(coordinator.receipts.first { $0.id == queued }?.phase == "failed", "undispatched remote work is cancelled on lock")
        let finalStarted = await engine.started
        check(finalStarted.count == 3, "locked queued work never reaches the remote engine")
    }
    static func checkPreviousAfterLaunch(configuration: AppConfiguration, journal: TransitionJournal) async throws {
        var pair = configuration; pair.presets = Array(configuration.presets.prefix(2))
        let a = pair.presets[0], b = pair.presets[1]
        let engine = GatedEngine(), coordinator = PresetCoordinator(engine: engine, journal: journal)
        check(coordinator.state.previousPreset(in: pair)?.id == a.id, "fresh launch chooses first eligible preset before readback")
        coordinator.refresh(configuration: pair); await drain(coordinator)
        check(coordinator.state.verifiedPresetID == a.id && coordinator.state.previousPresetID == nil, "startup readback does not invent previous history")
        let target = coordinator.state.previousPreset(in: pair)
        check(target?.id == b.id, "first previous after restart selects the other preset")
        _ = try coordinator.submit(target!, configuration: pair)
        await waitForStart(engine, 1); await engine.release(); await drain(coordinator)
        check(coordinator.state.verifiedPresetID == b.id, "fallback previous is verified normally")
        let back = coordinator.state.previousPreset(in: pair)
        check(back?.id == a.id, "second previous returns to the original preset")
        _ = try coordinator.submit(back!, configuration: pair)
        await waitForStart(engine, 2); await engine.release(); await drain(coordinator)
        check(coordinator.state.verifiedPresetID == a.id, "two-preset toggle works in both directions")

        var state = TransitionState(); state.verifiedPresetID = a.id; state.previousPresetID = configuration.presets[2].id
        check(state.previousPreset(in: configuration)?.id == configuration.presets[2].id, "recorded history takes priority over fallback order")
        check(state.previousPreset(in: pair)?.id == b.id, "deleted historical preset falls back to another configured preset")
        state.previousPresetID = a.id
        check(state.previousPreset(in: pair)?.id == b.id, "previous never selects the current preset")
        pair.presets = [a]
        check(state.previousPreset(in: pair) == nil, "one current preset has no alternative")
        pair.presets = []
        check(state.previousPreset(in: pair) == nil, "empty configuration has no previous preset")
        let hidden = DisplayPreset(name: "Hidden", layout: .full, main: .hdmi, secondary: .thunderbolt)
        pair.presets = [hidden, a, b]; state.previousPresetID = hidden.id
        check(state.previousPreset(in: pair)?.id == b.id, "fallback skips history and alternatives that hide this Mac")
        pair.keepLocalVisible = false
        check(state.previousPreset(in: pair)?.id == hidden.id, "explicitly allowed hidden history remains selectable")
    }
    static func main() async throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent("OpenDDPM-tests-\(UUID())")
        defer { try? FileManager.default.removeItem(at: directory) }
        let journal = TransitionJournal(url: directory.appendingPathComponent("trace.jsonl"))
        var configuration = AppConfiguration(); configuration.monitorSerial = "TEST"; configuration.inputConfirmed = true
        let a = DisplayPreset(name: "A", layout: .full, main: .dp, secondary: .thunderbolt)
        let b = DisplayPreset(name: "B", layout: .equal, main: .dp, secondary: .thunderbolt)
        let c = DisplayPreset(name: "C", layout: .largeLeft, main: .dp, secondary: .thunderbolt)
        configuration.presets = [a, b, c]
        try await checkLocalReconnect(configuration: configuration, journal: journal)
        try await checkSplitReconnect(configuration: configuration, journal: journal)
        let remoteRoute = GatedEngine(remote: true), macRoute = GatedEngine()
        let routing = PresetCoordinator(engine: remoteRoute, journal: journal)
        routing.beforeTransition = {
            check(routing.replaceEngine(macRoute), "Preflight may change routes before dispatch")
        }
        let fallbackID = try routing.submit(a, configuration: configuration)
        await waitForStart(macRoute, 1)
        check(!routing.replaceEngine(remoteRoute), "Cannot change route during a write")
        await macRoute.release()
        await drain(routing)
        let sentRemotely = await remoteRoute.started
        check(sentRemotely.isEmpty, "A fallback command is dispatched only once")
        check(routing.state.verifiedPresetID == a.id, "Local route verifies normally")
        check(routing.replaceEngine(remoteRoute), "Controller can return while idle")
        check(routing.state.observedLayout == nil && routing.state.confirmedPower == nil, "Changing routes requires new readback")
        check(routing.receipts.contains { $0.id == fallbackID && $0.phase == "verified" }, "Route changes preserve receipts")
        routing.beforeTransition = nil
        let uncertain = try routing.submit(b, configuration: configuration)
        await waitForStart(remoteRoute, 1)
        check(!routing.replaceEngine(macRoute), "Dispatched ESP32 command cannot cross transports")
        await remoteRoute.release(failure: true)
        await drain(routing)
        check(routing.replaceEngine(macRoute), "Can recover after a failed command")
        let sentLocally = await macRoute.started
        check(sentLocally == [a.id] && routing.receipts.last?.id == uncertain && routing.receipts.last?.phase == "failed",
              "No replay after an ambiguous response")
        routing.refresh(configuration: configuration, quietly: true)
        check(!routing.replaceEngine(remoteRoute), "Quiet observation must finish before switching")
        var observation = TransitionState()
        observation.monitor = MonitorStatus(mode: 0, main: .dp, secondary: nil, localInput: .dp)
        observation.phase = "verified"
        observation.verifiedPresetID = a.id
        check(observation.matchingPreset(in: configuration) == nil, "Power alone cannot verify an old layout")
        observation.observedAt = Date()
        check(observation.matchingPreset(in: configuration) == a, "Readback identifies current preset")
        var changed = configuration
        changed.presets[0].main = .hdmi
        check(observation.matchingPreset(in: changed) == nil, "Editing a source removes the verified marker")
        changed.presets[1].layout = .full
        check(observation.matchingPreset(in: changed)?.id == b.id, "New matching preset follows readback")
        observation.previousPresetID = b.id
        check(observation.previousPreset(in: changed)?.id == c.id, "Previous skips the new match and hidden presets")
        observation.phase = "failed"
        check(observation.observedLayout == nil, "Failed refresh never shows cached layout as current")
        try await checkSessionRecovery(configuration: configuration, journal: journal)
        try await checkRemoteSessionLoss(configuration: configuration, journal: journal)
        try await checkPreviousAfterLaunch(configuration: configuration, journal: journal)
        let gated = GatedEngine(), coordinator = PresetCoordinator(engine: gated, journal: journal)
        let first = try coordinator.submit(a, configuration: configuration)
        await waitForStart(gated, 1)
        let second = try coordinator.submit(b, configuration: configuration)
        let final = try coordinator.submit(c, configuration: configuration)
        let duplicate = try coordinator.submit(c, configuration: configuration)
        check(duplicate == final, "duplicate current request is coalesced")
        await gated.release(failure: true)
        await waitForStart(gated, 2)
        check(coordinator.state.error == nil, "stale failure cannot overwrite newer selection")
        await gated.release(); await drain(coordinator)
        let started = await gated.started, maxActive = await gated.maxActive
        check(started == [a.id, c.id], "pending intermediate selection is skipped")
        check(maxActive == 1, "only one transition executes")
        check(coordinator.state.verifiedPresetID == c.id && coordinator.state.requestID == final, "last request is the confirmed result")
        let waitingEngine = GatedEngine()
        let waitingCoordinator = PresetCoordinator(engine: waitingEngine, journal: journal)
        var controlsWorking = true
        waitingCoordinator.beforeTransition = {
            while controlsWorking { try? await Task.sleep(nanoseconds: 5_000_000) }
        }
        _ = try waitingCoordinator.submit(a, configuration: configuration)
        try await Task.sleep(nanoseconds: 25_000_000)
        let beforeControlsFinish = await waitingEngine.started
        check(beforeControlsFinish.isEmpty, "preset waits for the active picture/HDR operation")
        _ = try waitingCoordinator.submit(b, configuration: configuration)
        controlsWorking = false
        await waitForStart(waitingEngine, 1)
        let afterControlsFinish = await waitingEngine.started
        check(afterControlsFinish == [b.id], "latest preset wins while monitor controls finish")
        await waitingEngine.release(); await drain(waitingCoordinator)
        check(coordinator.receipts.first(where: { $0.id == first })?.phase == "superseded", "active superseded request remains terminal")
        check(coordinator.receipts.first(where: { $0.id == second })?.phase == "superseded", "queued superseded request remains terminal")
        _ = try coordinator.submit(a, configuration: configuration); await waitForStart(gated, 3); await gated.release(); await drain(coordinator)
        check(coordinator.state.previousPresetID == c.id, "previous preset is the actual prior confirmed selection")
        coordinator.refresh(configuration: configuration); await drain(coordinator)
        check(coordinator.state.previousPresetID == c.id, "refresh does not corrupt previous preset")
        let interrupted = try coordinator.submit(b, configuration: configuration)
        await waitForStart(gated, 4)
        coordinator.setAvailability("Mac locked")
        await gated.release(); await drain(coordinator)
        check(coordinator.state.phase == "unavailable", "sleep interruption cannot be overwritten by an old result")
        check(coordinator.receipts.first(where: { $0.id == interrupted })?.phase == "failed", "interrupted request has an explicit terminal result")
        do { _ = try coordinator.submit(c, configuration: configuration); check(false, "locked request rejected") } catch { check(true, "locked request rejected") }
        coordinator.setAvailability(nil); coordinator.refresh(configuration: configuration); await drain(coordinator)
        check(coordinator.state.phase == "verified", "wake refresh restores a confirmed state without an automatic preset write")
        coordinator.refresh(configuration: configuration, quietly: true)
        check(!coordinator.busy, "background HomeKit readback does not flash the UI busy state")
        for _ in 0..<5 { await Task.yield() }
        var blocked = configuration
        let hiddenPreset = DisplayPreset(name: "Hidden", layout: .full, main: .hdmi, secondary: .thunderbolt)
        do { _ = try coordinator.submit(hiddenPreset, configuration: blocked); check(false, "visibility guard") } catch { check(true, "visibility guard") }

        let transport = ModelTransport()
        let timing = EngineTiming(transition: 0.6, discovery: 0.08, command: 0.02, poll: 0.002, initialSettle: 0.001)
        let engine = MonitorEngine(transport: transport, timing: timing, journal: journal)
        let start = ProcessInfo.processInfo.systemUptime
        let result = try await engine.apply(c, configuration: configuration, request: UUID(), isCurrent: { true }, progress: { _ in })
        if case .verified(let status) = result { check(status.matches(c), "adaptive readback verifies whole preset") } else { check(false, "verified result") }
        check(transport.writes == [0xe9], "layout transition retains one-write optimization")
        check(ProcessInfo.processInfo.systemUptime - start < 0.5, "no fixed four-second delay remains")
        _ = try await engine.apply(c, configuration: configuration, request: UUID(), isCurrent: { true }, progress: { _ in })
        check(transport.writes.count == 1, "matching preset performs no writes")
        transport.invalidReads = 2
        _ = try await engine.status(serial: "TEST")
        check(transport.invalidReads == 0, "transient invalid replies are retried")
        transport.ambiguousWrite = true
        _ = try await engine.apply(b, configuration: configuration, request: UUID(), isCurrent: { true }, progress: { _ in })
        check(transport.writes.count == 2, "ambiguous accepted write is read back before another write")
        let writes = transport.writes.count
        let superseded = try await engine.apply(c, configuration: configuration, request: UUID(), isCurrent: { false }, progress: { _ in })
        if case .superseded = superseded { check(transport.writes.count == writes, "supersession before write is safe") } else { check(false, "superseded result") }
        let selection = CurrentSwitch()
        let midTransition = try await engine.apply(c, configuration: configuration, request: UUID(), isCurrent: { await selection.current() }, progress: { _ in })
        if case .superseded = midTransition { check(transport.writes.count == writes + 1, "new target is honored after the current hardware transaction") } else { check(false, "mid-transition supersession") }
        let recovered = try await engine.apply(b, configuration: configuration, request: UUID(), isCurrent: { true }, progress: { _ in })
        if case .verified(let state) = recovered { check(state.matches(b), "next target replans from actual partial state") } else { check(false, "partial-state recovery") }
        blocked.keepLocalVisible = false
        let unverified = try await engine.apply(hiddenPreset, configuration: blocked, request: UUID(), isCurrent: { true }, progress: { _ in })
        if case .unverified = unverified { check(transport.readsAfterHidden == 0, "visibility-removing final write is not reported as verified") } else { check(false, "unverified result") }
        transport.offline = true
        let outage = ProcessInfo.processInfo.systemUptime
        do { _ = try await engine.status(serial: "TEST"); check(false, "offline fails") } catch { check(ProcessInfo.processInfo.systemUptime - outage < 0.3, "offline retries share a bounded deadline") }
        let rows = try String(contentsOf: journal.url, encoding: .utf8).split(separator: "\n")
        check(rows.count > 10, "journal contains request and I/O events")
        for row in rows { _ = try JSONSerialization.jsonObject(with: Data(row.utf8)) }
        let body = "{\"preset\":\"test\"}"
        let packet = Data("POST /apply HTTP/1.1\r\nAuthorization: Bearer local\r\nContent-Length: \(body.utf8.count)\r\n\r\n\(body)".utf8)
        let parsed = try HTTPRequest.parse(packet)
        check(parsed?.body == Data(body.utf8), "automation parses complete requests")
        let partial = try HTTPRequest.parse(packet.dropLast())
        check(partial == nil, "fragmented bodies wait for completion")
        for invalid in ["GET / HTTP/1.1\r\nContent-Length: 0\r\nContent-Length: 0\r\n\r\n", "POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n", "POST / HTTP/1.1\r\nContent-Length: -1\r\n\r\n"] {
            do { _ = try HTTPRequest.parse(Data(invalid.utf8)); check(false, "malformed HTTP rejected") } catch { check(true, "malformed HTTP rejected") }
        }
        func powerBody(_ text: String) throws -> Bool {
            try HTTPRequest(method: "POST", path: "/power", headers: [:], body: Data(text.utf8)).powerIntent()
        }
        for invalid in [#"{"power":false}"#, #"{"active":1}"#, #"{"power":9}"#, #"{"power":"oops"}"#,
                        #"{"active":true,"power":"standby"}"#, #"{"power":null}"#] {
            check((try? powerBody(invalid)) == nil, "invalid power intent must not reach the monitor")
        }
        check((try? powerBody(#"{"active":false}"#)) == false && (try? powerBody(#"{"power":1}"#)) == true, "typed power commands")
        let powerEngine = GatedEngine()
        await powerEngine.useStalePowerReadback()
        let powerCoordinator = PresetCoordinator(engine: powerEngine, journal: journal)
        var wakeAttempts = 0
        powerCoordinator.wakeConfigurationProvider = { wakeAttempts += 1; return nil }
        powerCoordinator.refresh(configuration: configuration)
        await drain(powerCoordinator)
        try await powerCoordinator.setPower(false, configuration: configuration)
        await drain(powerCoordinator)
        check(wakeAttempts == 0, "standby never requests wake, including stale on readback")
        powerCoordinator.refresh(configuration: configuration)
        await drain(powerCoordinator)
        check(wakeAttempts == 0, "later refresh does not undo explicit standby")
        try await powerCoordinator.setPower(true, configuration: configuration)
        await drain(powerCoordinator)
        check(wakeAttempts == 1, "explicit power on permits wake again")
        let powerID = try powerCoordinator.submitPower(false, configuration: configuration) { _ in }
        check(powerCoordinator.currentPower() == nil && powerCoordinator.receipts.last?.phase == "queued", "accepted power is not readback")
        do {
            _ = try powerCoordinator.submitPower(true, configuration: configuration) { _ in }
            fatalError("Overlapping opposite power commands accepted")
        } catch {}
        await drain(powerCoordinator)
        check(powerCoordinator.receipts.last?.id == powerID && powerCoordinator.receipts.last?.phase == "verified" && powerCoordinator.currentPower() == 4, "D6 confirmation completes the exact receipt")
        powerCoordinator.setAvailability("locked")
        check(powerCoordinator.currentPower() == nil, "lost session invalidates old D6")
        // Passive observation of a preset applied by ESP32 must never wake again.
        let observerEngine = GatedEngine()
        let observer = PresetCoordinator(engine: observerEngine, journal: journal)
        var remoteConfiguration = configuration
        let controllerSettings = ESP32MonitorConfiguration(enabled: true, endpoint: "http://127.0.0.1:1", token: "test-token-123456")
        remoteConfiguration.esp32Monitor = controllerSettings
        remoteConfiguration.wakeup = WakeConfiguration(enabled: true, endpoint: controllerSettings.endpoint, token: controllerSettings.token, inputs: ["dp": "AA:BB:CC:DD:EE:FF"])
        observer.refresh(configuration: remoteConfiguration); await drain(observer)
        await observerEngine.changeObservedInput()
        observer.refresh(configuration: remoteConfiguration); await drain(observer)
        check(observer.state.wakeWarning == nil, "ESP32-owned input changes never invoke the Mac wake client")
        print("PASS: \(count) coordinator, readiness, recovery and deadline assertions")
    }
}
