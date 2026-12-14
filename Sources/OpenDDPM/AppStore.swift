import AppKit
import Combine
import ServiceManagement
import UniformTypeIdentifiers
import CoreGraphics

@MainActor
final class AppStore: ObservableObject {
    @Published var configuration: AppConfiguration { didSet { persist() } }
    @Published var esp32PresetSync = ""
    @Published var esp32PresetSyncing = false
    private var presetProjection = Data()
    private var receivingPresets = false
    private var presetSyncAgain = false
    private var presetReloadAgain = false
    private var presetSyncTask: Task<Void, Never>?
    @Published var monitors: [ConnectedMonitor] = []
    var status: MonitorStatus? { transition.observedLayout }
    @Published var busy = false
    var progress: String { transition.progress }
    @Published var error: String?
    @Published var selectedPage = "setup"
    @Published var hotkeyIssues: [UUID: String] = [:]
    var matchingPreset: DisplayPreset? { transition.matchingPreset(in: configuration) }
    var applyingID: UUID? {
        guard busy, ["queued", "applying"].contains(transition.phase) else { return nil }
        return transition.desiredPresetID
    }
    var pendingSync: Bool { activeESP32Monitor != nil && configuration.esp32PresetPending == true }
    @Published var transition = TransitionState()
    @Published var isDisplaySleeping = false
    let coordinator: PresetCoordinator
    var previousPreset: DisplayPreset? { transition.previousPreset(in: configuration) }
    private(set) var engine: MonitorEngine
    @Published private(set) var activeESP32Monitor: ESP32MonitorConfiguration?
    var preferredController: ESP32MonitorConfiguration? {
        configuration.esp32Monitor?.enabled == true ? configuration.esp32Monitor : nil
    }
    var usingMacFallback: Bool { preferredController != nil && activeESP32Monitor == nil }
    var controlLabel: String {
        if usingMacFallback { return "This Mac (ESP32 fallback)" }
        return activeESP32Monitor == nil ? "This Mac" : "ESP32"
    }
    private var connectionTask: Task<Void, Never>?
    @Published private(set) var checkingInitialRoute = false
    private var routeGeneration = UUID()
    private var canSwitchRoute: Bool { coordinator.idle && !monitorControls.working && !monitorHDR.busy }
    let monitorControls = MonitorControls()
    let monitorHDR = MonitorHDR()
    let brightnessKeys = BrightnessKeyController()
    let brightnessOSD = BrightnessOSD()
    let configurationURL: URL
    var openWindow: (() -> Void)?
    var quitApplication: (() -> Void)?
    var helperURL: URL
    let hotkeys = HotkeyManager()
    let homekit = HomeKitManager()
    private var recordingShortcut = false
    private var systemObservers: [NSObjectProtocol] = []
    private var availabilityTimer: Timer?
    private var systemSleeping = false

    init() {
        configurationURL = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("OpenDDPM/configuration.json")
        var loaded = AppConfiguration()
        var loadError: String?
        if FileManager.default.fileExists(atPath: configurationURL.path) {
            do { loaded = try ConfigurationFile.load(configurationURL) }
            catch {
                let backup = configurationURL.deletingPathExtension().appendingPathExtension("unreadable-\(UUID().uuidString).json")
                do { try FileManager.default.copyItem(at: configurationURL, to: backup); loadError = "Saved configuration could not be read. A backup is preserved at \(backup.path)." }
                catch { loadError = "Saved configuration could not be read or backed up: \(error.localizedDescription)" }
            }
        }
        configuration = loaded
        helperURL = Bundle.main.bundleURL.appendingPathComponent("Contents/Helpers/openddpm-ddc")
        let initial = loaded.esp32Monitor?.enabled == true ? loaded.esp32Monitor : nil
        activeESP32Monitor = initial
        let monitorEngine = Self.makeEngine(controller: initial, helper: helperURL)
        engine = monitorEngine
        coordinator = PresetCoordinator(engine: monitorEngine)
        coordinator.availabilityProvider = { [weak self] in
            guard let self else { return "Mac session is unavailable. Wake and unlock it, then retry verification." }
            return self.sessionUnavailableReason
        }
        if configured { selectedPage = "presets" }
        error = loadError
        hotkeys.onPress = { [weak self] id in
            guard let self, let preset = self.configuration.presets.first(where: { $0.id == id }) else { return }
            self.apply(preset)
        }
        coordinator.wakeConfigurationProvider = { [weak self] in self?.controllerWakeConfiguration }
        coordinator.beforeTransition = { [weak self] in
            while self?.monitorControls.working == true || self?.monitorHDR.busy == true {
                do { try await Task.sleep(nanoseconds: 25_000_000) } catch { return }
            }
            // Probe before dispatch. A lost response to a write must never trigger a replay.
            if self?.activeESP32Monitor != nil { await self?.checkConnection(beforeDispatch: true) }
        }
        coordinator.onChange = { [weak self] in self?.synchronizeState() }
        let workspace = NSWorkspace.shared.notificationCenter
        systemObservers.append(workspace.addObserver(forName: NSWorkspace.screensDidSleepNotification, object: nil, queue: .main) { [weak self] _ in
            Task { @MainActor [weak self] in
                self?.isDisplaySleeping = true
                self?.objectWillChange.send()
            }
        })
        for name in [NSWorkspace.sessionDidResignActiveNotification, NSWorkspace.willSleepNotification] {
            systemObservers.append(workspace.addObserver(forName: name, object: nil, queue: .main) { [weak self] _ in
                Task { @MainActor [weak self] in
                    if name == NSWorkspace.willSleepNotification { self?.systemSleeping = true }
                    self?.coordinator.setAvailability("Mac is asleep or locked. Wake and unlock it, then retry verification.")
                }
            })
        }
        for name in [NSWorkspace.screensDidWakeNotification, NSWorkspace.sessionDidBecomeActiveNotification, NSWorkspace.didWakeNotification] {
            systemObservers.append(workspace.addObserver(forName: name, object: nil, queue: .main) { [weak self] _ in
                Task { @MainActor [weak self] in
                    self?.isDisplaySleeping = false
                    self?.systemSleeping = false
                    self?.resumeControl()
                }
            })
        }
        systemObservers.append(DistributedNotificationCenter.default().addObserver(forName: NSNotification.Name("com.apple.screenIsLocked"), object: nil, queue: .main) { [weak self] _ in
            Task { @MainActor [weak self] in self?.coordinator.setAvailability("Mac is locked. Unlock it, then retry verification.") }
        })
        systemObservers.append(DistributedNotificationCenter.default().addObserver(forName: NSNotification.Name("com.apple.screenIsUnlocked"), object: nil, queue: .main) { [weak self] _ in
            Task { @MainActor [weak self] in self?.resumeControl() }
        })
        coordinator.setAvailability(sessionUnavailableReason)
        systemObservers.append(NotificationCenter.default.addObserver(forName: NSApplication.didBecomeActiveNotification, object: nil, queue: .main) { [weak self] _ in
            Task { @MainActor [weak self] in self?.recoverSessionAvailability() }
        })
        // Unlock notifications can arrive before CGSession updates, or be missed
        // altogether. Reconcile only a suspended session; never replay commands.
        availabilityTimer = Timer.scheduledTimer(withTimeInterval: 2, repeats: true) { [weak self] _ in
            Task { @MainActor [weak self] in self?.recoverSessionAvailability() }
        }
        systemObservers.append(NotificationCenter.default.addObserver(forName: NSApplication.didChangeScreenParametersNotification, object: nil, queue: .main) { [weak self] _ in
            Task { @MainActor [weak self] in self?.refreshMonitorHDR() }
        })
        updateHotkeys()
        connectMonitorControls()
        brightnessKeys.canHandle = { [weak self] in
            guard let self else { return false }
            return self.monitorControls.canAcceptChanges && self.monitorControls.displayedBrightness != nil && self.monitorControls.canAdjustBrightness
        }
        brightnessKeys.onStep = { [weak self] in self?.monitorControls.stepBrightness($0) }
        brightnessKeys.onDiagnostic = { decision in
            let uptimeMS = Int(ProcessInfo.processInfo.systemUptime * 1000)
            Task { @MainActor in TransitionJournal.standard.record("brightness-key", fields: ["decision": decision, "uptimeMS": uptimeMS]) }
        }
        monitorControls.onBrightnessRequested = { [weak self] value in
            guard let self, self.brightnessKeys.isEnabled,
                  let id = self.monitors.first(where: { $0.serial == self.configuration.monitorSerial })?.displayID else { return }
            // Return from the event tap before creating/updating any HUD window.
            Task { @MainActor [weak self] in self?.brightnessOSD.show(value: Double(value), displayID: id) }
        }
        brightnessKeys.restore()
        presetProjection = currentPresetProjection()
        startConnectionChecks()
    }

    private static func makeEngine(controller: ESP32MonitorConfiguration?, helper: URL) -> MonitorEngine {
        guard let controller else { return MonitorEngine(helper: helper) }
        let transport = ESP32MonitorTransport(configuration: controller, localDiscovery: HelperRunner(executable: helper))
        return MonitorEngine(transport: transport, timing: EngineTiming(), journal: .standard)
    }

    private func startConnectionChecks() {
        connectionTask?.cancel()
        checkingInitialRoute = preferredController != nil && !usingMacFallback
        guard preferredController != nil else { return }
        connectionTask = Task { [weak self] in
            var initial = true
            while !Task.isCancelled {
                await self?.checkConnection(initial: initial)
                if initial, !Task.isCancelled, let self, self.checkingInitialRoute {
                    self.checkingInitialRoute = false
                    if self.coordinator.idle { self.refresh(quietly: self.configured) }
                }
                initial = false
                do { try await Task.sleep(nanoseconds: 8_000_000_000) } catch { break }
            }
        }
    }

    private func checkConnection(initial: Bool = false, beforeDispatch: Bool = false) async {
        guard let controller = preferredController, sessionAllowsControl else { return }
        let generation = routeGeneration
        let serial = configuration.monitorSerial
        let connection = await ESP32MonitorTransport(configuration: controller).connection(serial: serial)
        guard !Task.isCancelled, routeGeneration == generation, serial == configuration.monitorSerial,
              sessionAllowsControl else { return }
        switch connection {
        case .offline:
            guard activeESP32Monitor != nil else { return }
            // Wait for a running read or picture command to finish. A preflight already
            // owns the coordinator, and is the only point allowed to change a queued route.
            if !beforeDispatch {
                while !canSwitchRoute {
                    guard generation == routeGeneration, sessionAllowsControl else { return }
                    do { try await Task.sleep(nanoseconds: 100_000_000) } catch { return }
                }
            }
            guard generation == routeGeneration, !monitorControls.working, !monitorHDR.busy else { return }
            switchRoute(to: nil)
        case .online:
            guard !beforeDispatch else { return }
            if usingMacFallback && !configured {
                if canSwitchRoute { switchRoute(to: controller) }
            } else if (initial || usingMacFallback) && !esp32PresetSyncing {
                synchronizeESP32Presets()
            }
        case .rejected:
            // Authentication, malformed data or a different serial isn't a network outage.
            if !beforeDispatch && !esp32PresetSyncing {
                esp32PresetSync = "Couldn’t verify ESP32. Check the controller address, token and monitor serial."
            }
        }
    }

    private func switchRoute(to controller: ESP32MonitorConfiguration?) {
        let next = Self.makeEngine(controller: controller, helper: helperURL)
        guard coordinator.replaceEngine(next) else { return }
        routeGeneration = UUID()
        presetSyncTask?.cancel()
        presetSyncAgain = false
        presetReloadAgain = false
        esp32PresetSyncing = false
        engine = next
        activeESP32Monitor = controller
        if controller == nil {
            esp32PresetSync = usingMacFallback ? "ESP32 unavailable. Preset edits stay on this Mac until reconnection." : ""
        }
        TransitionJournal.standard.record("control-route", fields: [
            "transport": controller == nil ? "local-ddc" : "esp32", "fallback": usingMacFallback
        ])
        synchronizeState()
        if coordinator.idle { refresh(quietly: configured) }
    }

    func saveControllerSettings(_ draft: ESP32MonitorConfiguration) throws {
        if draft.enabled { try draft.validate() }
        guard canSwitchRoute, !esp32PresetSyncing else {
            throw ControlError.message("Wait for monitor activity to finish, then save again.")
        }
        var updated = configuration
        if draft.endpoint != updated.esp32Monitor?.endpoint {
            updated.esp32PresetRevision = nil
            updated.esp32PresetPending = nil
        }
        updated.esp32Monitor = draft
        try ConfigurationFile.save(updated, to: configurationURL)
        configuration = updated
        checkingInitialRoute = preferredController != nil
        switchRoute(to: preferredController)
        startConnectionChecks()
    }

    private var sessionUnavailableReason: String? {
        guard !systemSleeping,
              let session = CGSessionCopyCurrentDictionary() as? [String: Any],
              session[kCGSessionOnConsoleKey as String] as? Bool == true,
              session["CGSSessionScreenIsLocked"] as? Bool != true else {
            return "Mac is asleep or locked. Wake and unlock it, then retry verification."
        }
        return nil
    }
    private var sessionAllowsControl: Bool { sessionUnavailableReason == nil }
    private func recoverSessionAvailability() {
        guard transition.phase == "unavailable", sessionAllowsControl else { return }
        resumeControl()
    }
    private func resumeControl() {
        guard sessionAllowsControl else { return }
        coordinator.setAvailability(nil)
        // An interrupted preset already has its own readback in progress.
        guard !coordinator.waitingForUnlock else { return }
        startConnectionChecks()
        refresh(quietly: configured)
    }
    var configured: Bool { !configuration.monitorSerial.isEmpty && configuration.inputConfirmed }
    var loginEnabled: Bool { SMAppService.mainApp.status == .enabled }
    var wakeUsesMonitorController: Bool {
        guard let wake = configuration.wakeup, let controller = configuration.esp32Monitor else { return false }
        return wake.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/")).lowercased() == controller.endpoint.trimmingCharacters(in: CharacterSet(charactersIn: "/")).lowercased()
    }
    var controllerWakeConfiguration: WakeConfiguration? {
        guard var wake = configuration.wakeup else { return nil }
        if wakeUsesMonitorController {
            guard let controller = activeESP32Monitor else { return nil }
            wake.token = controller.token
        }
        return wake
    }
    private var controllerWakeInputs: [String: String]? {
        guard wakeUsesMonitorController, let wake = configuration.wakeup else { return nil }
        return wake.inputs.filter { !$0.value.isEmpty }.mapValues { $0.uppercased() }
    }
    private func currentPresetProjection() -> Data {
        struct Projection: Encodable { var serial: String; var presets: [ESP32MonitorTransport.PresetRow]; var wakeInputs: [String: String]?; var wakeEnabled: Bool? }
        let encoder = JSONEncoder(); encoder.outputFormatting = [.sortedKeys]
        return (try? encoder.encode(Projection(serial: configuration.monitorSerial, presets: configuration.presets.map(ESP32MonitorTransport.PresetRow.init), wakeInputs: controllerWakeInputs, wakeEnabled: wakeUsesMonitorController ? configuration.wakeup?.enabled : nil))) ?? Data()
    }
    func persist() {
        let projection = currentPresetProjection()
        if projection != presetProjection {
            presetProjection = projection
            if (preferredController != nil || configuration.esp32PresetRevision != nil) && !receivingPresets {
                configuration.esp32PresetPending = true
                presetSyncTask?.cancel()
                presetSyncTask = Task { [weak self] in
                    do { try await Task.sleep(nanoseconds: 500_000_000) } catch { return }
                    if self?.activeESP32Monitor != nil { self?.synchronizeESP32Presets() }
                }
            }
        }
        do { try ConfigurationFile.save(configuration, to: configurationURL) }
        catch { self.error = "Could not save configuration: \(error.localizedDescription)" }
        updateHotkeys()
    }
    func synchronizeESP32Presets(reload: Bool = false) {
        guard let settings = preferredController, configured else { return }
        let generation = routeGeneration
        guard !esp32PresetSyncing else { presetSyncAgain = true; presetReloadAgain = presetReloadAgain || reload; return }
        esp32PresetSyncing = true
        esp32PresetSync = "Synchronizing presets…"
        let local = configuration.presets, serial = configuration.monitorSerial
        let wakeInputs = controllerWakeInputs
        let enabled = wakeUsesMonitorController ? configuration.wakeup?.enabled : nil
        let revision = configuration.esp32PresetRevision, pending = configuration.esp32PresetPending == true
        let projection = currentPresetProjection()
        Task {
            var repeatSync = false
            do {
                let result = try await Task.detached { () throws -> (document: ESP32MonitorTransport.PresetDocument, saved: Bool) in
                    let client = ESP32MonitorTransport(configuration: settings)
                    let remote = try client.presets()
                    // Old firmware can only disable Wake by clearing the effective routes.
                    let routes = remote.wakeEnabled == nil && enabled == false ? [:] : wakeInputs
                    let remoteEnabled = remote.wakeEnabled == nil ? nil : enabled
                    guard remote.serial.isEmpty || remote.serial == serial else { throw ControlError.message("ESP32 presets belong to another monitor.") }
                    if !reload && (pending || (revision == nil && remote.revision == 0 && remote.presets.isEmpty)) {
                        // A lost PUT response can leave our exact saved projection on the controller.
                        if remote.revision > (revision ?? 0), remote.matches(local, serial: serial, wakeInputs: routes, wakeEnabled: remoteEnabled) {
                            return (remote, true)
                        }
                        guard (revision ?? 0) == remote.revision else { throw ControlError.message("Presets changed on another Mac. Your edits are saved locally. Export them if needed, then reload ESP32 presets to use the controller's version.") }
                        return (try client.savePresets(local, serial: serial, expectedRevision: remote.revision, wakeInputs: routes, wakeEnabled: remoteEnabled), true)
                    }
                    return (remote, false)
                }.value
                guard generation == routeGeneration else { return }
                // Edits made while the request was running remain pending. Advance
                // their base revision only after the captured list was saved.
                let editedDuringRequest = currentPresetProjection() != projection
                if editedDuringRequest {
                    if result.saved { configuration.esp32PresetRevision = result.document.revision }
                    configuration.esp32PresetPending = true
                    repeatSync = true
                } else {
                    receivingPresets = true
                    configuration.presets = try result.document.mergingShortcuts(from: configuration.presets)
                    if wakeUsesMonitorController {
                        if let setting = result.document.wakeEnabled { configuration.wakeup?.enabled = setting }
                        if let inputs = result.document.wakeInputs, result.document.wakeEnabled != nil || enabled != false || !inputs.isEmpty {
                            configuration.wakeup?.inputs = inputs
                        }
                    }
                    configuration.esp32PresetRevision = result.document.revision
                    configuration.esp32PresetPending = false
                    receivingPresets = false
                    esp32PresetSync = "\(result.document.presets.count) presets stored on ESP32 · revision \(result.document.revision)"
                    if usingMacFallback, canSwitchRoute, sessionAllowsControl {
                        switchRoute(to: settings)
                        return
                    }
                }
            } catch {
                guard generation == routeGeneration else { return }
                receivingPresets = false
                esp32PresetSync = error.localizedDescription
            }
            esp32PresetSyncing = false
            if repeatSync || presetSyncAgain {
                let reloadNext = presetReloadAgain
                presetSyncAgain = false; presetReloadAgain = false
                synchronizeESP32Presets(reload: reloadNext)
            }
        }
    }
    func updateHotkeys() {
        let enabled = configured && !recordingShortcut ? configuration.presets.filter { !configuration.keepLocalVisible || $0.includes(configuration.localInput) } : []
        hotkeyIssues = hotkeys.synchronize(enabled)
    }
    func shortcutRecording(_ active: Bool) { recordingShortcut = active; updateHotkeys() }
    func setShortcut(_ shortcut: PresetShortcut?, for id: UUID) {
        guard let index = configuration.presets.firstIndex(where: { $0.id == id }) else { return }
        do {
            var candidate = configuration; candidate.presets[index].shortcut = shortcut
            try candidate.validate()
            configuration = candidate
        } catch { self.error = error.localizedDescription }
    }
    func synchronizeState() {
        transition = coordinator.state
        busy = coordinator.busy
        monitors = coordinator.monitors.filter { $0.name.contains("U4025QW") }
        if configuration.monitorSerial.isEmpty, let first = monitors.first {
            configuration.monitorSerial = first.serial; configuration.monitorName = first.name
        }
        if !configuration.inputConfirmed, !inputChosenManually, !busy, let detected = status?.localInput { configuration.localInput = detected }
        connectMonitorControls()
        if brightnessKeys.isEnabled, !busy, !transition.quietObservation, monitorControls.displayedBrightness == nil {
            Task { await monitorControls.refresh(ifStale: true) }
        }
    }
    func refresh(quietly: Bool = false) {
        // The initial probe will refresh the selected route. Starting remote reads
        // now would delay fallback and briefly show a network timeout on launch.
        guard !checkingInitialRoute else { return }
        // Quiet status sampling must not queue another full DDC scan in a key burst.
        if quietly && monitorControls.working { return }
        if transition.phase == "unavailable", sessionAllowsControl {
            coordinator.setAvailability(nil)
        }
        coordinator.refresh(configuration: configuration, quietly: quietly)
    }
    private var idleTimer: Timer?
    private var sleepTimestamp: TimeInterval = 0

    var isPoweredOn: Bool {
        if isDisplaySleeping { return false }
        return transition.monitor?.isPoweredOn ?? true
    }

    @discardableResult
    func requestPower(_ on: Bool) throws -> UUID {
        let id = try coordinator.submitPower(on, configuration: configuration) { [weak self] failure in
            guard let self else { return }
            if let failure { self.error = failure.localizedDescription }
            else if !on {
                self.sleepTimestamp = ProcessInfo.processInfo.systemUptime
                self.startIdleWatcher()
            }
        }
        stopIdleWatcher()
        return id
    }

    private func startIdleWatcher() {
        idleTimer?.invalidate()
        idleTimer = Timer.scheduledTimer(withTimeInterval: 0.25, repeats: true) { [weak self] _ in
            Task { @MainActor [weak self] in
                guard let self, !self.isPoweredOn else { return }
                let now = ProcessInfo.processInfo.systemUptime
                guard now - self.sleepTimestamp > 1.5 else { return }
                let idle = CGEventSource.secondsSinceLastEventType(.combinedSessionState, eventType: .init(rawValue: ~0)!)
                if idle < 0.25 {
                    do { try self.requestPower(true) } catch { self.error = error.localizedDescription }
                }
            }
        }
    }

    private func stopIdleWatcher() {
        idleTimer?.invalidate()
        idleTimer = nil
    }

    func previous() {
        guard let preset = previousPreset else { return }
        apply(preset)
    }
    func refreshMonitorHDR() {
        guard !monitorHDR.busy else { return }
        let id = monitors.first { $0.serial == configuration.monitorSerial }?.displayID
        monitorHDR.refresh(displayID: id)
        monitorControls.updateHDR(monitorHDR.supported ? monitorHDR.enabled : nil)
    }
    func setHDR(_ enabled: Bool) {
        let serial = configuration.monitorSerial
        monitorControls.enqueueHDR(enabled) { [weak self] in
            guard let self, self.configuration.monitorSerial == serial else { return }
            await self.monitorHDR.setEnabled(enabled) { desired in try await self.engine.prepareHDR(desired, serial: serial) }
            self.refreshMonitorHDR()
            await self.monitorControls.refresh()
        }
    }
    func connectMonitorControls() {
        monitorControls.connect(serial: configuration.monitorSerial, engine: engine, displayID: activeESP32Monitor == nil ? monitors.first { $0.serial == configuration.monitorSerial }?.displayID : nil)
        monitorControls.refreshHDR = { [weak self] in self?.refreshMonitorHDR() }
        refreshMonitorHDR()
        monitorControls.acceptsChanges = { [weak self] in
            guard let self else { return false }
            return self.configured && !self.checkingInitialRoute && self.sessionAllowsControl && self.isPoweredOn
        }
        monitorControls.allowsControl = { [weak self] in
            guard let self else { return false }
            return self.configured && !self.checkingInitialRoute && !self.busy && !self.monitorHDR.busy && !self.monitorControls.suspended && self.sessionAllowsControl && self.isPoweredOn
        }
    }
    private var inputChosenManually = false
    func selectInput(_ input: VideoInput) {
        guard !busy else { return }
        inputChosenManually = true
        var updated = configuration
        updated.inputConfirmed = false
        updated.localInput = input
        configuration = updated
    }
    func selectMonitor(_ serial: String) {
        guard !busy else { return }
        inputChosenManually = false
        var updated = configuration
        updated.monitorSerial = serial
        updated.monitorName = monitors.first { $0.serial == serial }?.name ?? "Monitor"
        updated.inputConfirmed = false
        configuration = updated
        refresh()
    }
    func confirmInput() {
        if !configured {
            guard !busy, monitors.contains(where: { $0.serial == configuration.monitorSerial }) else { return }
            configuration.inputConfirmed = true
            if pendingSync { synchronizeESP32Presets() }
        }
        selectedPage = "presets"
    }
    @discardableResult
    func request(_ preset: DisplayPreset) throws -> UUID {
        if activeESP32Monitor != nil && configuration.esp32PresetPending == true {
            synchronizeESP32Presets()
            throw ControlError.message("Preset edits are still being saved to ESP32. Wait for synchronization, then select the preset again.")
        }
        let id = try coordinator.submit(preset, configuration: configuration)
        error = nil
        return id
    }
    func apply(_ preset: DisplayPreset) {
        guard configured else { selectedPage = "setup"; openWindow?(); return }
        do { _ = try request(preset); error = nil }
        catch { self.error = error.localizedDescription }
    }
    func savePreset(_ preset: DisplayPreset, original: DisplayPreset?) throws {
        configuration = try configuration.replacingPreset(preset, original: original)
    }
    func deletePreset(_ preset: DisplayPreset) {
        guard configuration.presets.contains(preset) else {
            error = "This preset has changed. Review it before deleting."
            return
        }
        configuration.presets.removeAll { $0.id == preset.id }
    }
    func reorderPresets(_ orderedIDs: [UUID]) {
        guard !busy, orderedIDs.count == configuration.presets.count,
              Set(orderedIDs) == Set(configuration.presets.map(\.id)) else { return }
        let byID = Dictionary(uniqueKeysWithValues: configuration.presets.map { ($0.id, $0) })
        configuration.presets = orderedIDs.compactMap { byID[$0] }
    }
    func exportConfiguration() {
        let panel = NSSavePanel(); panel.nameFieldStringValue = "OpenDDPM-presets.json"
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            try ConfigurationFile.save(configuration.presetExport, to: url)
        } catch { self.error = error.localizedDescription }
    }
    func importConfiguration() {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.allowedContentTypes = [.json]
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            let imported = try ConfigurationFile.load(url)
            // Share presets between Macs without copying the other Mac's input assignment.
            for preset in imported.presets { try preset.validateForEditing() }
            let existing = configuration.presets
            if !existing.isEmpty {
                let alert = NSAlert()
                alert.messageText = "Replace all presets?"
                alert.informativeText = "This will replace \(existing.count) presets and their hotkeys with \(imported.presets.count) from \(url.lastPathComponent)." +
                    (activeESP32Monitor != nil ? " Changes will sync to ESP32." : "")
                alert.addButton(withTitle: "Cancel")
                alert.addButton(withTitle: "Replace presets").hasDestructiveAction = true
                guard alert.runModal() == .alertSecondButtonReturn else { return }
            }
            guard !busy, existing == configuration.presets else {
                throw ControlError.message("Monitor activity or preset changes interrupted the import. Try again.")
            }
            configuration.presets = imported.presets
        } catch { self.error = "Could not import presets: \(error.localizedDescription)" }
    }
    func toggleLogin(_ enabled: Bool) {
        do { if enabled { try SMAppService.mainApp.register() } else { try SMAppService.mainApp.unregister() }; objectWillChange.send() }
        catch { self.error = "Login launch could not be changed: \(error.localizedDescription). Move OpenDDPM to Applications first." }
    }
}
