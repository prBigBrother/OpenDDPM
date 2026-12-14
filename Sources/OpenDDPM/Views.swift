import SwiftUI
import CoreImage

// Avoid the State macro supplied by newer SDKs when building with Command Line Tools.
typealias ViewState<Value> = SwiftUI.State<Value>

let accent = Color.accentColor
let warningColor = Color.orange
let errorColor = Color.red

struct IconButton: View {
    var icon: String
    var help: String
    var role: ButtonRole? = nil
    var action: () -> Void

    var body: some View {
        Button(role: role, action: action) {
            Label(help, systemImage: icon)
        }
        .labelStyle(.iconOnly)
        .help(help)
    }
}

struct StatusBanner: View {
    var message: String
    var isError = false

    var body: some View {
        Label(message, systemImage: isError ? "exclamationmark.triangle" : "info.circle")
            .font(.callout)
            .foregroundStyle(isError ? errorColor : warningColor)
            .fixedSize(horizontal: false, vertical: true)
            .accessibilityElement(children: .combine)
    }
}

enum AppAppearance: String, CaseIterable, Identifiable {
    case system, light, dark
    var id: String { rawValue }
    var title: String { switch self { case .system: return "System"; case .light: return "Light"; case .dark: return "Dark" } }
    var colorScheme: ColorScheme? { switch self { case .system: return nil; case .light: return .light; case .dark: return .dark } }
    var nsAppearance: NSAppearance? { switch self { case .system: return nil; case .light: return NSAppearance(named: .aqua); case .dark: return NSAppearance(named: .darkAqua) } }
}

private struct AppMark: View {
    @Environment(\.colorScheme) private var colorScheme
    let size: CGFloat

    var body: some View {
        Group {
            if colorScheme == .light, let logo = NSImage(named: "logo") {
                Image(nsImage: logo).resizable()
            } else {
                // Draw the split display directly on the dark setup background.
                VStack(spacing: 0) {
                    HStack(spacing: 2) {
                        Color(red: 0.17, green: 0.59, blue: 1).frame(width: 15)
                        Color(red: 0.18, green: 0.85, blue: 0.74)
                    }
                    .frame(width: 26, height: 14)
                    .clipShape(RoundedRectangle(cornerRadius: 2))
                    .padding(2)
                    .overlay(RoundedRectangle(cornerRadius: 4).strokeBorder(lineWidth: 1.5))
                    Rectangle().frame(width: 3, height: 3)
                    Capsule().frame(width: 14, height: 2)
                }
                .foregroundStyle(.primary.opacity(0.8))
                .scaleEffect(size / 36)
            }
        }
        .frame(width: size, height: size)
        .accessibilityHidden(true)
    }
}

private enum SettingsPage: String, Identifiable {
    case setup, monitor, presets, hotkeys, automation, about
    #if !OPENDDPM_NO_ESP32_SETTINGS
    case esp32
    #endif
    var id: String { rawValue }
    var title: String {
        switch self {
        case .setup: return "Monitor & inputs"
        case .monitor: return "Monitor controls"
        case .presets: return "Presets"
        case .hotkeys: return "Hotkeys"
        case .automation: return "Apple Home"
        case .about: return "General & about"
        #if !OPENDDPM_NO_ESP32_SETTINGS
        case .esp32: return "ESP32"
        #endif
        }
    }
    var icon: String {
        switch self {
        case .setup: return "display"
        case .monitor: return "slider.horizontal.3"
        case .presets: return "rectangle.split.2x1"
        case .hotkeys: return "command"
        case .automation: return "house"
        case .about: return "gearshape"
        #if !OPENDDPM_NO_ESP32_SETTINGS
        case .esp32: return "cpu"
        #endif
        }
    }
}

struct ConfigurationView: View {
    @ObservedObject var store: AppStore
    @AppStorage("OpenDDPM.appearance") private var appearanceRaw = AppAppearance.system.rawValue
    @ViewState private var sidebarVisible = true
    @FocusState private var focusedPage: SettingsPage?
    private var page: SettingsPage { SettingsPage(rawValue: store.selectedPage) ?? .setup }

    @ViewBuilder
    private func destination(_ item: SettingsPage) -> some View {
        let selected = page == item
        let button = Button { store.selectedPage = item.rawValue } label: {
            HStack(spacing: 10) {
                Image(systemName: item.icon).frame(width: 20)
                    .foregroundStyle(selected ? Color.primary : .secondary)
                Text(item.title).fontWeight(selected ? .semibold : .regular)
                Spacer(minLength: 0)
            }
            .frame(height: 36)
            .padding(.horizontal, 12)
            .background(selected ? accent.opacity(0.16) : .clear, in: RoundedRectangle(cornerRadius: 8))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .focused($focusedPage, equals: item)
        .accessibilityAddTraits(selected ? .isSelected : [])
        .accessibilityIdentifier("nav-\(item.rawValue)")

        if #available(macOS 14, *) {
            // Keep keyboard navigation visible without drawing a second box over the selection.
            button.focusEffectDisabled().overlay {
                if focusedPage == item && !selected {
                    RoundedRectangle(cornerRadius: 8).strokeBorder(accent, lineWidth: 2)
                        .allowsHitTesting(false)
                }
            }
        } else {
            button
        }
    }

    private var sidebar: some View {
        VStack(spacing: 0) {
            VStack(spacing: 4) {
                destination(.presets)
                destination(.monitor)
                destination(.hotkeys)
                Divider().padding(.vertical, 8)
                destination(.setup)
                destination(.automation)
                #if !OPENDDPM_NO_ESP32_SETTINGS
                destination(.esp32)
                #endif
                destination(.about)
            }
            .padding(.top, 20)
            .padding(.horizontal, 12)
            Spacer()
            Divider()
            Button { store.selectedPage = "setup" } label: {
                VStack(alignment: .leading, spacing: 4) {
                    Text(store.configured ? store.configuration.monitorName : "Set up monitor")
                        .font(.headline).lineLimit(1)
                    Text(store.configured ? "This Mac on \(store.configuration.localInput.title)" : "Confirm this Mac’s input")
                        .font(.callout).foregroundStyle(.secondary)
                    if store.usingMacFallback {
                        Text("Mac fallback").font(.callout.weight(.medium))
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle())
                .padding(16)
            }.buttonStyle(.plain)
        }
        .frame(width: 208)
        .background(.regularMaterial)
    }

    @ViewBuilder private var content: some View {
        switch page {
        case .setup: SetupView(store: store)
        case .monitor: MonitorSettingsView(store: store, controls: store.monitorControls)
        case .presets: PresetsView(store: store)
        case .hotkeys: HotkeysView(store: store)
        case .automation: AutomationSettingsView(store: store, homekit: store.homekit)
        case .about: AboutView(store: store)
        #if !OPENDDPM_NO_ESP32_SETTINGS
        case .esp32: ESP32SettingsView(store: store)
        #endif
        }
    }

    var body: some View {
        HStack(spacing: 0) {
            if sidebarVisible { sidebar; Divider() }
            VStack(spacing: 0) {
                HStack(spacing: 12) {
                    IconButton(icon: "sidebar.left", help: "Toggle sidebar") { sidebarVisible.toggle() }
                        .buttonStyle(.borderless)
                    Text(page.title).font(.title2.weight(.semibold)).accessibilityAddTraits(.isHeader)
                    Spacer()
                    if page != .setup {
                        IconButton(icon: "arrow.clockwise", help: "Refresh monitor status") { store.refresh() }
                            .disabled(store.busy)
                    }
                }
                .padding(.horizontal, 20).frame(height: 56)
                Divider()
                content.id(page).frame(maxWidth: .infinity, maxHeight: .infinity)
                MonitorFeedback(store: store)
            }
        }
        .frame(minWidth: 800, minHeight: 560)
        .preferredColorScheme(AppAppearance(rawValue: appearanceRaw)?.colorScheme)
        .onAppear { NSApp.appearance = AppAppearance(rawValue: appearanceRaw)?.nsAppearance }
        .onChange(of: appearanceRaw) { NSApp.appearance = AppAppearance(rawValue: $0)?.nsAppearance }
        .alert("OpenDDPM", isPresented: Binding(get: { store.error != nil }, set: { if !$0 { store.error = nil } })) {
            Button("OK") { store.error = nil }
        } message: { Text(store.error ?? "") }
    }
}

private struct MonitorFeedback: View {
    @ObservedObject var store: AppStore
    var body: some View {
        let state = store.transition
        let needsCheck = state.error != nil || state.phase == "unverified"
        VStack(alignment: .leading, spacing: 8) {
            if let warning = state.wakeWarning {
                StatusBanner(message: "Bluetooth wake: " + warning, isError: true)
            }
            HStack(spacing: 8) {
                if store.busy {
                    ProgressView().controlSize(.small)
                    Text(store.progress).lineLimit(2)
                } else if needsCheck {
                    StatusBanner(message: state.error ?? state.progress, isError: state.error != nil)
                    Spacer(minLength: 0)
                    if store.selectedPage != "setup" {
                        Button("Retry verification") { store.refresh() }
                    }
                } else if let time = state.observedAt, let status = store.status {
                    Image(systemName: state.quietObservation ? "clock" : "checkmark.circle")
                    Text(state.quietObservation ? "Silent HDMI, last checked" : "Last checked")
                    Text(time, format: .dateTime.month().day().hour().minute())
                    Spacer()
                    Text(status.description).lineLimit(1)
                } else {
                    Text(store.progress)
                }
            }
            .textSelection(.enabled)
        }
        .font(.callout).foregroundStyle(.secondary)
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(.horizontal, 20).padding(.vertical, 12)
        .background(.bar).overlay(alignment: .top) { Divider() }
    }
}

#if !OPENDDPM_NO_ESP32_SETTINGS
private struct ESP32SettingsView: View {
    @ObservedObject var store: AppStore

    var body: some View {
        Form {
            ESP32MonitorSetupView(store: store)
            WakeSetupView(store: store)
        }
        .formStyle(.grouped)
    }
}

private struct WakeSetupView: View {
    @ObservedObject var store: AppStore
    @ViewState private var snapshot: WakeStatus?
    @ViewState private var pairingError: String?
    @ViewState private var pairingOpened = false
    @ViewState private var pairing = false
    @ViewState private var message: String?
    @ViewState private var loading = false
    private var settings: Binding<WakeConfiguration> {
        Binding(get: { store.configuration.wakeup ?? WakeConfiguration() }, set: { store.configuration.wakeup = $0 })
    }
    var body: some View {
        Section("Bluetooth wake") {
            Toggle("Enable Bluetooth wake", isOn: settings.enabled)
            Group {
                TextField("ESP32 address", text: settings.endpoint)
                    .onChange(of: store.configuration.wakeup?.endpoint) { _ in snapshot = nil }
                if let controller = store.activeESP32Monitor {
                    Button("Use monitor controller for wake") {
                        var updated = settings.wrappedValue; updated.endpoint = controller.endpoint
                        updated.token = nil; updated.enabled = true
                        settings.wrappedValue = updated; snapshot = nil
                    }
                }
                if store.wakeUsesMonitorController && store.activeESP32Monitor == nil {
                    Text("Bluetooth wake is paused while the monitor controller is unavailable.")
                        .font(.callout).foregroundStyle(.secondary)
                } else if store.wakeUsesMonitorController {
                    Button(pairing ? "Opening pairing…" : "Pair this Mac with ESP32 keyboard") {
                        guard let configuration = store.controllerWakeConfiguration else { return }
                        pairing = true
                        pairingError = nil
                        Task {
                            defer { pairing = false }
                            do {
                                _ = try await WakeClient().request(configuration, path: "/api/v1/wake/pairing", method: "POST")
                                guard configuration.endpoint == settings.wrappedValue.endpoint else { return }
                                pairingOpened = true
                            } catch { pairingError = error.localizedDescription }
                        }
                    }
                    .disabled(pairing)
                    .alert("Bluetooth pairing opened", isPresented: $pairingOpened) {
                        Button("OK", role: .cancel) {}
                    } message: {
                        Text("Connect to the ESP32 keyboard in Bluetooth settings within two minutes.")
                    }
                    if let pairingError { StatusBanner(message: pairingError, isError: true) }
                }
                Button("Refresh devices") {
                    Task { await refreshDevices() }
                }.disabled(store.wakeUsesMonitorController && store.activeESP32Monitor == nil)
                ForEach(VideoInput.allCases) { input in
                    let selected = settings.wrappedValue.inputs[input.rawValue] ?? ""
                    let addresses = Array(Set((snapshot?.paired ?? []) + (snapshot?.devices.map(\.address) ?? []) + (selected.isEmpty ? [] : [selected]))).sorted()
                    Picker(input.title, selection: Binding(get: { settings.wrappedValue.inputs[input.rawValue] ?? "" }, set: {
                        var updated = settings.wrappedValue; updated.inputs[input.rawValue] = $0; settings.wrappedValue = updated
                    })) {
                        Text("No wake device").tag("")
                        ForEach(addresses, id: \.self) { address in
                            Text((settings.wrappedValue.deviceNames?[address.uppercased()] ?? snapshot?.name(for: address) ?? "Saved Mac") + (store.wakeUsesMonitorController ? " · " + address.suffix(5) : "") + deviceStatus(address)).tag(address)
                        }
                    }
                }
                Text("Assign a Mac to each input. Split layouts wake both Macs. A wake-only ESP32 needs an awake Mac running OpenDDPM.")
                    .font(.caption).foregroundStyle(.secondary)
                if let message { StatusBanner(message: message, isError: true) }
            }
            .disabled(!settings.wrappedValue.enabled)
        }
        .task(id: "\(settings.wrappedValue.enabled):\(settings.wrappedValue.endpoint):\(store.activeESP32Monitor != nil)") {
            message = nil
            pairingError = nil
            snapshot = nil
            guard settings.wrappedValue.enabled, store.controllerWakeConfiguration != nil else { return }
            while !Task.isCancelled {
                await refreshDevices()
                do { try await Task.sleep(nanoseconds: 3_000_000_000) }
                catch { break }
            }
        }
    }
    private func deviceStatus(_ address: String) -> String {
        guard settings.wrappedValue.enabled else { return "" }
        guard message == nil, let snapshot else { return " · Status unknown" }
        guard let device = snapshot.devices.first(where: { $0.address.caseInsensitiveCompare(address) == .orderedSame }) else { return " · Disconnected" }
        return device.ready ? " · Ready" : " · Connected, HID not ready"
    }
    @MainActor private func refreshDevices() async {
        guard settings.wrappedValue.enabled, !loading, let configuration = store.controllerWakeConfiguration else { return }
        loading = true
        defer { loading = false }
        do {
            let result = try await WakeClient().status(configuration)
            guard !Task.isCancelled, settings.wrappedValue.enabled, settings.wrappedValue.endpoint == configuration.endpoint else { return }
            snapshot = result; message = nil
            var updated = settings.wrappedValue
            var names = updated.deviceNames ?? [:]
            for address in result.paired + result.devices.map(\.address) {
                let name = result.name(for: address)
                if name != "Unnamed Mac" { names[address.uppercased()] = name }
            }
            if !names.isEmpty, names != updated.deviceNames {
                updated.deviceNames = names; settings.wrappedValue = updated
            }
        } catch {
            guard !Task.isCancelled, settings.wrappedValue.enabled, settings.wrappedValue.endpoint == configuration.endpoint else { return }
            snapshot = nil; message = error.localizedDescription
        }
    }
}

private struct ESP32MonitorSetupView: View {
    @ObservedObject var store: AppStore
    @ViewState private var draft = ESP32MonitorConfiguration()
    @ViewState private var message: String?
    @ViewState private var failed = false
    @ViewState private var confirmingReload = false

    private func save(_ settings: ESP32MonitorConfiguration) {
        do {
            try store.saveControllerSettings(settings)
            draft = settings
            failed = false
            message = "Controller settings saved."
        } catch {
            failed = true
            message = error.localizedDescription
        }
    }

    var body: some View {
        Section {
            LabeledContent("Active control", value: store.controlLabel)
            Toggle("Control monitor through ESP32", isOn: Binding(get: { draft.enabled }, set: { enabled in
                var updated = draft
                updated.enabled = enabled
                if let saved = store.configuration.esp32Monitor, saved == draft, !enabled || (try? updated.validate()) != nil {
                    save(updated)
                } else {
                    draft = updated
                    message = nil
                }
            }))
            TextField("Controller address", text: $draft.endpoint)
                .disabled(!draft.enabled)
            SecureField("Access token", text: $draft.token)
                .disabled(!draft.enabled)
            Button("Save controller settings") { save(draft) }
                .disabled(store.configuration.esp32Monitor == draft)
            if let message {
                if failed { StatusBanner(message: message, isError: true) }
                else { Text(message).font(.callout) }
            }
        } header: {
            Text("ESP32 monitor")
        } footer: {
            Text("If ESP32 goes offline, this Mac uses DDC/CI over its display cable. Control returns to ESP32 after preset sync. Turn this off to stay on Mac control.")
        }
        .onAppear { draft = store.configuration.esp32Monitor ?? ESP32MonitorConfiguration() }

        if store.preferredController != nil {
            Section("Shared presets") {
                if !store.esp32PresetSync.isEmpty { Text(store.esp32PresetSync).font(.caption).textSelection(.enabled) }
                HStack {
                    Button("Sync presets now") { store.synchronizeESP32Presets() }
                    Button("Reload ESP32 presets…") { confirmingReload = true }
                        .alert("Replace local presets and wake settings?", isPresented: $confirmingReload) {
                            Button("Reload from ESP32", role: .destructive) { store.synchronizeESP32Presets(reload: true) }
                            Button("Cancel", role: .cancel) {}
                        } message: {
                            Text("Any local edits that haven’t synced will be lost. Export your presets first to keep a copy.")
                        }
                }.disabled(store.esp32PresetSyncing || !store.configured)
                if !store.configured {
                    Button("Set up monitor") { store.selectedPage = "setup" }
                }
            }
        }
        if let configuration = store.activeESP32Monitor {
            Section("Apple Home") { ESP32HomePairingView(store: store) }
            Section("Background checks") { SilentHDMISetupView(configuration: configuration) }
            Section("Device power") { HDMICECSetupView(configuration: configuration) }
        }
    }
}

private struct SilentHDMISetupView: View {
    let configuration: ESP32MonitorConfiguration
    @ViewState private var status: ESP32MonitorTransport.SilentHDMIStatus?
    @ViewState private var loading = false
    @ViewState private var error: String?
    @Environment(\.scenePhase) private var scenePhase

    var body: some View {
        Toggle("Silent HDMI", isOn: Binding(
            get: { status?.enabled ?? false },
            set: { update(enabled: $0) }
        ))
        .toggleStyle(.checkbox)
        .disabled(loading || status == nil)
        .accessibilityIdentifier("silent-hdmi-enabled")
        Text("If HDMI flickers, pause background checks while HDMI is visible. Manual controls and presets still work. This applies to both Macs.")
            .font(.caption).foregroundStyle(.secondary)
        if let status {
            Text(status.active ? "Silent HDMI is active." : status.enabled ? "Silent HDMI will activate when HDMI is displayed." : "Background monitor checks are enabled.")
                .font(.caption).foregroundStyle(.secondary)
        }
        if let error { StatusBanner(message: error, isError: true) }
        Button("Refresh Silent HDMI status") { update() }
            .disabled(loading)
            .onAppear { update() }
            .onChange(of: scenePhase) { phase in if phase == .active { update() } }
    }

    private func update(enabled: Bool? = nil) {
        guard !loading else { return }
        loading = true; error = nil
        Task { @MainActor in
            defer { loading = false }
            do {
                status = try await Task.detached {
                    try ESP32MonitorTransport(configuration: configuration).silentHDMI(enabled: enabled)
                }.value
            } catch {
                // Do not display an optimistic checkbox after an ambiguous PUT.
                status = nil; self.error = error.localizedDescription
            }
        }
    }
}

private struct HDMICECSetupView: View {
    let configuration: ESP32MonitorConfiguration
    @ViewState private var status: ESP32MonitorTransport.CECStatus?
    @ViewState private var loading = false
    @ViewState private var error: String?
    @Environment(\.scenePhase) private var scenePhase

    var body: some View {
        Toggle("Enable HDMI-CEC", isOn: Binding(
            get: { status?.enabled ?? false },
            set: { update(enabled: $0) }
        ))
        .toggleStyle(.checkbox)
        .disabled(loading || status == nil)
        .accessibilityIdentifier("hdmi-cec-enabled")
        Text("ESP32 wakes the HDMI device when the monitor is on and HDMI is selected. Switching away from HDMI or turning off the monitor puts the device in standby. This applies to both Macs.")
            .font(.caption).foregroundStyle(.secondary)
        if let status { Text(status.summary).font(.caption).textSelection(.enabled) }
        if let error { StatusBanner(message: error, isError: true) }
        Button("Refresh HDMI-CEC status") { update() }.disabled(loading)
            .onAppear { update() }
            .onChange(of: scenePhase) { phase in if phase == .active { update() } }
    }

    private func update(enabled: Bool? = nil) {
        guard !loading else { return }
        loading = true; error = nil
        Task { @MainActor in
            defer { loading = false }
            do {
                status = try await Task.detached {
                    try ESP32MonitorTransport(configuration: configuration).hdmiCEC(enabled: enabled)
                }.value
            } catch {
                // A lost PUT response is ambiguous. Reload before allowing a
                // further edit; never display an optimistic saved checkbox.
                status = nil; self.error = error.localizedDescription
            }
        }
    }
}
#endif

private struct SetupView: View {
    @ObservedObject var store: AppStore

    private var discover: some View {
        Button("Discover monitors") { store.refresh() }
            .disabled(store.busy)
            .accessibilityIdentifier("discover")
    }

    var body: some View {
        if store.monitors.isEmpty && !store.configured {
            VStack(spacing: 16) {
                AppMark(size: 72)
                Text(store.busy ? "Looking for your monitor…" : "Connect your Dell U4025QW")
                    .font(.title2.weight(.semibold))
                Text("Connect the video cable to this Mac and turn on DDC/CI in the monitor menu. You’ll confirm the input before switching layouts.")
                    .multilineTextAlignment(.center).foregroundStyle(.secondary).frame(maxWidth: 340)
                discover.buttonStyle(.borderedProminent).controlSize(.large)
            }
        } else {
            Form {
                Section {
                    if !store.monitors.isEmpty {
                        Picker("Monitor", selection: Binding(get: { store.configuration.monitorSerial }, set: { store.selectMonitor($0) })) {
                            if !store.monitors.contains(where: { $0.serial == store.configuration.monitorSerial }) {
                                Text("Choose monitor").tag(store.configuration.monitorSerial)
                            }
                            ForEach(store.monitors) { Text("\($0.name) · \($0.serial)").tag($0.serial) }
                        }
                        .disabled(store.busy)
                    } else {
                        LabeledContent("Saved monitor", value: store.configuration.monitorName)
                    }
                    discover
                }
                inputSettings
            }
            .formStyle(.grouped)
        }
    }

    @ViewBuilder private var inputSettings: some View {
        Section {
            Picker("Connected input", selection: Binding(get: { store.configuration.localInput }, set: {
                store.selectInput($0)
            })) {
                ForEach(VideoInput.allCases) { Text($0.title).tag($0) }
            }
            .accessibilityIdentifier("local-input")
            if let detected = store.status?.localInput {
                LabeledContent("Detected connection", value: detected.title)
            }
            if store.configuration.inputConfirmed {
                Label("Input confirmed", systemImage: "checkmark.circle")
                    .foregroundStyle(.secondary)
            }
            Button(store.configured ? "View presets" : "Confirm input & view presets") { store.confirmInput() }
                .buttonStyle(.borderedProminent)
                .disabled(!store.configured && !store.monitors.contains(where: { $0.serial == store.configuration.monitorSerial }))
                .accessibilityIdentifier("confirm-input")
        } header: {
            Text("This Mac’s input")
        } footer: {
            Text("Choose the port this Mac’s cable plugs into. Confirming keeps the current layout.")
        }
        .disabled(store.busy)
        Section {
            Toggle("Keep this Mac visible", isOn: $store.configuration.keepLocalVisible)
        } footer: {
            Text("Blocks presets that exclude \(store.configuration.localInput.title). \(store.activeESP32Monitor == nil ? "If turned off, a preset can hide this Mac and interrupt monitor control." : "ESP32 can continue controlling and verifying the monitor while this Mac’s input is hidden.")")
        }
        .disabled(store.busy)
    }
}

private struct HotkeysView: View {
    @ObservedObject var store: AppStore

    var body: some View {
        Form {
            Section("Preset shortcuts") {
                if store.configuration.presets.isEmpty {
                    HStack {
                        Text("Create a preset to assign a shortcut.")
                        Spacer()
                        Button("View presets") { store.selectedPage = "presets" }
                    }
                }
                ForEach(store.configuration.presets) { preset in
                    HStack(alignment: .center, spacing: 16) {
                        LayoutPreview(preset: preset, miniature: true, showLabels: false)
                            .frame(width: 52, height: 24)
                        VStack(alignment: .leading, spacing: 4) {
                            Text(preset.name)
                            Text(preset.detail).font(.caption).foregroundStyle(.secondary)
                            if let issue = store.hotkeyIssues[preset.id] {
                                Text(issue).font(.caption).foregroundStyle(warningColor)
                            } else if store.configuration.keepLocalVisible && !preset.includes(store.configuration.localInput) {
                                Text("Inactive: this preset hides this Mac").font(.caption).foregroundStyle(.secondary)
                            } else if !store.configured {
                                Text("Complete monitor setup to activate").font(.caption).foregroundStyle(.secondary)
                            } else if preset.shortcut != nil {
                                Text("Active globally").font(.caption).foregroundStyle(.secondary)
                            }
                        }
                        Spacer(minLength: 16)
                        HStack(alignment: .center, spacing: 8) {
                            ShortcutRecorder(preset: preset, capture: { store.setShortcut($0, for: preset.id) }, recordingChanged: { store.shortcutRecording($0) })
                                .frame(width: 145, height: 28)
                            IconButton(icon: "xmark.circle", help: "Clear hotkey for \(preset.name)", role: .destructive) {
                                store.setShortcut(nil, for: preset.id)
                            }
                            .frame(width: 28, height: 28)
                            .disabled(preset.shortcut == nil)
                        }
                        .fixedSize()
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(.vertical, 4)
                }
            }
            Text("Use Control, Option or Command with a key. Press Escape to cancel recording.")
                .font(.caption).foregroundStyle(.secondary)
        }
        .formStyle(.grouped)
    }
}

private struct AboutView: View {
    @ObservedObject var store: AppStore
    @AppStorage("OpenDDPM.appearance") private var appearanceRaw = AppAppearance.system.rawValue

    var body: some View {
        Form {
            Section("General") {
                Picker("Appearance", selection: $appearanceRaw) {
                    ForEach(AppAppearance.allCases) { Text($0.title).tag($0.rawValue) }
                }
                .accessibilityIdentifier("appearance-picker")
                Toggle("Launch OpenDDPM at login", isOn: Binding(get: { store.loginEnabled }, set: { store.toggleLogin($0) }))
            }
            Section("About OpenDDPM") {
                LabeledContent("Version", value: Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "—")
                LabeledContent("Monitor support", value: "Dell U4025QW")
                Text("Uses the monitor’s own Picture-by-Picture and Picture-in-Picture controls over DDC/CI.")
                    .font(.callout).foregroundStyle(.secondary)
            }
            Section("Open source") {
                Link("GitHub repository", destination: URL(string: "https://github.com/prBigBrother/OpenDDPM")!)
                Link("Download releases", destination: URL(string: "https://github.com/prBigBrother/OpenDDPM/releases")!)
                Text("Independent software. Not affiliated with Dell.").font(.caption).foregroundStyle(.secondary)
            }
        }
        .formStyle(.grouped)
    }
}
