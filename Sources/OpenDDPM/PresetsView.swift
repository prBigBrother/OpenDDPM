import SwiftUI

private extension VideoInput {
    var paneColor: Color {
        switch self {
        case .dp: return Color(red: 0.36, green: 0.29, blue: 0.77)
        case .hdmi: return Color(red: 0.02, green: 0.46, blue: 0.43)
        case .thunderbolt: return Color(red: 0.05, green: 0.40, blue: 0.77)
        }
    }
}

extension DisplayPreset {
    var sourceNames: String {
        if layout == .full { return main.title }
        if layout.isPIP { return "\(main.title) with \(secondary.title) inset" }
        return "\(main.title) + \(secondary.title)"
    }

    func blocksSwitch(in configuration: AppConfiguration) -> Bool {
        configuration.keepLocalVisible && !includes(configuration.localInput)
    }
}

struct LayoutPreview: View {
    let preset: DisplayPreset
    var miniature = false
    var showLabels = true

    private var gap: CGFloat { miniature ? 1 : 3 }
    private var bezel: Color { Color(red: 0.11, green: 0.13, blue: 0.19) }

    var body: some View {
        GeometryReader { geometry in
            let size = geometry.size
            if preset.layout == .full {
                pane(preset.main)
            } else if preset.layout.isPIP {
                let scale: CGFloat = preset.layout == .pipSmall ? 0.32 : 0.44
                ZStack(alignment: .bottomTrailing) {
                    pane(preset.main, inset: true)
                    pane(preset.secondary)
                        .frame(width: size.width * scale, height: size.height * scale)
                        .overlay(Rectangle().strokeBorder(bezel, lineWidth: gap))
                        .padding(gap)
                }
            } else {
                HStack(spacing: gap) {
                    pane(preset.main).frame(width: (size.width - gap) * preset.layout.fraction)
                    pane(preset.secondary)
                }
            }
        }
        .clipShape(RoundedRectangle(cornerRadius: miniature ? 2 : 4))
        .padding(miniature ? 2 : 5)
        .background(bezel, in: RoundedRectangle(cornerRadius: miniature ? 4 : 8))
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("\(preset.layout.title), \(preset.sourceNames)")
    }

    private func pane(_ input: VideoInput, inset: Bool = false) -> some View {
        Rectangle().fill(input.paneColor)
            .overlay {
                if showLabels {
                    Text(input.short)
                        .font(.system(size: miniature ? 9 : 14, weight: .semibold, design: .rounded))
                        .lineLimit(1).minimumScaleFactor(0.65)
                        .foregroundStyle(.white)
                        .padding(.horizontal, miniature ? 1 : 4)
                        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: inset ? .topLeading : .center)
                        .padding(inset ? (miniature ? 3 : 8) : 0)
                }
            }
    }
}

private struct MonitorPreview: View {
    let preset: DisplayPreset
    var body: some View {
        VStack(spacing: 0) {
            LayoutPreview(preset: preset).aspectRatio(2.32, contentMode: .fit)
            Rectangle().fill(.secondary).frame(width: 16, height: 10)
            Capsule().fill(.secondary).frame(width: 64, height: 4)
        }
    }
}

private struct PresetDraft: Identifiable {
    let original: DisplayPreset?
    let value: DisplayPreset
    var id: UUID { value.id }
}

struct PresetsView: View {
    @ObservedObject var store: AppStore
    @ViewState private var editing: PresetDraft?
    @ViewState private var shortcutPreset: DisplayPreset?
    @ViewState private var deleting: DisplayPreset?
    @ViewState private var search = ""

    private var presets: [DisplayPreset] { store.configuration.presets }
    private var filtered: [DisplayPreset] {
        guard !search.isEmpty else { return presets }
        return presets.filter {
            [$0.name, $0.sourceNames, $0.detail].contains { $0.localizedCaseInsensitiveContains(search) }
        }
    }

    private func newPreset() {
        let input = store.configuration.localInput
        let preset = DisplayPreset(name: "", layout: .equal, main: input,
                                   secondary: input == .dp ? .thunderbolt : .dp)
        editing = PresetDraft(original: nil, value: preset)
    }

    var body: some View {
        VStack(spacing: 0) {
            overview.padding(.horizontal, 24).padding(.vertical, 16)
            if store.pendingSync && store.configured {
                HStack {
                    Text(store.esp32PresetSync.isEmpty ? "Waiting to sync presets to ESP32" : store.esp32PresetSync)
                        .font(.callout).lineLimit(3).help(store.esp32PresetSync)
                    Spacer()
                    #if !OPENDDPM_NO_ESP32_SETTINGS
                    Button("ESP32 settings") { store.selectedPage = "esp32" }
                    #else
                    Button("Retry sync") { store.synchronizeESP32Presets() }.disabled(store.esp32PresetSyncing)
                    #endif
                }.padding(.horizontal, 24).padding(.bottom, 12)
            }
            Divider()
            HStack(spacing: 12) {
                Text("Saved presets").font(.headline)
                Spacer()
                if presets.count > 6 || !search.isEmpty {
                    TextField("Find a preset or input", text: $search)
                        .textFieldStyle(.roundedBorder).frame(maxWidth: 180)
                        .onExitCommand { search = "" }
                }
                Button(action: newPreset) { Label("New preset", systemImage: "plus") }
                    .buttonStyle(.borderedProminent)
                    .disabled(store.busy).accessibilityIdentifier("new-preset")
                Menu {
                    Button("Import presets…") { store.importConfiguration() }
                    Button("Export presets…") { store.exportConfiguration() }
                } label: { Label("Preset actions", systemImage: "ellipsis.circle") }
                .labelStyle(.iconOnly).menuIndicator(.hidden).fixedSize()
                .disabled(store.busy).help("Import or export presets")
            }
            .padding(.horizontal, 24).padding(.vertical, 12)
            if filtered.isEmpty {
                VStack(spacing: 12) {
                    Text(presets.isEmpty ? "No presets yet" : "No matching presets").font(.headline)
                    if !search.isEmpty { Button("Clear search") { search = "" } }
                    else { Button("Create first preset", action: newPreset).disabled(store.busy) }
                }.frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                List {
                    ForEach(filtered) { preset in
                        PresetRow(preset: preset, store: store,
                                  edit: { editing = PresetDraft(original: preset, value: preset) },
                                  shortcut: { shortcutPreset = preset }, delete: { deleting = preset })
                            .moveDisabled(store.busy || !search.isEmpty)
                            .listRowSeparator(.hidden)
                    }
                    .onMove { offsets, destination in
                        guard search.isEmpty else { return }
                        var ids = presets.map(\.id)
                        ids.move(fromOffsets: offsets, toOffset: destination)
                        store.reorderPresets(ids)
                    }
                }
                .listStyle(.inset).scrollContentBackground(.hidden)
                .padding(.horizontal, 8)
                if search.isEmpty {
                    Text("Drag to reorder. The first four appear in the menu bar.")
                        .font(.caption).foregroundStyle(.secondary)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .padding(.horizontal, 24).padding(.vertical, 8)
                }
            }
        }
        .alert("Delete preset?", isPresented: Binding(get: { deleting != nil }, set: { if !$0 { deleting = nil } }),
               presenting: deleting) { preset in
            Button("Delete", role: .destructive) { store.deletePreset(preset) }
            Button("Cancel", role: .cancel) {}
        } message: { preset in
            Text("“\(preset.name)” and its hotkey will be removed. Shortcuts using this preset will stop working." +
                 (store.activeESP32Monitor != nil ? " This also removes it from ESP32." : ""))
        }
        .sheet(item: $shortcutPreset) { ShortcutSetupView(preset: $0) }
        .sheet(item: $editing) { draft in
            PresetEditor(preset: draft.value, isNew: draft.original == nil, configuration: store.configuration) {
                try store.savePreset($0, original: draft.original)
                search = ""
                editing = nil
            } cancel: { editing = nil }
        }
    }

    @ViewBuilder private var overview: some View {
        if !store.configured {
            HStack {
                Text("Confirm this Mac’s input before switching presets.")
                Spacer()
                Button("Set up monitor") { store.selectedPage = "setup" }
            }
        } else {
            HStack(spacing: 24) {
                if let status = store.status, let layout = status.layout, layout == .full || status.secondary != nil {
                    let current = DisplayPreset(name: "", layout: layout, main: status.main, secondary: status.secondary ?? status.main)
                    MonitorPreview(preset: current).frame(width: 196)
                    VStack(alignment: .leading, spacing: 6) {
                        Text(store.transition.quietObservation ? "Last known layout" : "Last verified layout")
                            .foregroundStyle(.secondary)
                        Text(store.matchingPreset?.name ?? layout.title).font(.title.weight(.semibold)).lineLimit(1)
                        Text(current.sourceNames).lineLimit(2)
                    }
                } else {
                    Text(store.checkingInitialRoute ? "Connecting to monitor…" :
                         store.busy ? "Checking layout…" : "Layout unverified").font(.title3.weight(.medium))
                }
                Spacer(minLength: 0)
                if let previous = store.previousPreset {
                    VStack(alignment: .trailing, spacing: 6) {
                        Button { store.apply(previous) } label: {
                            Label(store.transition.previousPresetID == previous.id ? "Previous" : "Switch to",
                                  systemImage: "arrow.uturn.backward")
                        }
                        .disabled(store.busy || store.pendingSync)
                        .accessibilityLabel("Switch to \(previous.name)")
                        Text(previous.name).font(.callout).foregroundStyle(.secondary)
                            .lineLimit(1).frame(maxWidth: 120, alignment: .trailing).help(previous.name)
                    }
                }
            }.frame(height: 104)
        }
    }
}

private struct PresetRow: View {
    let preset: DisplayPreset
    @ObservedObject var store: AppStore
    let edit: () -> Void
    let shortcut: () -> Void
    let delete: () -> Void

    @ViewBuilder private var actions: some View {
        Button("Edit preset…", action: edit)
        Button("Set up Apple Shortcut…", action: shortcut)
        Divider()
        Button("Delete preset…", role: .destructive, action: delete)
    }

    var body: some View {
        let blocked = store.configured && preset.blocksSwitch(in: store.configuration)
        let selected = store.applyingID == preset.id
        let matched = store.matchingPreset?.id == preset.id
        HStack(spacing: 12) {
            LayoutPreview(preset: preset, miniature: true, showLabels: false)
                .frame(width: 72, height: 32)
            VStack(alignment: .leading, spacing: 4) {
                Text(preset.name).font(.headline).lineLimit(1).help(preset.name)
                Text(preset.detail).font(.callout).foregroundStyle(.secondary).lineLimit(1)
            }
            Spacer(minLength: 0)
            if blocked {
                Button { store.selectedPage = "setup" } label: { Label("Blocked", systemImage: "lock") }
                    .buttonStyle(.borderless)
                    .help("This preset hides this Mac. Review Keep this Mac visible in Monitor & inputs.")
            } else {
                if store.configured && !preset.includes(store.configuration.localInput) {
                    Image(systemName: "eye.slash").foregroundStyle(warningColor)
                        .accessibilityLabel("Hides this Mac").help("Hides this Mac")
                }
                if let key = preset.shortcut, store.hotkeyIssues[preset.id] == nil, store.configured {
                    Text(key.display).foregroundStyle(.secondary).lineLimit(1).frame(maxWidth: 68, alignment: .trailing)
                }
                Button { store.apply(preset) } label: {
                    Text(selected ? "Applying…" : matched ? "Reapply" : "Apply").frame(minWidth: 64)
                }
                .buttonStyle(.bordered)
                .disabled(!store.configured || store.pendingSync || selected)
                .accessibilityLabel("Apply \(preset.name)")
            }
            Menu { actions } label: { Label("Options for \(preset.name)", systemImage: "ellipsis") }
                .labelStyle(.iconOnly).menuIndicator(.hidden).fixedSize().disabled(store.busy)
        }
        .padding(.horizontal, 12).padding(.vertical, 10)
        .background(matched || selected ? accent.opacity(0.10) : Color(nsColor: .controlBackgroundColor),
                    in: RoundedRectangle(cornerRadius: 10))
        .accessibilityElement(children: .contain)
        .contextMenu { if !store.busy { actions } }
    }
}

struct PresetEditor: View {
    @ViewState var preset: DisplayPreset
    let isNew: Bool
    let configuration: AppConfiguration
    var save: (DisplayPreset) throws -> Void
    var cancel: () -> Void
    @ViewState private var error: String?
    @FocusState private var editingName: Bool

    private var conflict: Bool { preset.layout != .full && preset.main == preset.secondary }
    private var name: String { preset.name.trimmingCharacters(in: .whitespacesAndNewlines) }
    private func title(_ layout: SplitLayout) -> String {
        switch layout {
        case .full: return "Full"
        case .pipSmall: return "Small PIP"
        case .pipLarge: return "Large PIP"
        default: return layout.title
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text(isNew ? "New preset" : "Edit preset").font(.title2.weight(.semibold))
            MonitorPreview(preset: preset).frame(width: 280).frame(maxWidth: .infinity)
            LabeledContent("Name") {
                TextField("Preset name", text: $preset.name)
                    .textFieldStyle(.roundedBorder).focused($editingName)
                    .accessibilityIdentifier("preset-name")
            }
            HStack(spacing: 8) {
                ForEach(SplitLayout.allCases) { layout in
                    let selected = preset.layout == layout
                    Button {
                        preset.layout = layout
                    } label: {
                        VStack(spacing: 6) {
                            LayoutPreview(preset: DisplayPreset(name: "", layout: layout, main: preset.main, secondary: preset.secondary),
                                          miniature: true, showLabels: false)
                                .frame(width: 44, height: 20)
                            Text(title(layout)).font(.caption).lineLimit(1)
                        }
                        .frame(maxWidth: .infinity).padding(.vertical, 10)
                        .background(selected ? accent.opacity(0.10) : .clear, in: RoundedRectangle(cornerRadius: 8))
                        .overlay(RoundedRectangle(cornerRadius: 8).strokeBorder(selected ? accent : .secondary.opacity(0.24), lineWidth: selected ? 2 : 1))
                        .contentShape(Rectangle())
                    }
                    .buttonStyle(.plain)
                    .accessibilityLabel(layout.title)
                    .accessibilityAddTraits(selected ? .isSelected : [])
                }
            }
            HStack(spacing: 12) {
                Picker(preset.layout == .full || preset.layout.isPIP ? "Main input" : "Left input", selection: $preset.main) {
                    ForEach(VideoInput.allCases) { Text($0.title).tag($0) }
                }
                if preset.layout != .full {
                    IconButton(icon: "arrow.left.arrow.right", help: "Swap inputs") {
                        let main = preset.main
                        preset.main = preset.secondary
                        preset.secondary = main
                    }
                    Picker(preset.layout.isPIP ? "Inset input" : "Right input", selection: $preset.secondary) {
                        ForEach(VideoInput.allCases) { Text($0.title).tag($0) }
                    }
                }
            }
            if conflict {
                StatusBanner(message: "Choose two different inputs for this layout.")
            } else if let error {
                StatusBanner(message: error, isError: true)
            } else if configuration.inputConfirmed && !preset.includes(configuration.localInput) {
                StatusBanner(message: configuration.keepLocalVisible
                             ? "You can save this preset. Keep this Mac visible blocks it because it excludes \(configuration.localInput.title)."
                             : "Applying this preset will hide this Mac.")
            }
            Divider()
            HStack {
                Spacer()
                Button("Cancel", action: cancel).keyboardShortcut(.cancelAction)
                Button("Save preset") {
                    var value = preset
                    value.name = name
                    do { try save(value) }
                    catch { self.error = error.localizedDescription }
                }
                .keyboardShortcut(.defaultAction)
                .disabled(name.isEmpty || conflict)
                .accessibilityIdentifier("save-preset")
            }
        }
        .padding(24).frame(width: 560)
        .onAppear { editingName = true }
        .onChange(of: preset) { _ in error = nil }
    }
}
