import AppKit
import Carbon.HIToolbox
import HexpertCore
import SwiftUI

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private let coordinator = Coordinator()
    private var overlay: OverlayController?
    private var settingsWindow: NSWindow?
    private var setupWindow: NSWindow?
    private var statusItem: NSStatusItem?
    private struct ShortcutState: Equatable {
        let talk: TalkKey
        let dictation: TalkKey
        let overlay: TalkKey
        let suggest: TalkKey
        let record: TalkKey
        let annotation: TalkKey?
        let meetingsEnabled: Bool
    }

    private var hotKeys: [HotKey] = []
    private var modifierMonitors: [Any] = []
    private var shortcutState: ShortcutState?
    private var runTask: Task<Void, Never>?
    private var updateTask: Task<Void, Never>?
    private var updater: UpdateController?

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.mainMenu = mainMenu()
        let overlay = OverlayController(coordinator: coordinator, openSettings: { [weak self] in self?.showSettings() }) {
            [coordinator] position in coordinator.update { $0.position = position }
        }
        self.overlay = overlay
        coordinator.showOverlay = { [weak overlay] in overlay?.show() }
        NSWorkspace.shared.notificationCenter.addObserver(
            self, selector: #selector(willSleep), name: NSWorkspace.willSleepNotification, object: nil)
        if coordinator.config.setupComplete {
            overlay.show()
        } else {
            showSetup()
        }
        coordinator.configDidChange = { [weak self, weak overlay] config in
            overlay?.apply(config)
            self?.settingsWindow?.sharingType = config.hideFromSharing ? .none : .readOnly
            self?.setupWindow?.sharingType = config.hideFromSharing ? .none : .readOnly
            self?.registerShortcuts()
        }

        let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        item.button?.setAccessibilityLabel("Hexpert")
        let menu = NSMenu()
        menu.delegate = self
        item.menu = menu
        statusItem = item
        showListening()

        registerShortcuts()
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
            if updater == nil, setupWindow == nil, coordinator.meeting == nil, !coordinator.annotator.isActive { startUpdateCheck(quietly: true) }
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
            return coordinator.meeting != nil || coordinator.annotator.isRecording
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
        guard coordinator.recordingPhase != .idle || coordinator.isStartingCapture || coordinator.annotator.isActive else { return .terminateNow }
        Task {
            await coordinator.finishRecordingBeforeQuit()
            let timeout = Task {
                try await Task.sleep(for: .seconds(2))
                sender.reply(toApplicationShouldTerminate: true)
            }
            await coordinator.closeCaptures()
            timeout.cancel()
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
        let visible = overlay?.isVisible ?? false
        let toggle = menu.addItem(withTitle: visible ? "Hide Overlay" : "Show Overlay", action: #selector(toggleOverlay), keyEquivalent: "")
        applyShortcut(coordinator.config.overlayKey, to: toggle)
        for action in SpeechAction.allCases {
            let key = coordinator.config[keyPath: action.shortcut]
            let listening = coordinator.isListening(action)
            let item = menu.addItem(
                withTitle: action == .assistant && coordinator.onStandby ? "Resume Listening" : listening ? action.stopTitle : action.title,
                action: (coordinator.speech == .idle && !coordinator.assistantListening && !coordinator.annotator.isActive) || listening ? #selector(toggleSpeech) : nil,
                keyEquivalent: "")
            item.representedObject = action
            applyShortcut(key, to: item)
        }
        if coordinator.onStandby {
            menu.addItem(withTitle: SpeechAction.assistant.stopTitle, action: #selector(stopListening), keyEquivalent: "")
        }
        if let requestID = coordinator.stoppableRequestID {
            let stop = menu.addItem(withTitle: "Stop Request", action: #selector(stopRequest(_:)), keyEquivalent: "")
            stop.representedObject = requestID
        }
        for monitor in coordinator.monitor.active {
            let title = coordinator.config.display(monitor.title)
            menu.addItem(withTitle: "Stop Monitoring “\(title)”", action: #selector(stopMonitoring(_:)), keyEquivalent: "").representedObject = monitor.id
        }
        if coordinator.config.annotations, coordinator.config.setupComplete {
            menu.addItem(.separator())
            let notes = menu.addItem(
                withTitle: coordinator.annotator.isRecording ? "Stop Annotation" : "Start Annotation",
                action: coordinator.canToggleAnnotation ? #selector(toggleAnnotation) : nil, keyEquivalent: "")
            applyShortcut(coordinator.config.annotationKey, to: notes)
        }
        if coordinator.config.meetingsEnabled, coordinator.config.setupComplete {
            menu.addItem(.separator())
            if coordinator.meeting == nil || coordinator.recordingPhase != .idle {
                let record = menu.addItem(withTitle: coordinator.recordingPhase.action, action: coordinator.canToggleRecording ? #selector(toggleRecording) : nil, keyEquivalent: "")
                applyShortcut(coordinator.config.recordKey, to: record)
            }
            if coordinator.meeting != nil, coordinator.recordingPhase != .finishing {
                let suggest = menu.addItem(withTitle: "Suggest Now", action: #selector(suggestNow), keyEquivalent: "")
                applyShortcut(coordinator.config.suggestKey, to: suggest)
            }
        }
        menu.addItem(.separator())
        let privacy = menu.addItem(withTitle: "Private Mode", action: #selector(togglePrivateMode), keyEquivalent: "")
        privacy.state = coordinator.config.privateMode ? .on : .off
        menu.addItem(withTitle: "Settings…", action: #selector(showSettings), keyEquivalent: ",")
        menu.addItem(withTitle: "Check for Updates…", action: #selector(checkForUpdates), keyEquivalent: "")
        menu.addItem(.separator())
        menu.addItem(withTitle: "Quit Hexpert", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        for item in menu.items where item.action != #selector(NSApplication.terminate(_:)) { item.target = self }
    }

    private func applyShortcut(_ key: TalkKey, to item: NSMenuItem) {
        if key.keyCode == nil {
            guard let last = key.modifiers.last else { return }
            item.keyEquivalent = last.symbol
            item.keyEquivalentModifierMask = NSEvent.ModifierFlags(key.modifiers.dropLast().map(\.flags))
            return
        }
        guard let equivalent = Self.menuKeyEquivalent(for: key.key) else { return }
        item.keyEquivalent = equivalent
        item.keyEquivalentModifierMask = NSEvent.ModifierFlags(key.modifiers.map(\.flags))
    }

    private static func menuKeyEquivalent(for key: String) -> String? {
        switch key {
        case "Space": return " "
        case "Tab": return "\t"
        case "Return": return "\r"
        case "Delete": return "\u{08}"
        case "Forward Delete": return String(UnicodeScalar(NSDeleteFunctionKey)!)
        case "Up": return String(UnicodeScalar(NSUpArrowFunctionKey)!)
        case "Down": return String(UnicodeScalar(NSDownArrowFunctionKey)!)
        case "Left": return String(UnicodeScalar(NSLeftArrowFunctionKey)!)
        case "Right": return String(UnicodeScalar(NSRightArrowFunctionKey)!)
        case "Home": return String(UnicodeScalar(NSHomeFunctionKey)!)
        case "End": return String(UnicodeScalar(NSEndFunctionKey)!)
        case "Page Up": return String(UnicodeScalar(NSPageUpFunctionKey)!)
        case "Page Down": return String(UnicodeScalar(NSPageDownFunctionKey)!)
        default:
            if key.first == "F", let n = Int(key.dropFirst()), (1...20).contains(n),
                let scalar = UnicodeScalar(NSF1FunctionKey + n - 1)
            {
                return String(scalar)
            }
            return key.count == 1 ? key.lowercased() : nil
        }
    }

    @objc private func togglePrivateMode() {
        coordinator.update { $0.privateMode.toggle() }
    }

    @objc private func toggleOverlay() {
        guard let overlay else { return }
        if overlay.isVisible {
            coordinator.dismissHighlight()
            overlay.hide()
        } else {
            overlay.show()
        }
    }

    @objc private func suggestNow() {
        coordinator.ask(.suggest)
    }

    @objc private func stopRequest(_ item: NSMenuItem) {
        guard let id = item.representedObject as? UUID else { return }
        coordinator.stopAssistantRequest(id)
        coordinator.clearReplies()
    }

    @objc private func stopMonitoring(_ item: NSMenuItem) {
        if let id = item.representedObject as? Monitor.ID { coordinator.monitor.stop(id) }
    }

    @objc private func toggleRecording() {
        coordinator.toggleRecording()
    }

    @objc private func toggleAnnotation() { coordinator.toggleAnnotation() }

    private func registerShortcuts() {
        let config = coordinator.config
        let state = ShortcutState(
            talk: config.talkKey, dictation: config.dictationKey, overlay: config.overlayKey,
            suggest: config.suggestKey, record: config.recordKey,
            annotation: config.annotations ? config.annotationKey : nil, meetingsEnabled: config.meetingsEnabled)
        guard state != shortcutState else { return }
        shortcutState = state
        hotKeys.removeAll()
        modifierMonitors.forEach(NSEvent.removeMonitor)
        modifierMonitors.removeAll()

        register(state.overlay, mode: { .toggle }, press: { [weak self] in self?.toggleOverlay() }, release: {}, cancel: {}, toggle: { [weak self] in self?.toggleOverlay() })
        if state.meetingsEnabled {
            register(state.suggest, mode: { .toggle }, press: { [coordinator] in coordinator.ask(.suggest) }, release: {}, cancel: {}, toggle: { [coordinator] in coordinator.ask(.suggest) })
            let recordToggle = { [coordinator] in if coordinator.canToggleRecording { coordinator.toggleRecording() } }
            register(state.record, mode: { .toggle }, press: recordToggle, release: {}, cancel: {}, toggle: recordToggle)
        }
        if let key = state.annotation {
            let toggle = { [coordinator] in coordinator.toggleAnnotation() }
            register(key, mode: { .toggle }, press: toggle, release: {}, cancel: {}, toggle: toggle)
        }
        for action in SpeechAction.allCases {
            let key = config[keyPath: action.shortcut]
            register(
                key,
                mode: { [coordinator] in coordinator.config.talkMode },
                press: { [coordinator] in
                    if action == .assistant && coordinator.assistantListening {
                        coordinator.toggleSpeech(action)
                    } else if coordinator.config.talkMode == .toggle {
                        coordinator.toggleSpeech(action)
                    } else {
                        coordinator.startSpeech(action)
                    }
                },
                release: { [coordinator] in
                    if coordinator.config.talkMode == .hold { coordinator.finishSpeech(action) }
                },
                cancel: { [coordinator] in
                    if coordinator.speech == .listening(action) { coordinator.cancelSpeech() }
                    else if action == .assistant { coordinator.endListening() }
                },
                toggle: { [coordinator] in coordinator.toggleSpeech(action) }
            )
        }
    }

    private func register(
        _ key: TalkKey,
        mode: @escaping () -> TalkMode,
        press: @escaping () -> Void,
        release: @escaping () -> Void,
        cancel: @escaping () -> Void,
        toggle: @escaping () -> Void
    ) {
        if let code = key.keyCode {
            hotKeys.append(HotKey(
                keyCode: code, modifiers: key.modifiers.reduce(0) { $0 | $1.carbon }, action: press, released: release))
            return
        }
        var chord = ModifierChord(key.modifiers)
        var seenGeneration = HotKey.suspendGeneration
        let handle = { (event: NSEvent) in
            if HotKey.suspended || seenGeneration != HotKey.suspendGeneration {
                seenGeneration = HotKey.suspendGeneration
                chord.reset()
                if HotKey.suspended { return }
            }
            let currentMode = mode()
            let change: ModifierChord.Change? =
                switch event.type {
                case .flagsChanged: chord.update(TalkKey.Modifier.held(in: event), mode: currentMode)
                case .keyDown: chord.keyPressed(mode: currentMode)
                default: nil
                }
            switch change {
            case .pressed: press()
            case .released: release()
            case .cancelled: cancel()
            case .toggled: toggle()
            case nil: break
            }
        }
        let mask: NSEvent.EventTypeMask = [.flagsChanged, .keyDown]
        let local = NSEvent.addLocalMonitorForEvents(matching: mask) { event in
            handle(event)
            return event
        }
        let global = NSEvent.addGlobalMonitorForEvents(matching: mask, handler: handle)
        modifierMonitors += [local, global].compactMap { $0 }
    }

    @objc private func toggleSpeech(_ item: NSMenuItem) {
        if let action = item.representedObject as? SpeechAction { coordinator.toggleSpeech(action) }
    }

    @objc private func stopListening() { coordinator.endListening() }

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
        window.styleMask = [.titled, .closable, .resizable]
        window.title = "Set Up Hexpert"
        window.titleVisibility = .hidden
        window.setContentSize(NSSize(width: 620, height: 660))
        window.contentMinSize = NSSize(width: 540, height: 520)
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
        overlay?.show()
    }

    private func makeSettingsWindow() -> NSWindow {
        let window = NSWindow()
        window.sharingType = coordinator.config.hideFromSharing ? .none : .readOnly
        let host = NSHostingController(rootView: SettingsView(
            coordinator: coordinator, checkForUpdates: { [weak self] in self?.checkForUpdates() }, showTitle: { [weak window] in window?.title = $0 }))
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
