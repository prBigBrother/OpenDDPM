import AppKit
import SwiftUI

@MainActor
final class ApplicationDelegate: NSObject, NSApplicationDelegate, NSWindowDelegate {
    let store = AppStore()
    var statusItem: NSStatusItem!
    var window: NSWindow?
    var quickPopover: NSPopover?
    var controlServer: LocalControlServer?

    func applicationDidFinishLaunching(_ notification: Notification) {
        applyStoredAppearance()
        NSApp.setActivationPolicy(.accessory)
        let server = LocalControlServer(store: store)
        do { try server.start(); controlServer = server }
        catch { fputs("\(error.localizedDescription)\n", stderr); NSApp.terminate(nil); return }
        let mainMenu = NSMenu()
        let appEntry = NSMenuItem(title: "OpenDDPM", action: nil, keyEquivalent: "")
        let appMenu = NSMenu(title: "OpenDDPM")
        let configure = NSMenuItem(title: "Configure OpenDDPM…", action: #selector(showWindow), keyEquivalent: ",")
        configure.target = self; appMenu.addItem(configure)
        let presetsMenu = NSMenuItem(title: "Show presets menu", action: #selector(showPresetsMenu), keyEquivalent: "p")
        presetsMenu.target = self; appMenu.addItem(presetsMenu)
        appMenu.addItem(.separator())
        let quitItem = NSMenuItem(title: "Quit OpenDDPM", action: #selector(quit), keyEquivalent: "q")
        quitItem.target = self; appMenu.addItem(quitItem)
        appEntry.submenu = appMenu; mainMenu.addItem(appEntry)
        let fileEntry = NSMenuItem(title: "File", action: nil, keyEquivalent: "")
        let fileMenu = NSMenu(title: "File")
        fileMenu.addItem(NSMenuItem(title: "Close Window", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w"))
        fileEntry.submenu = fileMenu; mainMenu.addItem(fileEntry)
        let editEntry = NSMenuItem(title: "Edit", action: nil, keyEquivalent: "")
        let editMenu = NSMenu(title: "Edit")
        editMenu.addItem(withTitle: "Undo", action: Selector(("undo:")), keyEquivalent: "z")
        editMenu.addItem(withTitle: "Redo", action: Selector(("redo:")), keyEquivalent: "Z")
        editMenu.addItem(.separator())
        editMenu.addItem(withTitle: "Cut", action: #selector(NSText.cut(_:)), keyEquivalent: "x")
        editMenu.addItem(withTitle: "Copy", action: #selector(NSText.copy(_:)), keyEquivalent: "c")
        editMenu.addItem(withTitle: "Paste", action: #selector(NSText.paste(_:)), keyEquivalent: "v")
        editMenu.addItem(withTitle: "Select All", action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")
        editEntry.submenu = editMenu
        mainMenu.addItem(editEntry)
        NSApp.mainMenu = mainMenu
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        statusItem.button?.image = NSImage(systemSymbolName: "rectangle.split.2x1", accessibilityDescription: "OpenDDPM")
        statusItem.button?.image?.isTemplate = true
        statusItem.button?.toolTip = "OpenDDPM · Monitor presets"
        store.openWindow = { [weak self] in self?.showWindow() }
        store.quitApplication = { [weak self] in self?.quit() }
        statusItem.button?.target = self
        statusItem.button?.action = #selector(statusClicked)
        statusItem.button?.sendAction(on: [.leftMouseUp, .rightMouseUp])
        if CommandLine.arguments.contains("--show-menu") {
            DispatchQueue.main.asyncAfter(deadline: .now() + 1) { [weak self] in self?.showPresetsMenu() }
        }
        if !store.configured || CommandLine.arguments.contains("--show-window") { showWindow() }
        store.refresh(quietly: store.configured)
    }
    @objc func statusClicked() {
        if quickPopover?.isShown == true { quickPopover?.performClose(nil); return }
        guard let button = statusItem.button else { return }
        if quickPopover == nil {
            let popover = NSPopover()
            popover.behavior = .transient
            let host = NSHostingController(rootView: QuickMonitorView(store: store, controls: store.monitorControls,
                resize: { [weak self] expanded in self?.resizeQuickPopover(expanded: expanded) }))
            // Size before attachment. Otherwise SwiftUI can grow a zero-sized
            // popover around its initial origin and push its top above the bar.
            host.sizingOptions = []
            popover.contentViewController = host
            quickPopover = popover
        }
        if let popover = quickPopover, popover.contentViewController is NSHostingController<QuickMonitorView> {
            resizeQuickPopover(expanded: false)
            popover.show(relativeTo: button.bounds, of: button, preferredEdge: .minY)
        }
        // A popover must not select its first preset just because it opened.
        quickPopover?.contentViewController?.view.window?.makeFirstResponder(nil)
        DispatchQueue.main.async { [weak self] in
            self?.quickPopover?.contentViewController?.view.window?.makeFirstResponder(nil)
        }
    }

    private func resizeQuickPopover(expanded: Bool) {
        guard let button = statusItem.button, let popover = quickPopover,
              let host = popover.contentViewController as? NSHostingController<QuickMonitorView> else { return }
        let availableHeight = max(1, (button.window?.screen?.visibleFrame.height ?? 800) - 16)
        let height = QuickMonitorView.height(count: store.configuration.presets.count, expanded: expanded, configured: store.configured)
        let size = NSSize(width: QuickMonitorView.width, height: min(height, availableHeight))
        host.preferredContentSize = size
        if !popover.isShown { host.view.setFrameSize(size) }
        popover.contentSize = size
    }

    func application(_ application: NSApplication, open urls: [URL]) {
        for url in urls where url.scheme == "openddpm" {
            if url.host == "previous" { store.previous() }
            else if url.host == "apply", let id = URLComponents(url: url, resolvingAgainstBaseURL: false)?.queryItems?.first(where: { $0.name == "id" })?.value,
                    let preset = store.configuration.presets.first(where: { $0.id.uuidString.lowercased() == id.lowercased() }) { store.apply(preset) }
        }
    }
    @objc func showPresetsMenu() { statusClicked() }

    @objc func showWindow() {
        quickPopover?.performClose(nil)
        applyStoredAppearance()
        if window == nil {
            let created = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 980, height: 740), styleMask: [.titled, .closable, .miniaturizable, .resizable], backing: .buffered, defer: false)
            created.title = "OpenDDPM"
            created.toolbarStyle = .unified
            created.minSize = NSSize(width: 800, height: 560)
            created.contentView = NSHostingView(rootView: ConfigurationView(store: store))
            created.isReleasedWhenClosed = false
            created.delegate = self
            created.center()
            window = created
        }
        NSApp.setActivationPolicy(.regular)
        NSApp.activate(ignoringOtherApps: true)
        let opening = window?.isVisible == false
        window?.makeKeyAndOrderFront(nil)
        // Opening settings should not put keyboard focus on the first sidebar button.
        if opening { window?.makeFirstResponder(nil) }
    }
    private func applyStoredAppearance() {
        let rawValue = UserDefaults.standard.string(forKey: "OpenDDPM.appearance") ?? AppAppearance.system.rawValue
        NSApp.appearance = AppAppearance(rawValue: rawValue)?.nsAppearance
    }
    func windowWillClose(_ notification: Notification) {
        guard let closingWindow = notification.object as? NSWindow, closingWindow === window else { return }
        NSApp.setActivationPolicy(.accessory)
    }
    @objc func quit() {
        guard !store.busy else { NSSound.beep(); return }
        NSApp.terminate(nil)
    }
    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool { showWindow(); return true }
}

@main
struct OpenDDPMApplication {
    @MainActor static func main() {
        if ControlCLI.runIfRequested() { return }
        let launchOptions: Set<String> = ["--show-menu", "--show-window", "--diagnose"]
        if let unknown = CommandLine.arguments.dropFirst().first(where: { $0.hasPrefix("--") && !launchOptions.contains($0) }) {
            fputs("Unknown option: \(unknown)\n", stderr)
            exit(2)
        }
        if CommandLine.arguments.contains("--diagnose") {
            let helper = Bundle.main.bundleURL.appendingPathComponent("Contents/Helpers/openddpm-ddc")
            do {
                let output = try HelperRunner(executable: helper).run(["list"])
                let monitors = try ConnectedMonitor.decode(output)
                print("Bundled helper OK. Found \(monitors.count) monitor(s).")
                for monitor in monitors { print("\(monitor.name): \(monitor.serial)") }
                exit(0)
            } catch { fputs("\(error.localizedDescription)\n", stderr); exit(1) }
        }
        let application = NSApplication.shared
        let delegate = ApplicationDelegate()
        application.delegate = delegate
        application.run()
    }
}
