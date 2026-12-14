import Foundation

struct TransitionState: Codable {
    var phase = "idle"
    var desiredPresetID: UUID?
    var verifiedPresetID: UUID?
    var previousPresetID: UUID?
    var requestID: UUID?
    var monitor: MonitorStatus?
    var observedAt: Date?
    var inputEpoch: UInt32?
    var quietObservation = false
    var sampledAt: Date?
    var powerObservedAt: Date?
    var powerReadback: Int?
    var confirmedPower: Int? {
        guard let powerObservedAt, Date().timeIntervalSince(powerObservedAt) <= 15, phase == "verified" else { return nil }
        if !quietObservation, let observedAt, Date().timeIntervalSince(observedAt) > 15 { return nil }
        let power = powerReadback ?? monitor?.power
        return power == 1 || power == 4 ? power : nil
    }
    var progress = "Ready"
    var error: String?
    var wakeWarning: String?
    var elapsed: Double?

    var observedLayout: MonitorStatus? {
        guard phase == "verified", observedAt != nil else { return nil }
        return monitor
    }

    func matchingPreset(in configuration: AppConfiguration) -> DisplayPreset? {
        guard let layout = observedLayout else { return nil }
        // A local edit or controller sync can change the layout behind the same ID.
        return configuration.presets.first { $0.id == verifiedPresetID && layout.matches($0) }
            ?? configuration.presets.first(where: layout.matches)
    }

    func previousPreset(in configuration: AppConfiguration) -> DisplayPreset? {
        let current = observedLayout == nil ? verifiedPresetID : matchingPreset(in: configuration)?.id
        let candidates = configuration.presets.filter {
            $0.id != current && (!configuration.keepLocalVisible || $0.includes(configuration.localInput))
        }
        // History is intentionally session-local. After launch (or deletion of
        // the recorded preset), use configuration order to choose an alternative.
        return candidates.first { $0.id == previousPresetID } ?? candidates.first
    }
}

struct RequestReceipt: Codable {
    var id: UUID
    var presetID: UUID?
    var phase: String
    var error: String?
}

@MainActor
final class PresetCoordinator {
    private struct Request {
        var id: UUID
        var preset: DisplayPreset
        var configuration: AppConfiguration
    }
    private(set) var engine: any MonitorControlling
    let journal: TransitionJournal
    private(set) var state = TransitionState()
    private(set) var monitors: [ConnectedMonitor] = []
    private(set) var receipts: [RequestReceipt] = []
    private var desired: Request?
    private var refreshConfiguration: (configuration: AppConfiguration, quiet: Bool)?
    private var readingInBackground = false
    private var worker: Task<Void, Never>?
    private var powerRequest: UUID?
    private var generation = 0
    private var unavailableReason: String?
    func currentPower() -> Int? {
        reconcileAvailability()
        return state.confirmedPower
    }
    private var sessionIndependentRequest: UUID?
    // A local input/layout write can briefly detach the Mac's only display.
    // Keep the same operation paused, including its current readback step.
    private var localStep: (id: UUID, expires: ContinuousClock.Instant)?
    private let reconnectWindow: Duration
    private var reconnectTimeout: Task<Void, Never>?
    var waitingForUnlock: Bool { reconnectTimeout != nil && desired != nil }
    var availabilityProvider: (() -> String?)?
    private var wakeSuppressedByPowerOff = false
    var wakeConfigurationProvider: (() -> WakeConfiguration?)?
    var beforeTransition: (() async -> Void)?
    var onChange: (() -> Void)?
    var busy: Bool { powerRequest != nil || desired != nil || (worker != nil && !readingInBackground) }
    var idle: Bool { worker == nil && powerRequest == nil && desired == nil }
    private var preparingCommand = false

    // Switch only between operations, or before a command has reached either transport.
    // Keep request receipts, previous preset history and session restrictions intact.
    func replaceEngine(_ next: any MonitorControlling) -> Bool {
        guard idle || preparingCommand else { return false }
        engine = next
        state.monitor = nil
        state.observedAt = nil
        state.sampledAt = nil
        state.powerObservedAt = nil
        state.powerReadback = nil
        state.inputEpoch = nil
        state.quietObservation = false
        state.wakeWarning = nil
        if idle, unavailableReason == nil {
            state.phase = "idle"
            state.progress = "Checking monitor…"
            state.error = nil
        }
        return true
    }

    private func prepareCommand() async {
        preparingCommand = true
        defer { preparingCommand = false }
        await beforeTransition?()
    }
    init(engine: any MonitorControlling, journal: TransitionJournal = .standard, reconnectWindow: Duration = .seconds(60)) {
        self.engine = engine
        self.journal = journal
        self.reconnectWindow = reconnectWindow
    }
    @discardableResult
    func submit(_ preset: DisplayPreset, configuration: AppConfiguration) throws -> UUID {
        reconcileAvailability()
        if let reason = unavailableReason {
            journal.record("request-rejected", fields: ["presetID": preset.id.uuidString, "reason": reason])
            throw ControlError.message(reason)
        }
        guard powerRequest == nil else { throw ControlError.message("Wait for the monitor power command to finish.") }
        try configuration.validate(); try preset.validate()
        guard configuration.inputConfirmed, !configuration.monitorSerial.isEmpty else { throw ControlError.message("Complete monitor setup first.") }
        guard !configuration.keepLocalVisible || preset.includes(configuration.localInput) else { throw ControlError.message("This preset hides this Mac's \(configuration.localInput.title) input.") }
        if let desired, desired.preset == preset { return desired.id }
        if let pending = desired { finish(pending.id, phase: "superseded") }
        wakeSuppressedByPowerOff = false
        let request = Request(id: UUID(), preset: preset, configuration: configuration)
        desired = request
        receipts.append(RequestReceipt(id: request.id, presetID: preset.id, phase: "queued"))
        if receipts.count > 100 { receipts.removeFirst(receipts.count - 100) }
        state.requestID = request.id; state.desiredPresetID = preset.id; state.phase = "queued"
        state.progress = "Selected \(preset.name)"; state.error = nil; state.elapsed = nil
        journal.record("selected", request: request.id, fields: ["preset": preset.name, "presetID": preset.id.uuidString])
        startWorker(); onChange?()
        return request.id
    }
    func refresh(configuration: AppConfiguration, quietly: Bool = false) {
        reconcileAvailability()
        guard unavailableReason == nil, powerRequest == nil else { return }
        refreshConfiguration = (configuration, quietly)
        if worker == nil { readingInBackground = quietly }
        startWorker(); onChange?()
    }
    private func beginPower(_ on: Bool, configuration: AppConfiguration) throws -> UUID {
        reconcileAvailability()
        if let reason = unavailableReason { throw ControlError.message(reason) }
        guard configuration.inputConfirmed, !configuration.monitorSerial.isEmpty else { throw ControlError.message("Complete monitor setup first.") }
        guard !busy else { throw ControlError.message("A monitor command is already in progress.") }
        let id = UUID()
        generation += 1
        powerRequest = id
        refreshConfiguration = nil
        wakeSuppressedByPowerOff = !on
        receipts.append(RequestReceipt(id: id, presetID: nil, phase: "queued"))
        if receipts.count > 100 { receipts.removeFirst() }
        state.phase = "queued"; state.requestID = id; state.desiredPresetID = nil
        state.observedAt = nil; state.error = nil; state.progress = "Waiting for monitor power"
        onChange?()
        return id
    }

    func submitPower(_ on: Bool, configuration: AppConfiguration, completion: @escaping (Error?) -> Void) throws -> UUID {
        let id = try beginPower(on, configuration: configuration)
        Task {
            do { try await performPower(on, configuration: configuration, id: id); completion(nil) }
            catch { completion(error) }
        }
        return id
    }

    func setPower(_ on: Bool, configuration: AppConfiguration) async throws {
        let id = try beginPower(on, configuration: configuration)
        try await performPower(on, configuration: configuration, id: id)
    }

    private func performPower(_ on: Bool, configuration: AppConfiguration, id: UUID) async throws {
        let epoch = generation
        func checkSession() throws {
            reconcileAvailability()
            guard unavailableReason == nil, generation == epoch, powerRequest == id else {
                throw ControlError.message(unavailableReason ?? "Monitor session changed during the power command.")
            }
        }
        do {
            try checkSession()
            state.phase = "applying"; finish(id, phase: "applying"); onChange?()
            await prepareCommand()
            try checkSession()
            if on {
                let selected = state.monitor.map { status in DisplayPreset(name: "Current inputs", layout: SplitLayout.allCases.first { $0.code == status.mode } ?? .full, main: status.main, secondary: status.secondary ?? status.main) }
                    ?? configuration.presets.first { $0.id == state.verifiedPresetID }
                if let selected { await wake(selected, configuration: configuration) }
            }
            try checkSession()
            try await engine.setPower(on, serial: configuration.monitorSerial)
            try checkSession()
            let power = on ? 1 : 4
            state.powerReadback = power
            state.monitor?.power = power
            state.observedAt = nil; state.sampledAt = nil; state.powerObservedAt = Date()
            state.inputEpoch = nil; state.quietObservation = false
            state.phase = "verified"; state.error = nil
            state.progress = on ? "Monitor turned on" : "Monitor in standby"
            finish(id, phase: "verified")
            powerRequest = nil; onChange?()
        } catch {
            finish(id, phase: "failed", error: error.localizedDescription)
            powerRequest = nil
            state.phase = unavailableReason == nil ? "failed" : "unavailable"
            state.error = error.localizedDescription; state.progress = state.error!
            state.observedAt = nil; onChange?()
            throw error
        }
    }
    func setAvailability(_ reason: String?) {
        guard reason != unavailableReason else { return }
        generation += 1
        unavailableReason = reason
        // Wake the paused operation immediately. It rechecks the request and
        // live session before continuing, even if another lock arrives first.
        reconnectTimeout?.cancel()
        journal.record(reason == nil ? "session-available" : "session-unavailable", fields: ["reason": reason ?? ""])
        if let reason {
            // A monitor mode change can detach the last display and lock a
            // clamshell Mac. The ESP32 must finish the already dispatched preset
            // (including BLE Wake), rather than receive our session cancellation.
            let continuesOnController = desired != nil && desired?.id == sessionIndependentRequest
            if continuesOnController {
                journal.record("controller-continues-without-session", request: sessionIndependentRequest, fields: ["reason": reason])
            } else if let request = desired {
                if let step = localStep, request.id == step.id, ContinuousClock.now < step.expires {
                    journal.record("waiting-for-display", request: request.id, fields: ["reason": reason])
                } else {
                    interrupt(request.id, reason: reason)
                }
            }
            refreshConfiguration = nil
            state.phase = "unavailable"; state.error = reason; state.observedAt = nil; state.powerObservedAt = nil
            state.progress = reason
        } else if let step = localStep, isCurrent(step.id) {
            if ContinuousClock.now >= step.expires {
                interrupt(step.id, reason: "Display reconnection timed out. Select the preset again.")
            } else {
                journal.record("display-reconnected", request: step.id)
                state.phase = "applying"; state.error = nil
                state.progress = "Checking monitor after reconnect…"
            }
        }
        onChange?()
    }
    private func interrupt(_ id: UUID, reason: String) {
        finish(id, phase: "failed", error: reason)
        journal.record("interrupted", request: id, fields: ["reason": reason])
        desired = nil
    }
    private func readyForMonitor(_ id: UUID, writing: Bool = false) async -> Bool {
        guard isCurrent(id) else { return false }
        if sessionIndependentRequest == id { return true }
        if writing { reconcileAvailability() }
        while isCurrent(id), let reason = unavailableReason {
            guard let step = localStep, step.id == id, ContinuousClock.now < step.expires else {
                interrupt(id, reason: reason)
                return false
            }
            // Only the deadline runs on a timer. The unlock notification
            // cancels it through setAvailability on this same main actor.
            let timeout = Task<Void, Never> {
                try? await Task.sleep(until: step.expires, clock: .continuous)
            }
            reconnectTimeout = timeout
            await timeout.value
            reconnectTimeout = nil
            if unavailableReason == nil && isCurrent(id) { reconcileAvailability() }
        }
        guard let request = desired, request.id == id else { return false }
        // One wall-clock limit spans all disconnects in the same preset.
        if writing && localStep == nil && request.preset.includes(request.configuration.localInput) {
            localStep = (id, ContinuousClock.now.advanced(by: reconnectWindow))
        }
        return true
    }
    private func reconcileAvailability() {
        // Notifications can be lost while suspended. Read the live session before
        // every entry point, including requests from CLI, URLs and hotkeys.
        if let availabilityProvider { setAvailability(availabilityProvider()) }
    }
    private func wake(_ preset: DisplayPreset, configuration: AppConfiguration) async {
        guard !wakeSuppressedByPowerOff else { return }
        state.wakeWarning = nil
        // The controller owns Wake routing and timing for remote monitor I/O.
        // No Mac-side Wake may race its preset, even with stale client settings.
        guard !engine.completesPresetWithoutMacSession else { return }
        let current: WakeConfiguration?
        if let provider = wakeConfigurationProvider { current = provider() }
        else { current = configuration.wakeup }
        guard let settings = current, settings.enabled else { return }
        if let controller = configuration.esp32Monitor, controller.enabled,
           settings.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/")).lowercased() == controller.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/")).lowercased() {
            return // The ESP32 owns automatic wake, including changes observed by other Macs.
        }
        do { try await WakeClient().wake(preset, configuration: settings, isEnabled: { [weak self] in
            await self?.wakeIsEnabled() ?? false
        }) }
        catch {
            state.wakeWarning = error.localizedDescription
            journal.record("wake-warning", fields: ["error": error.localizedDescription])
        }
        onChange?()
    }
    private func wakeIsEnabled() -> Bool {
        guard !wakeSuppressedByPowerOff else { return false }
        guard let provider = wakeConfigurationProvider else { return true }
        return provider()?.enabled == true
    }
    private func startWorker() {
        guard worker == nil else { return }
        worker = Task { await self.drain() }
    }
    private func finish(_ id: UUID, phase: String, error: String? = nil) {
        if let index = receipts.firstIndex(where: { $0.id == id }), ["queued", "applying"].contains(receipts[index].phase) {
            receipts[index].phase = phase; receipts[index].error = error
            if phase != "applying" { journal.record("request-" + phase, request: id, fields: ["error": error ?? ""]) }
        }
    }
    private func confirm(_ status: MonitorStatus, configuration: AppConfiguration) {
        let current = configuration.presets.first { $0.id == state.verifiedPresetID && status.matches($0) }
        let match = current?.id ?? configuration.presets.first(where: { status.matches($0) })?.id
        if let old = state.verifiedPresetID, old != match { state.previousPresetID = old }
        state.verifiedPresetID = match
        state.powerReadback = status.power; state.quietObservation = false; state.inputEpoch = nil
        state.monitor = status; state.observedAt = Date(); state.sampledAt = state.observedAt; state.powerObservedAt = state.sampledAt
    }
    private func drain() async {
        while desired != nil || refreshConfiguration != nil {
            if let request = desired {
                defer { sessionIndependentRequest = nil; localStep = nil }
                readingInBackground = false
                let start = ProcessInfo.processInfo.systemUptime
                state.phase = "applying"; state.error = nil; state.observedAt = nil
                finish(request.id, phase: "applying"); onChange?()
                do {
                    await prepareCommand()
                    guard isCurrent(request.id) else { finish(request.id, phase: "superseded"); continue }
                    await wake(request.preset, configuration: request.configuration)
                    guard isCurrent(request.id) else { finish(request.id, phase: "superseded"); continue }
                    if engine.completesPresetWithoutMacSession { sessionIndependentRequest = request.id }
                    let result = try await engine.apply(request.preset, configuration: request.configuration, request: request.id,
                        isCurrent: { [weak self] in await self?.readyForMonitor(request.id) ?? false },
                        willWrite: { [weak self] in await self?.readyForMonitor(request.id, writing: true) ?? false },
                        progress: { [weak self] text in await self?.report(text, request: request.id) })
                    guard isCurrent(request.id) else { finish(request.id, phase: "superseded"); continue }
                    switch result {
                    case .verified(let status):
                        state.wakeWarning = await engine.controllerWakeWarning() ?? state.wakeWarning
                        if let old = state.verifiedPresetID, old != request.preset.id { state.previousPresetID = old }
                        state.powerReadback = status.power; state.quietObservation = false; state.inputEpoch = nil
                        state.monitor = status; state.observedAt = Date(); state.sampledAt = state.observedAt; state.powerObservedAt = state.sampledAt
                        state.verifiedPresetID = request.preset.id
                        state.phase = "verified"; state.progress = "\(request.preset.name) · verified"
                    case .unverified:
                        if let old = state.verifiedPresetID { state.previousPresetID = old }
                        state.monitor = nil; state.observedAt = nil; state.verifiedPresetID = nil
                        state.phase = "unverified"; state.progress = "Sent \(request.preset.name) · this Mac is hidden; readback unavailable"
                    case .superseded:
                        state.phase = "superseded"; state.progress = "Selection changed"
                    }
                    finish(request.id, phase: state.phase)
                } catch {
                    guard isCurrent(request.id) else { finish(request.id, phase: "superseded"); continue }
                    state.phase = "failed"; state.error = error.localizedDescription
                    state.progress = "Preset not verified · retry verification or select a preset"
                    state.observedAt = nil
                    finish(request.id, phase: "failed", error: error.localizedDescription)
                }
                state.elapsed = ProcessInfo.processInfo.systemUptime - start
                journal.record(state.phase, request: request.id, fields: ["ms": Int((state.elapsed ?? 0) * 1000), "error": state.error ?? ""])
                if let reason = unavailableReason {
                    state.phase = "unavailable"; state.error = reason; state.progress = reason; state.observedAt = nil
                }
                desired = nil; onChange?()
            } else if let refresh = refreshConfiguration {
                let engine = self.engine
                let epoch = generation
                let configuration = refresh.configuration
                refreshConfiguration = nil
                readingInBackground = refresh.quiet
                if !refresh.quiet { state.phase = "refreshing"; state.progress = "Reading monitor state" }
                onChange?()
                do {
                    let snapshot = refresh.quiet && !configuration.monitorSerial.isEmpty
                        ? try await engine.observation(serial: configuration.monitorSerial) : nil
                    var selected = configuration
                    if let snapshot {
                        let name = selected.monitorName.isEmpty ? "U4025QW" : selected.monitorName
                        let monitor = snapshot.localMonitor ?? ConnectedMonitor(serial: selected.monitorSerial, name: name, model: name)
                        monitors = [monitor]
                    } else { monitors = try await engine.discover() }
                    if selected.monitorSerial.isEmpty, let first = monitors.first(where: { $0.name.contains("U4025QW") }) { selected.monitorSerial = first.serial }
                    guard !selected.monitorSerial.isEmpty else { throw ControlError.message("No U4025QW found. Connect the monitor and enable DDC/CI.") }
                    let status: MonitorStatus
                    if let snapshot { status = snapshot.status }
                    else { status = try await engine.status(serial: selected.monitorSerial) }
                    guard epoch == generation, unavailableReason == nil, desired == nil, powerRequest == nil else { continue }
                    // Never overwrite a newer selection's progress with a refresh result.
                    let previous = state.monitor
                    confirm(status, configuration: selected)
                    state.quietObservation = snapshot?.quiet ?? false
                    state.inputEpoch = snapshot?.inputEpoch
                    state.observedAt = snapshot?.observedAt ?? Date()
                    if desired == nil, let previous, status.isPoweredOn,
                       !previous.isPoweredOn || previous.main != status.main || previous.secondary != status.secondary || previous.mode != status.mode {
                        let preset = DisplayPreset(name: "Observed inputs", layout: SplitLayout.allCases.first { $0.code == status.mode } ?? .full,
                                                   main: status.main, secondary: status.secondary ?? status.main)
                        await wake(preset, configuration: selected)
                    }
                    if desired == nil { state.phase = "verified"; state.progress = status.description; state.error = nil; state.requestID = nil; state.elapsed = nil }
                } catch {
                    if epoch == generation && powerRequest == nil && desired == nil && unavailableReason == nil { state.phase = "failed"; state.progress = "Monitor unavailable"; state.error = error.localizedDescription; state.observedAt = nil }
                }
                onChange?()
            }
        }
        readingInBackground = false; worker = nil; onChange?()
    }
    private func isCurrent(_ id: UUID) -> Bool { desired?.id == id }
    private func report(_ text: String, request: UUID) {
        guard isCurrent(request) else { return }
        state.progress = text; onChange?()
    }
}
