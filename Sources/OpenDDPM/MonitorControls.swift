import SwiftUI
import Combine

struct MonitorSlider: View {
    @ObservedObject var controls: MonitorControls
    var feature: PictureFeature
    var disabled = false
    @ViewState private var draft = 0.0
    @ViewState private var editing = false
    private var reportedValue: Double? { feature.register == 0x10 ? controls.displayedBrightness : controls.displayedValue(for: feature).map(Double.init) }
    var body: some View {
        VStack(alignment: .leading, spacing: 5) {
            HStack {
                Text(feature.title)
                Spacer()
                Text(editing ? "\(Int(draft.rounded()))%" : reportedValue.map { "\(Int($0.rounded()))%" } ?? "Unavailable")
                    .foregroundStyle(.secondary).monospacedDigit()
            }
            Slider(value: Binding(get: { draft }, set: { value in
                draft = value
                controls.set(feature, to: Int(value.rounded()))
            }), in: 0...100, onEditingChanged: { active in
                editing = active
                if !active { draft = reportedValue ?? 0 }
            })
            .labelsHidden()
            .frame(maxWidth: .infinity)
            .accessibilityLabel(feature.title)
            .disabled(disabled || reportedValue == nil || (feature.register == 0x10 && !controls.canAdjustBrightness))
            .help((feature.register == 0x10 ? controls.brightnessLockReason : nil) ?? controls.failures[feature.register] ?? feature.title)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .onAppear { draft = reportedValue ?? 0 }
        .onChange(of: reportedValue) { value in
            if !editing { draft = value ?? 0 }
        }
    }
}

struct MonitorSettingsView: View {
    @ObservedObject var store: AppStore
    @ObservedObject var controls: MonitorControls
    @StateObject private var displayModes = MonitorDisplayModes()
    @ObservedObject var hdr: MonitorHDR
    init(store: AppStore, controls: MonitorControls) {
        self.store = store; self.controls = controls; self.hdr = store.monitorHDR
    }
    private var displayID: UInt32? { store.monitors.first { $0.serial == store.configuration.monitorSerial }?.displayID }
    var body: some View {
        Form {
            if !store.configured {
                HStack {
                    Text("Confirm this Mac’s input to enable monitor controls.")
                    Spacer()
                    Button("Set up monitor") { store.selectedPage = "setup" }
                }
            } else {
                Section {
                    HStack {
                        Text(store.configuration.monitorName).font(.headline)
                        Spacer()
                        if controls.working { ProgressView().controlSize(.small) }
                        Button("Refresh controls") { Task { await controls.refresh() } }
                            .disabled(!controls.canAcceptChanges || controls.working)
                    }
                    if let message = controls.message { StatusBanner(message: message, isError: true) }
                    if !controls.canAcceptChanges { Text("Wake and unlock this Mac and the monitor to adjust settings.") }
                }
                Section("Brightness & contrast") {
                    MonitorSlider(controls: controls, feature: .brightness)
                    if let reason = controls.brightnessLockReason { Text(reason).font(.caption).foregroundStyle(.secondary) }
                    Toggle("Automatic brightness", isOn: Binding(get: { controls.autoBrightness }, set: { controls.setAutoBrightness($0) }))
                        .disabled(controls.displayedValue(for: .automatic) == nil)
                    Picker("Automatic brightness range", selection: Binding(get: { (controls.displayedValue(for: .automatic) ?? 0) >> 6 & 3 }, set: { controls.setAutoRange($0) })) {
                        Text("Low").tag(0); Text("Medium").tag(1); Text("High").tag(2)
                    }.disabled(controls.displayedValue(for: .automatic) == nil || !controls.autoBrightness)
                    MonitorSlider(controls: controls, feature: .contrast)
                }
                .disabled(!controls.canAcceptChanges)
                Section("Audio") { MonitorSlider(controls: controls, feature: .volume) }
                    .disabled(!controls.canAcceptChanges)
                Section("Dynamic range") {
                    Toggle("HDR", isOn: Binding(get: { controls.hdrPreview ?? hdr.enabled }, set: { store.setHDR($0) }))
                    .disabled(!hdr.supported)
                    if hdr.enabled {
                        Text("HDR is on. Available brightness controls depend on the monitor and connection.").font(.caption).foregroundStyle(.secondary)
                    }
                    if let reason = hdr.unavailableReason { Text(reason).font(.caption).foregroundStyle(.secondary) }
                    if let error = hdr.error { Text(error).font(.caption).foregroundStyle(.red) }
                }
                .disabled(!controls.canAcceptChanges)
                Section("Color") {
                    Picker("Color preset", selection: Binding(get: { controls.displayedValue(for: .color) ?? -1 }, set: { controls.set(.color, to: $0) })) {
                        Text("Unavailable").tag(-1)
                        ForEach(PictureFeature.color.choices, id: \.value) { choice in Text(choice.title).tag(choice.value) }
                    }
                    if controls.values[PictureFeature.color.register] == nil {
                        Text("Current color preset unknown. OpenDDPM verifies your selection after applying it.").font(.caption).foregroundStyle(.secondary)
                    }
                }
                .disabled(!controls.canAcceptChanges)
                MonitorDisplayModesView(controller: displayModes, displayID: displayID)
                BrightnessKeysSettingsView(controller: store.brightnessKeys, osd: store.brightnessOSD)
            }
        }
        .formStyle(.grouped)
        .onChange(of: displayID) { _ in store.refreshMonitorHDR() }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didChangeScreenParametersNotification)) { _ in store.refreshMonitorHDR() }
        .task(id: controls.nativeObservationIdentity) {
            store.connectMonitorControls()
            store.refreshMonitorHDR()
            await controls.refresh(ifStale: true)
            await controls.observeNativeBrightness()
        }
    }
}

private struct QuickSliderRow: View {
    @ObservedObject var controls: MonitorControls
    let feature: PictureFeature
    let lowIcon: String
    let highIcon: String
    @ViewState private var draft = 0.0
    @ViewState private var editing = false
    private var reportedValue: Double? { feature.register == 0x10 ? controls.displayedBrightness : controls.displayedValue(for: feature).map(Double.init) }
    private var lock: String? { feature.register == 0x10 ? controls.brightnessLockReason : nil }
    private var enabled: Bool { lock == nil && reportedValue != nil }
    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            HStack {
                Text(feature.title).font(.body.weight(.medium))
                Spacer()
                Text(lock == nil ? (reportedValue.map { "\(Int($0.rounded()))%" } ?? "Unavailable") : "Auto")
                    .foregroundStyle(.secondary).font(.callout).monospacedDigit()
            }
            HStack(spacing: 8) {
                Image(systemName: lowIcon).frame(width: 18)
                Slider(value: Binding(get: { draft }, set: { value in
                    draft = value
                    controls.set(feature, to: Int(value.rounded()))
                }), in: 0...100, onEditingChanged: { active in
                    editing = active
                    if !active { draft = reportedValue ?? 0 }
                })
                .labelsHidden()
                .accessibilityLabel(feature.title)
                .disabled(!enabled)
                .frame(height: 22)
                Image(systemName: highIcon).frame(width: 22)
            }
            .foregroundStyle(enabled ? Color.primary : Color.secondary)
            .help(lock ?? controls.failures[feature.register] ?? feature.title)
        }
        .onAppear { draft = reportedValue ?? 0 }
        .onChange(of: reportedValue) { value in
            if !editing { draft = value ?? 0 }
        }
    }
}

struct QuickMonitorView: View {
    @ObservedObject var store: AppStore
    @ObservedObject var controls: MonitorControls
    var resize: (Bool) -> Void
    @ViewState private var expanded = false

    static let width: CGFloat = 344
    static let rowHeight: CGFloat = 44
    static func height(count: Int, expanded: Bool, configured: Bool) -> CGFloat {
        guard configured else { return 168 }
        let rows = max(1, min(count, expanded ? 9 : 4))
        // Header, sliders, section header, footer and two dividers.
        return 64 + 108 + 36 + 44 + 2 + CGFloat(rows) * rowHeight
    }

    private var issue: String? {
        if let error = store.error { return error }
        if store.busy { return nil }
        if let error = store.transition.error { return error }
        if store.transition.phase == "unverified" { return store.progress }
        return controls.message ?? store.transition.wakeWarning
    }

    private var summary: String {
        if let issue { return issue }
        if !store.configured { return "Confirm this Mac’s input to start." }
        if store.busy { return store.progress }
        if store.pendingSync { return store.esp32PresetSync.isEmpty ? "Waiting for ESP32 sync" : store.esp32PresetSync }
        if store.transition.quietObservation { return "Silent HDMI, last seen " + (store.matchingPreset?.name ?? store.status?.description ?? "unknown") }
        let layout = store.matchingPreset?.name ?? store.status?.description ?? store.progress
        return store.usingMacFallback ? "Mac fallback · " + layout : layout
    }

    private func open(_ page: String) {
        store.selectedPage = page
        store.openWindow?()
    }

    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 12) {
                Button { open(controls.message != nil ? "monitor" : "presets") } label: {
                    VStack(alignment: .leading, spacing: 4) {
                        Text(store.configuration.monitorName.isEmpty ? "OpenDDPM" : store.configuration.monitorName)
                            .font(.headline).lineLimit(1)
                        Text(summary).font(.callout).lineLimit(2)
                            .foregroundStyle(issue == nil ? Color.secondary : errorColor)
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .contentShape(Rectangle())
                }.buttonStyle(.plain).help(summary)
                if store.busy { ProgressView().controlSize(.small) }
                else {
                    IconButton(icon: "arrow.clockwise", help: "Refresh monitor status") { store.refresh() }
                }
                IconButton(icon: "gearshape", help: "Settings…") { open(store.configured ? "monitor" : "setup") }
            }
            .padding(.horizontal, 16).frame(height: 64)
            if store.configured {
                VStack(spacing: 8) {
                    QuickSliderRow(controls: controls, feature: .brightness, lowIcon: "sun.min.fill", highIcon: "sun.max.fill")
                    QuickSliderRow(controls: controls, feature: .volume, lowIcon: "speaker.fill", highIcon: "speaker.wave.3.fill")
                }
                .disabled(!controls.canAcceptChanges)
                .padding(.horizontal, 16).frame(height: 108)
                Divider()
                HStack {
                    Text("Presets").font(.headline)
                    Spacer()
                    if store.configuration.presets.count > 4 {
                        Button(expanded ? "Show fewer" : "Show all (\(store.configuration.presets.count))") {
                            expanded.toggle()
                            resize(expanded)
                        }
                        .buttonStyle(.link).accessibilityIdentifier("quick-presets-expand")
                    }
                }.padding(.horizontal, 16).frame(height: 36)
                if store.configuration.presets.isEmpty {
                    Button("Create a preset…") { open("presets") }
                        .frame(maxHeight: .infinity)
                } else {
                    ScrollView {
                        LazyVStack(spacing: 0) {
                            ForEach(Array(store.configuration.presets.prefix(expanded ? 100 : 4))) { preset in
                                QuickPresetRow(store: store, preset: preset)
                            }
                        }.padding(.horizontal, 8)
                    }
                    .id(expanded)
                }
            } else {
                Button("Set up monitor…") { open("setup") }
                    .buttonStyle(.borderedProminent).frame(maxHeight: .infinity)
            }
            Divider()
            HStack {
                Button("All presets…") { open("presets") }
                Spacer()
                Button("Quit OpenDDPM") { store.quitApplication?() }.disabled(store.busy)
            }
            .buttonStyle(.borderless).padding(.horizontal, 16).frame(height: 44)
        }
        .frame(width: Self.width)
        .onAppear { expanded = false }
        .onChange(of: store.configuration.presets.count) { count in
            if count <= 4 { expanded = false }
            resize(expanded)
        }
        .onChange(of: store.configured) { _ in expanded = false; resize(false) }
        .task(id: controls.nativeObservationIdentity) {
            guard store.configured else { return }
            store.connectMonitorControls()
            await controls.refresh(ifStale: true)
            await controls.observeNativeBrightness()
        }
    }
}

private struct QuickPresetRow: View {
    @ObservedObject var store: AppStore
    let preset: DisplayPreset
    @ViewState private var hovered = false

    var body: some View {
        let blocked = preset.blocksSwitch(in: store.configuration)
        let selected = store.applyingID == preset.id
        let matched = store.matchingPreset?.id == preset.id
        let enabled = !blocked && !selected && !store.pendingSync
        Button { store.apply(preset) } label: {
            HStack(spacing: 12) {
                LayoutPreview(preset: preset, miniature: true, showLabels: false)
                    .frame(width: 48, height: 22)
                VStack(alignment: .leading, spacing: 2) {
                    Text(preset.name).font(.body.weight(.medium)).lineLimit(1)
                    Text(blocked ? "Blocked by Keep this Mac visible" : preset.detail)
                        .font(.caption).foregroundStyle(.secondary).lineLimit(1)
                }
                Spacer(minLength: 0)
                if blocked { Image(systemName: "lock") }
                else if selected { ProgressView().controlSize(.small) }
                else if matched { Image(systemName: "checkmark").foregroundStyle(accent) }
                else if !preset.includes(store.configuration.localInput) { Image(systemName: "eye.slash") }
                else if let shortcut = preset.shortcut, store.hotkeyIssues[preset.id] == nil {
                    Text(shortcut.display).font(.callout).lineLimit(1).foregroundStyle(.secondary)
                }
            }
            .padding(.horizontal, 8).frame(height: QuickMonitorView.rowHeight)
            .background(hovered && enabled ? Color.primary.opacity(0.08) : .clear, in: RoundedRectangle(cornerRadius: 8))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain).disabled(!enabled)
        .onHover { hovered = $0 }
        .help(blocked ? "This preset hides this Mac’s input." : preset.name + " • " + preset.sourceNames)
        .accessibilityLabel(preset.name + ", " + preset.detail)
        .accessibilityValue(blocked ? "Blocked" : selected ? "Applying" : matched ? "Last verified layout" : "")
    }
}

struct BrightnessKeysSettingsView: View {
    @ObservedObject var controller: BrightnessKeyController
    @ObservedObject var osd: BrightnessOSD
    var body: some View {
        Section("Keyboard brightness") {
            Toggle("Use native brightness keys for this monitor", isOn: Binding(get: { controller.requested }, set: { controller.setEnabled($0) }))
            Toggle("Use F1/F2 as brightness keys", isOn: Binding(get: { controller.functionKeysEnabled }, set: { controller.setFunctionKeysEnabled($0) }))
                .disabled(!controller.requested)
            Text("For keyboards that send F1/F2 instead of brightness commands. Applies to all keyboards; Command, Control and Option shortcuts remain available.")
                .font(.caption).foregroundStyle(.secondary)
            Picker("Brightness indicator", selection: Binding(get: { osd.style }, set: { osd.setStyle($0) })) {
                ForEach(BrightnessHUDStyle.allCases, id: \.self) { Text($0.title).tag($0) }
            }
            Text(osd.style == .modern ? "OpenDDPM indicator with the current macOS appearance." : "Uses the classic macOS system indicator.")
                .font(.caption).foregroundStyle(.secondary)
            Text(controller.statusText).font(.caption).foregroundStyle(controller.isEnabled ? Color.secondary : Color.orange)
            Text("Requires Accessibility permission. Supports media brightness keys and legacy F14/F15 for the selected monitor. Option–Shift adjusts in smaller steps.")
                .font(.caption).foregroundStyle(.secondary)
            if let issue = controller.issue { Text(issue).font(.caption).foregroundStyle(.orange) }
            if let issue = osd.issue { Text(issue).font(.caption).foregroundStyle(.orange) }
        }
    }
}
