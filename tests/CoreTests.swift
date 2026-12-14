import Foundation

@main
struct CoreTests {
    static var count = 0
    static func check(_ condition: @autoclosure () -> Bool, _ message: String) {
        count += 1
        if !condition() { fputs("FAIL: \(message)\n", stderr); exit(1) }
    }
    static func expectError(_ message: String, _ block: () throws -> Void) {
        do { try block(); check(false, message) } catch { check(true, message) }
    }
    static func main() throws {
        var localSettings = AppConfiguration()
        localSettings.monitorSerial = "PRIVATE"
        localSettings.esp32Monitor = ESP32MonitorConfiguration()
        localSettings.esp32PresetRevision = 5
        localSettings.esp32PresetPending = true
        localSettings.wakeup = WakeConfiguration(inputs: ["dp": "AA:BB"])
        localSettings.presets[0].shortcut = PresetShortcut(keyCode: 18, modifiers: PresetShortcut.option, keyLabel: "1")
        let exported = localSettings.presetExport
        try exported.validate()
        check(exported.presets == localSettings.presets, "Exports preserve IDs, order and local shortcuts")
        check(exported.wakeup == nil && exported.monitorSerial.isEmpty && exported.esp32Monitor == nil &&
              exported.esp32PresetRevision == nil && exported.esp32PresetPending == nil, "Exports omit device and sync data")
        let original = exported.presets[0]
        var edited = original
        edited.name = "Renamed"
        var updated = try exported.replacingPreset(edited, original: original)
        check(updated.presets.first == edited, "Edit keeps position and hotkey")
        expectError("A stale edit cannot overwrite a remote update") {
            _ = try updated.replacingPreset(edited, original: original)
        }
        updated.presets.removeFirst()
        expectError("A stale edit cannot recreate a deleted preset") {
            _ = try updated.replacingPreset(edited, original: original)
        }
        let appended = try updated.replacingPreset(edited, original: nil)
        check(appended.presets.last == edited, "A new draft can be appended")
        let fixtures = """
        [
        {"serial":"DEMO01","name":"DELL U4025QW","model":"DELL U4025QW"},
        {"name":"No identifier"}
        ]
        """
        let discovered = try ConnectedMonitor.decode(fixtures)
        check(discovered.count == 1 && discovered[0].serial == "DEMO01", "Discovery filters virtual and unidentifiable displays")
        let empty = try ConnectedMonitor.decode("[]")
        check(empty.isEmpty, "Empty discovery")
        expectError("Malformed discovery fails") { _ = try ConnectedMonitor.decode("Failed.") }
        let invalid = DisplayPreset(name: "Bad", layout: .equal, main: .dp, secondary: .dp)
        expectError("Duplicate split sources rejected") { try invalid.validate() }
        expectError("Empty names rejected") { try DisplayPreset(name: "  ", layout: .full, main: .dp, secondary: .hdmi).validate() }
        for local in VideoInput.allCases {
            for main in VideoInput.allCases {
                for secondary in VideoInput.allCases where secondary != main {
                    for layout in SplitLayout.allCases {
                        let preset = DisplayPreset(name: "Test", layout: layout, main: main, secondary: secondary)
                        if !preset.includes(local) {
                            expectError("Visibility guard works for \(local)") { _ = try TransitionPlanner.plan(preset, current: MonitorStatus(mode: 0x24, main: local, secondary: main, localInput: local), local: local, keepVisible: true) }
                            let plan = try TransitionPlanner.plan(preset, current: MonitorStatus(mode: 0x24, main: local, secondary: main, localInput: local), local: local, keepVisible: false)
                            check(plan.last?.register == 0x60 && plan.last?.value == main.code, "Local input is removed only on the final write")
                        } else {
                            // Model Dell source swapping and assert the local input stays present.
                            for startingMain in VideoInput.allCases {
                                for startingSub in VideoInput.allCases where startingSub != startingMain {
                              for startingLayout in SplitLayout.allCases where startingMain == local || (startingLayout != .full && startingSub == local) {
                                var actualMain = startingMain
                                var actualSub = startingSub
                                var actualMode = startingLayout.code
                                let plan = try TransitionPlanner.plan(preset, current: MonitorStatus(mode: actualMode, main: startingMain, secondary: startingLayout == .full ? nil : startingSub, localInput: local), local: local, keepVisible: true)
                                for action in plan {
                                    if action.register == 0xe9 { actualMode = action.value }
                                    if action.register == 0x60, let input = VideoInput(code: action.value) {
                                        if input == actualSub { let previous = actualMain; actualMain = input; actualSub = previous }
                                        else { actualMain = input }
                                    }
                                    if action.register == 0xe8, let input = VideoInput(code: action.value), input != actualMain { actualSub = input }
                                    check(actualMain == local || (actualMode != 0 && actualSub == local), "Planner preserves local visibility during every write")
                                }
                                check(actualMode == layout.code && actualMain == main && (actualMode == 0 || actualSub == secondary), "Planner reaches requested sources")
                            }
                              }
                            }
                        }
                    }
                }
            }
        }
        let equal = DisplayPreset(name: "Equal", layout: .equal, main: .dp, secondary: .thunderbolt)
        let matching = MonitorStatus(mode: 0x24, main: .dp, secondary: .thunderbolt, localInput: .dp)
        let unchanged = try TransitionPlanner.plan(equal, current: matching, local: .dp, keepVisible: true)
        check(unchanged.isEmpty, "Matching preset requires zero writes")
        var changedLayout = equal; changedLayout.layout = .largeLeft
        let layoutOnly = try TransitionPlanner.plan(changedLayout, current: matching, local: .dp, keepVisible: true)
        check(layoutOnly.map(\.register) == [0xe9], "Layout-only change writes only the layout register")
        var changedSecondary = equal; changedSecondary.secondary = .hdmi
        let secondaryOnly = try TransitionPlanner.plan(changedSecondary, current: matching, local: .dp, keepVisible: true)
        check(secondaryOnly.map(\.register) == [0xe8], "Secondary-only change writes only the secondary register")
        var changedMain = equal; changedMain.main = .hdmi
        let mainOnly = try TransitionPlanner.plan(changedMain, current: matching, local: .thunderbolt, keepVisible: true)
        check(mainOnly.map(\.register) == [0x60], "Main-only change writes only the main register")
        let swapped = DisplayPreset(name: "Swap", layout: .equal, main: .thunderbolt, secondary: .dp)
        let swapOnly = try TransitionPlanner.plan(swapped, current: matching, local: .dp, keepVisible: true)
        check(swapOnly.map(\.register) == [0x60], "Automatic region swap needs only one main-source write")
        let full = DisplayPreset(name: "Full", layout: .full, main: .dp, secondary: .thunderbolt)
        let fullOnly = try TransitionPlanner.plan(full, current: matching, local: .dp, keepVisible: true)
        check(fullOnly.map(\.register) == [0xe9], "Going full-screen on existing main writes only the layout register")
        var configuration = AppConfiguration()
        let path = FileManager.default.temporaryDirectory.appendingPathComponent("openddpm-tests-\(UUID()).json")
        defer { try? FileManager.default.removeItem(at: path) }
        configuration.localInput = .thunderbolt
        try ConfigurationFile.save(configuration, to: path)
        let loaded = try ConfigurationFile.load(path)
        check(loaded.localInput == .thunderbolt && loaded.presets == configuration.presets, "Configuration persists across Macs without a hardcoded DP input")
        configuration.presets.append(configuration.presets[0])
        expectError("Duplicate preset identifiers rejected") { try configuration.validate() }
        configuration.schemaVersion = 10
        expectError("Unknown config schema rejected") { try configuration.validate() }
        var named = configuration.presets[0]
        named.name = String(repeating: "é", count: 128)
        try named.validateForEditing()
        for text in [named.name + "a", "Invalid\nname"] {
            named.name = text
            do { try named.validateForEditing(); fatalError("Invalid edited preset name accepted") } catch {}
        }
        var atLimit = loaded
        atLimit.presets = (0..<100).map { index in var row = configuration.presets[0]; row.id = UUID(); row.name = String(index); row.shortcut = nil; return row }
        try atLimit.validate()
        var extra = atLimit.presets[0]; extra.id = UUID(); atLimit.presets.append(extra)
        do { try atLimit.validate(); fatalError("101st preset accepted") } catch {}
        check(VideoInput(code: 0x19) == .thunderbolt && VideoInput(code: 0x0f) == .dp, "Input register mappings")
        check(SplitLayout.largeLeft.code == 0x2a && SplitLayout.equal.code == 0x24, "U4025QW layout register mappings")
        check(!RegisterValue.isValid(65535, register: 0xe8), "Transient invalid secondary input must be retried")
        check(!RegisterValue.isValid(0, register: 0xe8), "Incomplete secondary-input replies must be retried")
        check(!RegisterValue.isValid(5, register: 0xe9), "Unexpected mode replies must be retried")
        check(RegisterValue.isValid(0x0f19, register: 0x60), "Main source masks the local connection byte")
        check(RegisterValue.isValid(0x0f, register: 0xe8), "Valid secondary input accepted")
        let shortcut = PresetShortcut(keyCode: 18, modifiers: PresetShortcut.control | PresetShortcut.option, keyLabel: "1")
        try shortcut.validate()
        check(shortcut.display == "⌃⌥1", "Hotkey presentation uses the correct macOS modifier glyphs")
        expectError("Unmodified hotkeys rejected") { try PresetShortcut(keyCode: 18, modifiers: 0, keyLabel: "1").validate() }
        expectError("Escape cannot be bound") { try PresetShortcut(keyCode: 53, modifiers: PresetShortcut.command, keyLabel: "Escape").validate() }
        expectError("Application quit shortcut cannot be rebound") { try PresetShortcut(keyCode: 12, modifiers: PresetShortcut.command, keyLabel: "Q").validate() }
        var bindings = AppConfiguration()
        bindings.presets[0].shortcut = shortcut
        bindings.presets[1].shortcut = shortcut
        expectError("Duplicate hotkeys rejected") { try bindings.validate() }
        bindings.presets[1].shortcut = nil
        try ConfigurationFile.save(bindings, to: path)
        let restoredBindings = try ConfigurationFile.load(path)
        check(restoredBindings.presets[0].shortcut == shortcut, "Bindings persist with presets")
        var oldRemoteConfiguration = try JSONSerialization.jsonObject(with: JSONEncoder().encode(bindings)) as! [String: Any]
        oldRemoteConfiguration["remoteShortcut"] = try JSONSerialization.jsonObject(with: JSONEncoder().encode(shortcut))
        try JSONSerialization.data(withJSONObject: oldRemoteConfiguration).write(to: path)
        var withoutRemote = try ConfigurationFile.load(path)
        check(withoutRemote.presets == bindings.presets && withoutRemote.localInput == bindings.localInput,
              "Retired remote shortcut is ignored without losing presets or input configuration")
        withoutRemote.presets[1].shortcut = PresetShortcut(keyCode: 49, modifiers: PresetShortcut.control | PresetShortcut.option, keyLabel: "Space")
        try withoutRemote.validate()
        try ConfigurationFile.save(withoutRemote, to: path)
        let migrated = try JSONSerialization.jsonObject(with: Data(contentsOf: path)) as! [String: Any]
        check(migrated["remoteShortcut"] == nil, "Saving drops the retired remote setting")
        let migratedConfiguration = try ConfigurationFile.load(path)
        check(migratedConfiguration.presets[1].shortcut == withoutRemote.presets[1].shortcut,
              "Former remote launcher combination is available to preset hotkeys")
        let legacyData = try JSONSerialization.jsonObject(with: JSONEncoder().encode(AppConfiguration())) as! [String: Any]
        var legacy = legacyData
        legacy["presets"] = (legacy["presets"] as! [[String: Any]]).map { row in var result = row; result.removeValue(forKey: "shortcut"); return result }
        try JSONSerialization.data(withJSONObject: legacy).write(to: path)
        let upgraded = try ConfigurationFile.load(path)
        check(upgraded.presets.allSatisfy { $0.shortcut == nil }, "Version 0.1 configuration upgrades without losing presets")
        print("PASS: \(count) core assertions")
    }
}
