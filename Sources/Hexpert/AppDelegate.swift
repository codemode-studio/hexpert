import AppKit
import Carbon.HIToolbox
import HexpertCore
import SwiftUI

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private let coordinator = Coordinator()
    private var panel: OverlayPanel?
    private var settingsWindow: NSWindow?
    private var setupWindow: NSWindow?
    private var statusItem: NSStatusItem?
    private var overlayHotKey: HotKey?
    private var suggestHotKey: HotKey?
    private var speechHotKeys: [HotKey] = []
    private var modifierMonitors: [Any] = []
    private var speechKeys: [TalkKey] = []
    private var runTask: Task<Void, Never>?
    private var updateTask: Task<Void, Never>?
    private var updater: UpdateController?

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.mainMenu = mainMenu()
        let panel = OverlayPanel(coordinator: coordinator, openSettings: { [weak self] in self?.showSettings() }) {
            [coordinator] position in coordinator.update { $0.position = position }
        }
        self.panel = panel
        coordinator.showOverlay = { [weak panel] in panel?.orderFrontRegardless() }
        NSWorkspace.shared.notificationCenter.addObserver(
            self, selector: #selector(willSleep), name: NSWorkspace.willSleepNotification, object: nil)
        if coordinator.config.setupComplete {
            panel.orderFrontRegardless()
        } else {
            showSetup()
        }
        coordinator.configDidChange = { [weak self, weak panel] config in
            panel?.apply(config)
            self?.settingsWindow?.sharingType = config.hideFromSharing ? .none : .readOnly
            self?.setupWindow?.sharingType = config.hideFromSharing ? .none : .readOnly
            self?.registerSpeechKeys()
            self?.registerSuggestionKey()
        }

        let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        item.button?.setAccessibilityLabel("Hexpert")
        let menu = NSMenu()
        menu.delegate = self
        item.menu = menu
        statusItem = item
        showListening()

        overlayHotKey = HotKey(keyCode: kVK_ANSI_O, modifiers: controlKey | optionKey) { [weak self] in self?.toggleOverlay() }
        registerSuggestionKey()
        registerSpeechKeys()
        runTask = Task { await coordinator.run() }
        updateTask = Task { await checkForUpdatesDaily() }
    }

    /// Checks once a day, quietly, so a new version shows up without asking. A build without a Developer ID
    /// signature can't install updates, and an update window mid-call would get in the way, so those skip it.
    private func checkForUpdatesDaily() async {
        let signed = (try? CodeSignatureVerifier.signingInfo(for: Bundle.main.bundleURL).teamIdentifier) != nil
        guard signed else { return }
        try? await Task.sleep(for: .seconds(30))
        while !Task.isCancelled {
            if updater == nil, setupWindow == nil, coordinator.meeting == nil { startUpdateCheck(quietly: true) }
            try? await Task.sleep(for: .seconds(24 * 60 * 60))
        }
    }

    @objc private func checkForUpdates() {
        if let updater { return updater.bringToFront() }
        startUpdateCheck(quietly: false)
    }

    private func startUpdateCheck(quietly: Bool) {
        let controller = UpdateController(
            openURL: { NSWorkspace.shared.open($0) },
            onFinish: { [weak self] in self?.updater = nil }
        )
        updater = controller
        controller.checkForUpdates(quietly: quietly)
    }

    private func showListening() {
        let listening = withObservationTracking {
            if case .listening = coordinator.speech { return true }
            return coordinator.meeting != nil
        } onChange: { [weak self] in
            Task { @MainActor in self?.showListening() }
        }
        statusItem?.button?.image = listening ? StatusIcon.listening : StatusIcon.idle
    }

    @objc private func willSleep() {
        coordinator.interrupt()
        coordinator.stopRecording(reason: "Recording stopped when the Mac went to sleep.")
    }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        guard coordinator.recordingPhase != .idle else { return .terminateNow }
        Task {
            await coordinator.finishRecordingBeforeQuit()
            sender.reply(toApplicationShouldTerminate: true)
        }
        return .terminateLater
    }

    func applicationWillTerminate(_ notification: Notification) {
        runTask?.cancel()
        updateTask?.cancel()
        coordinator.shutdown()
    }

    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        let visible = panel?.isVisible ?? false
        let toggle = menu.addItem(withTitle: visible ? "Hide Overlay" : "Show Overlay", action: #selector(toggleOverlay), keyEquivalent: "o")
        toggle.keyEquivalentModifierMask = [.control, .option]
        for action in SpeechAction.allCases {
            let key = coordinator.config[keyPath: action.shortcut]
            let listening = coordinator.speech == .listening(action)
            let item = menu.addItem(
                withTitle: listening ? action.stopTitle : action.title,
                action: coordinator.speech == .idle || listening ? #selector(toggleSpeech) : nil,
                keyEquivalent: key.key == "Space" ? " " : key.key.count == 1 ? key.key.lowercased() : "")
            item.representedObject = action
            item.keyEquivalentModifierMask = NSEvent.ModifierFlags(key.modifiers.map(\.flags))
        }
        if let request = coordinator.assistantRequest {
            let stop = menu.addItem(withTitle: "Stop Request", action: #selector(stopRequest(_:)), keyEquivalent: "")
            stop.representedObject = request.id
        }
        if coordinator.config.meetingsEnabled, coordinator.config.setupComplete {
            menu.addItem(.separator())
            if coordinator.meeting == nil || coordinator.recordingPhase != .idle {
                menu.addItem(withTitle: coordinator.recordingPhase.action, action: coordinator.canToggleRecording ? #selector(toggleRecording) : nil, keyEquivalent: "")
            }
            if coordinator.meeting != nil, coordinator.recordingPhase != .finishing {
                let suggest = menu.addItem(withTitle: "Suggest Now", action: #selector(suggestNow), keyEquivalent: " ")
                suggest.keyEquivalentModifierMask = [.control, .option]
            }
        }
        menu.addItem(.separator())
        menu.addItem(withTitle: "Settings…", action: #selector(showSettings), keyEquivalent: ",")
        menu.addItem(withTitle: "Check for Updates…", action: #selector(checkForUpdates), keyEquivalent: "")
        menu.addItem(.separator())
        menu.addItem(withTitle: "Quit Hexpert", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        for item in menu.items where item.action != #selector(NSApplication.terminate(_:)) { item.target = self }
    }

    @objc private func toggleOverlay() {
        guard let panel else { return }
        if panel.isVisible {
            coordinator.dismissHighlight()
            panel.orderOut(nil)
        } else {
            panel.orderFrontRegardless()
        }
    }

    @objc private func suggestNow() {
        coordinator.ask(.suggest)
    }

    @objc private func stopRequest(_ item: NSMenuItem) {
        if let id = item.representedObject as? UUID { coordinator.stopAssistantRequest(id) }
    }

    @objc private func toggleRecording() {
        coordinator.toggleRecording()
    }

    private func registerSuggestionKey() {
        guard coordinator.config.meetingsEnabled else {
            suggestHotKey = nil
            return
        }
        if suggestHotKey == nil {
            suggestHotKey = HotKey(keyCode: kVK_Space, modifiers: controlKey | optionKey) { [coordinator] in coordinator.ask(.suggest) }
        }
    }

    private func registerSpeechKeys() {
        let keys = SpeechAction.allCases.map { coordinator.config[keyPath: $0.shortcut] }
        guard keys != speechKeys else { return }
        speechKeys = keys
        speechHotKeys.removeAll()
        modifierMonitors.forEach(NSEvent.removeMonitor)
        modifierMonitors.removeAll()
        for (action, key) in zip(SpeechAction.allCases, keys) {
            let press = { [coordinator] in
                if coordinator.config.talkMode == .toggle { coordinator.toggleSpeech(action) } else { coordinator.startSpeech(action) }
            }
            let release = { [coordinator] in
                if coordinator.config.talkMode == .hold { coordinator.finishSpeech(action) }
            }
            if let code = key.keyCode {
                speechHotKeys.append(HotKey(
                    keyCode: code, modifiers: key.modifiers.reduce(0) { $0 | $1.carbon }, action: press, released: release))
            } else {
                var chord = ModifierChord(key.modifiers)
                let handle = { (event: NSEvent) in
                    guard !HotKey.suspended else { return }
                    switch chord.update(TalkKey.Modifier.held(in: event)) {
                    case .pressed: press()
                    case .released: release()
                    case nil: break
                    }
                }
                let local = NSEvent.addLocalMonitorForEvents(matching: .flagsChanged) { event in
                    handle(event)
                    return event
                }
                let global = NSEvent.addGlobalMonitorForEvents(matching: .flagsChanged, handler: handle)
                modifierMonitors += [local, global].compactMap { $0 }
            }
        }
    }

    @objc private func toggleSpeech(_ item: NSMenuItem) {
        if let action = item.representedObject as? SpeechAction { coordinator.toggleSpeech(action) }
    }

    @objc private func showSettings() {
        let window = settingsWindow ?? makeSettingsWindow()
        settingsWindow = window
        NSApp.activate()
        window.makeKeyAndOrderFront(nil)
    }

    private func showSetup() {
        let window = NSWindow()
        window.sharingType = coordinator.config.hideFromSharing ? .none : .readOnly
        window.contentViewController = NSHostingController(rootView: SetupView(coordinator: coordinator) { [weak self] in self?.finishSetup() })
        window.styleMask = [.titled, .closable, .fullSizeContentView]
        window.titlebarAppearsTransparent = true
        window.title = "Set Up Hexpert"
        window.titleVisibility = .hidden
        window.setContentSize(NSSize(width: 560, height: 450))
        window.isReleasedWhenClosed = false
        window.center()
        setupWindow = window
        NSApp.activate()
        window.makeKeyAndOrderFront(nil)
    }

    private func finishSetup() {
        coordinator.update { $0.setupComplete = true }
        setupWindow?.close()
        setupWindow = nil
        panel?.orderFrontRegardless()
    }

    private func makeSettingsWindow() -> NSWindow {
        let window = NSWindow()
        window.sharingType = coordinator.config.hideFromSharing ? .none : .readOnly
        let host = NSHostingController(rootView: SettingsView(coordinator: coordinator) { [weak window] in window?.title = $0 })
        host.sceneBridgingOptions = [.toolbars]
        window.contentViewController = host
        window.styleMask = [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView]
        window.toolbarStyle = .unified
        window.setContentSize(NSSize(width: 820, height: 600))
        window.contentMinSize = NSSize(width: 680, height: 420)
        window.isReleasedWhenClosed = false
        window.center()
        return window
    }

    /// Menu bar apps have no menu bar, but its key equivalents still route ⌘C, ⌘V and ⌘W while Settings is open.
    private func mainMenu() -> NSMenu {
        let main = NSMenu()
        let app = NSMenu()
        app.addItem(withTitle: "Settings…", action: #selector(showSettings), keyEquivalent: ",").target = self
        app.addItem(withTitle: "Check for Updates…", action: #selector(checkForUpdates), keyEquivalent: "").target = self
        app.addItem(withTitle: "Close Window", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w")
        app.addItem(withTitle: "Quit Hexpert", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        main.addItem(withTitle: "Hexpert", action: nil, keyEquivalent: "").submenu = app
        let edit = NSMenu(title: "Edit")
        edit.addItem(withTitle: "Undo", action: Selector(("undo:")), keyEquivalent: "z")
        edit.addItem(withTitle: "Redo", action: Selector(("redo:")), keyEquivalent: "Z")
        edit.addItem(.separator())
        edit.addItem(withTitle: "Cut", action: #selector(NSText.cut(_:)), keyEquivalent: "x")
        edit.addItem(withTitle: "Copy", action: #selector(NSText.copy(_:)), keyEquivalent: "c")
        edit.addItem(withTitle: "Paste", action: #selector(NSText.paste(_:)), keyEquivalent: "v")
        edit.addItem(withTitle: "Select All", action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")
        main.addItem(withTitle: "Edit", action: nil, keyEquivalent: "").submenu = edit
        return main
    }
}

extension TalkKey.Modifier {
    static func held(in event: NSEvent) -> [Self] {
        allCases.filter { event.modifierFlags.contains($0.flags) }
    }

    var carbon: Int {
        switch self {
        case .control: controlKey
        case .option: optionKey
        case .shift: shiftKey
        case .command: cmdKey
        }
    }

    var flags: NSEvent.ModifierFlags {
        switch self {
        case .control: .control
        case .option: .option
        case .shift: .shift
        case .command: .command
        }
    }
}
