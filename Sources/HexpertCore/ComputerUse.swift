import Carbon.HIToolbox
import Foundation
import OSLog

package struct ComputerWindow: Codable, Equatable, Sendable {
    package let id: UInt32
    package let pid: Int32
    package let bundleID: String
    package let app: String
    package let title: String
    package let isElectron: Bool
    package let isTerminal: Bool

    package init(
        id: UInt32, pid: Int32, bundleID: String, app: String, title: String, isElectron: Bool = false, isTerminal: Bool = false
    ) {
        self.id = id
        self.pid = pid
        self.bundleID = bundleID
        self.app = app
        self.title = title
        self.isElectron = isElectron
        self.isTerminal = isTerminal
    }

    /// Return may send what is written here, as in Slack, WhatsApp or a chat on a website, and Shift+Return starts a new line.
    /// Documents and sheets on the web have no message to send, and there Return means something else.
    package var sendsOnReturn: Bool {
        guard !isTerminal, isElectron || Self.browsersAndChats.contains(bundleID) else { return false }
        // Only the end of a title names the site. Before it, "Notion" can be a channel, a person's group or a workspace.
        var parts = title.split(separator: /\s+[-–—|]\s+/).map(String.init)
        if parts.count > 1, parts.last?.contains(app) == true { parts.removeLast() }
        return app != "Notion" && !(parts.count > 1 && Self.documentSites.contains(parts[parts.count - 1]))
    }

    private static let documentSites: Set<String> = ["Google Docs", "Google Sheets", "Google Slides", "Notion", "Excel", "Word"]

    /// The ones that aren't built on Chromium.
    private static let browsersAndChats: Set<String> = [
        "com.apple.Safari", "org.mozilla.firefox", "app.zen-browser.zen", "com.apple.MobileSMS", "net.whatsapp.WhatsApp", "ru.keepcoder.Telegram",
        "org.telegram.desktop", "com.facebook.archon",
    ]

    /// A terminal renames its window after the running command and folder, so its title says nothing about which window it is.
    package static func == (left: ComputerWindow, right: ComputerWindow) -> Bool {
        left.isSameWindow(as: right)
            && (left.title == right.title || left.isTerminal || lasting(left.title) == lasting(right.title))
    }

    /// A title without the marks for unsaved text and unread counts that web apps add and remove as you type, such as
    /// "* Threads - 1 new item - Slack". Other numbers stay, since they tell documents apart.
    private static func lasting(_ title: String) -> String {
        title.replacing(/(?i)\s*[-–—|·]?\s*\d+\+?\s+(?:new|unread)\s+(?:items?|messages?|notifications?)/, with: "")
            .replacing(/^(?:[\s*•●!]|\(\d+\+?\))+/, with: "")
            .trimmingCharacters(in: .whitespaces)
    }

    package func retitled(_ title: String) -> ComputerWindow {
        ComputerWindow(id: id, pid: pid, bundleID: bundleID, app: app, title: title, isElectron: isElectron, isTerminal: isTerminal)
    }

    func isSameWindow(as other: ComputerWindow) -> Bool {
        id == other.id && pid == other.pid && bundleID == other.bundleID
    }

    /// This window with its latest title, or nil once another window of its app is in front.
    package func current(in windows: [ComputerWindow]) -> ComputerWindow? {
        windows.first { $0.pid == pid }.flatMap { $0.isSameWindow(as: self) ? $0 : nil }
    }

    var target: [String: JSONValue] { ["pid": .number(Double(pid)), "window_id": .number(Double(id))] }

    package var displayName: String {
        let name = shortTitle
        return name == app ? app : "“\(name)” (\(app))"
    }

    package var shortTitle: String {
        let name = title.split(whereSeparator: \.isWhitespace).joined(separator: " ")
        return name.isEmpty ? app : "\(name.prefix(90))\(name.count > 90 ? "…" : "")"
    }

    var summary: JSONValue {
        ["window_id": .number(Double(id)), "app": .string(app), "title": .string(String(title.prefix(160)))]
    }

    /// Reorders each app's windows so its focused/main on-screen window comes first while preserving front-to-back z-order.
    package static func prioritize(_ windows: [ComputerWindow], preferredIDsByPID: [Int32: [UInt32]]) -> [ComputerWindow] {
        guard !preferredIDsByPID.isEmpty, windows.count > 1 else { return windows }
        var result = windows
        var slotsByPID: [Int32: [Int]] = [:]
        for (index, window) in windows.enumerated() where preferredIDsByPID[window.pid] != nil {
            slotsByPID[window.pid, default: []].append(index)
        }
        for (pid, slots) in slotsByPID where slots.count > 1 {
            guard let preferred = preferredIDsByPID[pid], !preferred.isEmpty else { continue }
            var rankByID: [UInt32: Int] = [:]
            for (rank, id) in preferred.enumerated() where rankByID[id] == nil {
                rankByID[id] = rank
            }
            let ordered = slots.map { windows[$0] }.enumerated().sorted { lhs, rhs in
                let leftRank = rankByID[lhs.element.id] ?? Int.max
                let rightRank = rankByID[rhs.element.id] ?? Int.max
                if leftRank != rightRank { return leftRank < rightRank }
                return lhs.offset < rhs.offset
            }.map(\.element)
            for (slot, window) in zip(slots, ordered) {
                result[slot] = window
            }
        }
        return result
    }
}

/// Only an active user request can access the windows and single-use controls discovered during that request.
@MainActor package final class ComputerUse {
    private let store: ConfigStore
    private let settings: ComputerUseSettings
    private let provider: AgentSpec?
    private let localPlan: DesktopPlan?
    private let limitedProviders: Set<String>
    private let windows: (_ screenshot: Bool) async throws -> [ComputerWindow]
    private let approve: (ApprovalRequest) async throws -> Bool
    private let openApp: ((String) async throws -> String?)?
    package var openWebsite: ((Website) async throws -> Website.Destination)?
    package var raiseWindow: ((ComputerWindow) async throws -> Void)?
    private var pendingFocus: Task<Void, Error>?
    package var highlight: ((ComputerWindow, CGRect) throws -> Void)?
    package var prepareInput: InputDelivery.Prepare = InputDelivery.windowScoped
    package var finishInput: () -> Void = {}
    package var emptyEditor: (ComputerWindow, CGRect) async -> Bool = { _, _ in false }
    package var canDrive: (ComputerWindow) async throws -> Bool = { _ in true }
    /// macOS turns this on while a password field has the keyboard, even in apps that don't describe their fields.
    package var typingSecret: () -> Bool = { IsSecureEventInputEnabled() }
    package var canCapture: (ComputerWindow) async throws -> Bool = { _ in true }
    package var onTrackWindow: (ComputerWindow?) -> WindowChanges? = { _ in nil }
    package var captureFrame: ((ComputerWindow) async -> Data?)?
    package var beginStroke: ((ComputerWindow, CGSize, CGPoint) throws -> PointerContact)?
    package var hasDialog: (ComputerWindow) async -> Bool = { _ in false }
    private var contact: PointerContact?
    package private(set) var outputBytes = 0
    private let driver: any WindowDriver
    private var listener: LocalListener?
    private let token = UUID().uuidString
    private var turn: UUID?
    private var turnPrivateMode = false
    private var requestID: String?
    private var desktopRequest: DecisionResult.DesktopRequest?
    private enum Activity { case inspection, interaction, textEntry }
    private var activity: Activity?
    private var destinationMismatch = false
    private var approvedApps: Set<String> = []
    package var terminals = TerminalAccess()
    /// Text typed into a terminal in this turn and not run yet.
    private var typedCommand: (text: String, approved: Bool)?
    private var focused: Task<ComputerWindow?, Never>?
    private var activeTool: ComputerMCP.Tool?
    package private(set) var needsRecovery = false

    package enum Issue: String {
        case noAction = "No desktop action recorded"
        case noDraft = "No draft text entered"
        case wrongDestination = "Destination didn’t match"
        case unverified = "Desktop action unconfirmed"
    }

    package func issue(usedTools: Bool) -> Issue? {
        if destinationMismatch { return .wrongDestination }
        if needsRecovery { return .unverified }
        guard let expected = desktopRequest?.expected, settings.allowInteraction else { return nil }
        switch activity {
        case nil: return usedTools ? nil : .noAction
        case .inspection: return .noAction
        case .interaction: return expected == .draft ? .noDraft : nil
        case .textEntry: return nil
        }
    }

    private func recordInteraction() {
        if activity != .textEntry { activity = .interaction }
    }
    private var reader: ComputerWindow?
    /// The window the assistant read or used last in this turn.
    package var currentWindow: ComputerWindow? { reader }
    private var driverAutonomous = false
    private var listed: [ComputerWindow] = []
    private var snapshot: WindowSnapshot?
    private var typedText: WindowSnapshot.TypedText?
    /// The window whose last input was a click at a point, which is where typing then goes.
    private var pointed: ComputerWindow?
    private var lastCaptureID: [UInt32: String] = [:]
    private var captureSizes: [UInt32: CGSize] = [:]

    private static let autonomousInputs = [
        "click", "type_text", "set_value", "scroll", "press_key", "drag", "bring_to_front",
        "hover", "invoke_menu", "set_window_frame",
    ]

    package convenience init(
        config: OverlayConfig, limitedProviders: Set<String>, executable: URL, localPlan: DesktopPlan? = nil,
        windows: @escaping (Bool) async throws -> [ComputerWindow],
        openApp: ((String) async throws -> String?)? = nil,
        approve: @escaping (ApprovalRequest) async throws -> Bool
    ) throws {
        try self.init(
            store: .standard, config: config, limitedProviders: limitedProviders, driver: CuaDriver(executable: executable),
            localPlan: localPlan, windows: windows, openApp: openApp, approve: approve)
    }

    init(
        store: ConfigStore, config: OverlayConfig, limitedProviders: Set<String> = [], driver: any WindowDriver,
        localPlan: DesktopPlan? = nil, windows: @escaping (Bool) async throws -> [ComputerWindow],
        openApp: ((String) async throws -> String?)? = nil,
        approve: @escaping (ApprovalRequest) async throws -> Bool
    ) throws {
        let provider = config.assistantAgent(skipping: limitedProviders)
        if let localPlan {
            guard config.localRouting, config.computerUse.autonomy == .autonomous, config.computerUse.allowInteraction,
                config.computerUse.allows(localPlan.app), localPlan.destination.map(config.computerUse.allows) ?? true
            else { throw ToolError("Local desktop actions are unavailable.") }
        } else if provider == nil { throw ToolError("Choose a provider to use Computer Use.") }
        self.localPlan = localPlan
        self.store = store
        self.provider = provider
        self.limitedProviders = limitedProviders
        settings = config.computerUse
        self.driver = driver
        self.windows = windows
        self.openApp = openApp
        self.approve = approve
        if localPlan != nil { return }
        let path = FileManager.default.temporaryDirectory.appending(path: "hc-\(UUID().uuidString.prefix(12)).sock").path
        listener = try LocalListener(path: path) { [weak self, token] line in
            let request = try JSONDecoder().decode(ComputerMCP.Request.self, from: line)
            guard let self, request.token == token else { throw ToolError("This Computer Use session has ended.") }
            do {
                return try await self.call(request.tool, arguments: request.arguments)
            } catch {
                Logger(subsystem: "dev.donnes.hexpert", category: "computer")
                    .error("Tool \(request.tool.rawValue, privacy: .public) failed: \(error.localizedDescription, privacy: .private)")
                throw error
            }
        }
    }

    package func runLocalPlan(engine: DecisionEngine) async throws -> String {
        guard let localPlan else { throw ToolError("No local desktop action is available.") }
        try Task.checkCancellation()
        beginTurn()
        let workflow = LocalWorkflow(engine: engine, settings: settings)
        defer {
            workflow.end()
            endTurn()
        }
        _ = try await call(.batch, arguments: ["app": .string(localPlan.app), "steps": .array(localPlan.steps)], workflow: workflow)
        guard workflow.finished else { throw LocalWorkflow.unverified }
        return localPlan.summary
    }

    package var environment: [String: String] {
        guard let listener else { return [:] }
        return [ComputerMCP.socketKey: listener.path, ComputerMCP.tokenKey: token]
    }

    package func beginTurn(
        requestID: String? = nil, focused: Task<ComputerWindow?, Never>? = nil, privateMode: Bool = false,
        desktopRequest: DecisionResult.DesktopRequest? = nil
    ) {
        endTurn()
        turn = UUID()
        turnPrivateMode = privateMode
        self.requestID = requestID
        self.desktopRequest = desktopRequest
        self.focused = focused
    }

    package func initialWindow(in candidates: [ComputerWindow], front: ComputerWindow?) async throws -> ComputerWindow? {
        guard let turn, !turnPrivateMode, isAutonomous else { return nil }
        guard let request = desktopRequest, let name = request.contextWindow else { return front }
        guard let window = LocalComputerAction.matchingWindow(name, in: candidates, settings: settings) else {
            focused = nil
            return nil
        }
        if request.focusWindow, front != window {
            defer { if self.turn == turn { finishInput() } }
            if raiseWindow == nil { try await startReader(window, turn: turn) }
            try await activate(window, turn: turn, named: name)
        }
        guard self.turn == turn else { throw CancellationError() }
        focused = Task { window }
        return window
    }

    package func endTurn() {
        turn = nil
        pointed = nil
        needsRecovery = false
        contact?.release()
        contact = nil
        turnPrivateMode = false
        requestID = nil
        desktopRequest = nil
        destinationMismatch = false
        approvedApps = []
        typedCommand = nil
        activity = nil
        focused?.cancel()
        focused = nil
        if activeTool != nil || pendingFocus != nil { finishInput() }
        pendingFocus?.cancel()
        pendingFocus = nil
        activeTool = nil
        listed = []
        snapshot = nil
        typedText = nil
        lastCaptureID = [:]
        _ = onTrackWindow(nil)
        stopDriver()
    }

    package var onNavigated: (ComputerWindow) -> Void = { _ in }

    private func track(_ window: ComputerWindow) -> WindowChanges? {
        turnPrivateMode ? nil : onTrackWindow(window)
    }

    private func stopDriver() {
        reader = nil
        driverAutonomous = false
        lastCaptureID = [:]
        captureSizes = [:]
        driver.stop()
    }

    package func stop() {
        endTurn()
        listener?.stop()
        listener = nil
    }

    @concurrent private func loadConfig() async throws -> OverlayConfig { try store.load() }

    @discardableResult private func check(_ id: UUID) async throws -> OverlayConfig {
        let config = try await loadConfig()
        try Task.checkCancellation()
        let active = localPlan == nil ? config.assistantAgent(skipping: limitedProviders)?.launch == provider?.launch : config.localRouting
        guard turn == id, config.setupComplete, active, config.computerUse == settings else {
            throw ToolError("The request ended or assistant settings changed.")
        }
        return config
    }

    private func allowedWindows(turn: UUID, screenshot: Bool = false) async throws -> (windows: [ComputerWindow], config: OverlayConfig) {
        let candidates = try await windows(screenshot)
        let config = try await check(turn)
        let allowed = candidates.filter { settings.allows($0.bundleID) }
        return (allowed, config)
    }

    @discardableResult private func validate(_ window: ComputerWindow, turn: UUID, screenshot: Bool = false) async throws -> OverlayConfig {
        var allowed = try await allowedWindows(turn: turn, screenshot: screenshot)
        if !allowed.windows.contains(window) {
            allowed = try await allowedWindows(turn: turn, screenshot: screenshot)
        }
        guard allowed.windows.contains(window) else {
            if let latest = allowed.windows.first(where: { $0.isSameWindow(as: window) }) { throw RenamedWindow(window: latest) }
            throw ToolError("The window changed. List the allowed windows again.")
        }
        return allowed.config
    }

    /// The same window under a new title, usually because the last input opened another page.
    private struct RenamedWindow: LocalizedError {
        let window: ComputerWindow
        var errorDescription: String? { "The window now shows \(window.displayName). Read it again, then continue." }
    }

    /// Reading follows a window whose title changed. Input stops until the assistant has seen the new title.
    private func target(_ id: JSONValue?, turn: UUID, screenshot: Bool, reading: Bool = false) async throws -> ComputerWindow {
        func current(_ window: ComputerWindow) async throws -> ComputerWindow {
            guard reading else {
                try await validate(window, turn: turn, screenshot: screenshot)
                return window
            }
            let allowed = try await allowedWindows(turn: turn, screenshot: screenshot).windows
            guard let latest = allowed.first(where: { $0.isSameWindow(as: window) }) else {
                throw ToolError("The window changed. List the allowed windows again.")
            }
            if latest != window {
                listed = allowed
                if await focused?.value == window { focused = Task { latest } }
            }
            return latest
        }
        if id == nil, let window = await focused?.value { return try await current(window) }
        guard case .number(let number) = id, let id = UInt32(exactly: number) else {
            throw ToolError(listed.isEmpty ? "No window is showing. \(Self.openWhatIsNeeded)" : "Choose an open window from computer_windows.")
        }
        if let original = listed.first(where: { $0.id == id }) { return try await current(original) }
        if let window = await focused?.value, window.id == id { return try await current(window) }
        if isAutonomous {
            let allowed = try await allowedWindows(turn: turn, screenshot: screenshot).windows
            if let matched = allowed.first(where: { $0.id == id }) {
                listed = allowed
                return matched
            }
        }
        throw ToolError("Choose an open window from computer_windows.")
    }

    private func matchWindow(for name: String, bundleID: String?, preferred: ComputerWindow?) -> ComputerWindow? {
        let candidates = listed.filter { window in
            if let bundleID { return window.bundleID == bundleID }
            return window.bundleID == name || window.app.caseInsensitiveCompare(name) == .orderedSame
        }
        guard let first = candidates.first, candidates.allSatisfy({ $0.bundleID == first.bundleID }) else { return nil }
        return candidates.first(where: { $0 == preferred }) ?? first
    }

    private func leaveWindow() {
        focused = nil
        snapshot = nil
        listed = []
        stopDriver()
        _ = onTrackWindow(nil)
    }

    private func navigate(_ arguments: JSONValue, turn: UUID) async throws -> Website.Destination {
        let website = try Website(arguments)
        guard let openWebsite, try await check(turn).macIntegrations[.finder] == true else {
            throw ToolError("Opening websites is unavailable. Check Finder in Mac Integrations.")
        }
        let request = ApprovalRequest(summary: "Open \(website.url.absoluteString) in \(website.browser ?? "your default browser")?", verb: "Open", requestID: requestID)
        guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
        guard try await check(turn).macIntegrations[.finder] == true else { throw ToolError("Finder integration is off.") }
        let destination = try await openWebsite(website)
        let window = destination.window
        try await validateInput(window, turn: turn)
        recordInteraction()
        focused = Task { window }
        listed = [window]
        return destination
    }

    private func launchWindow(_ name: String, turn: UUID) async throws -> ComputerWindow? {
        let preferred = await focused?.value
        try await check(turn)
        leaveWindow()
        guard let openApp else { throw ToolError("App launching isn't available here.") }
        let id = try await openApp(name)
        listed = try await allowedWindows(turn: turn).windows
        let target = matchWindow(for: name, bundleID: localPlan == nil ? id : name, preferred: preferred)
        if let target {
            recordInteraction()
            focused = Task { target }
        }
        return target
    }

    private var isAutonomous: Bool { settings.autonomy == .autonomous }

    /// Types where the assistant just clicked, for editors whose window doesn't describe them, such as Slack in Zen.
    /// Returns false when the window describes the field that has the keyboard, which can then be typed into by name.
    private func typeAtPointer(_ arguments: JSONValue, in window: ComputerWindow, turn: UUID) async throws -> Bool {
        guard isAutonomous, arguments["query"] == nil, arguments["element"] == nil, arguments["submit"] != true, localPlan == nil,
            pointed?.id == window.id, pointed?.pid == window.pid, let text = arguments["text"]?.stringValue, !text.isEmpty else { return false }
        if let (state, index) = try? await findEditableField(in: window, matching: nil), state.hasFocus(at: index) { return false }
        try await check(turn)
        guard !typingSecret() else { throw DesktopBlock.password }
        let config = try await validate(window, turn: turn)
        try await validateInput(window, turn: turn)
        try await startInputDriver(window, tool: "type_text", config: config, turn: turn)
        var input = window.target
        input["text"] = .string(text)
        input["literal"] = true
        input["post_action_wait"] = "none"
        _ = try await typeLines(input, in: window, turn: turn) { try await send("type_text", $0, to: window, turn: turn) }
        try await check(turn)
        activity = .textEntry
        return true
    }

    private func confirm(_ request: ApprovalRequest) async throws -> Bool {
        if isAutonomous { return true }
        return try await approve(request)
    }

    /// Autonomous mode still asks once per request before it changes System Settings, and before it uses a terminal as `TerminalAccess` says.
    private func confirmSensitive(
        _ tool: String, _ input: [String: JSONValue], on role: JSONValue? = nil, in window: ComputerWindow, turn: UUID
    ) async throws {
        guard isAutonomous, !["scroll", "hover", "set_window_frame"].contains(tool) else { return }
        if window.isTerminal { return try await confirmTerminal(tool, input, on: role, in: window, turn: turn) }
        guard window.isSystemSettings, !approvedApps.contains(window.bundleID) else { return }
        try await requireApproval("Let Hexpert change System Settings for this request?", turn: turn)
        approvedApps.insert(window.bundleID)
    }

    private func requireApproval(_ summary: String, turn: UUID) async throws {
        guard try await approve(ApprovalRequest(summary: summary, verb: "Allow", requestID: requestID)) else {
            throw ToolError("Action declined. Stop here.")
        }
        try await check(turn)
    }

    private func confirmTerminal(
        _ tool: String, _ input: [String: JSONValue], on role: JSONValue?, in window: ComputerWindow, turn: UUID
    ) async throws {
        if tool == "type_text", let text = input["text"]?.stringValue {
            // A program takes a short answer without Return, and a line break runs whatever is there.
            let answers = text.count <= 3 || text.contains(where: \.isNewline)
            let command = answers ? [try await pendingCommand(in: window, turn: turn), text].compactMap(\.self).joined(separator: "\n") : text
            let asks = !terminals.allows(command, in: window)
            if asks { try await requireApproval(terminals.question("Type “\(text)” in \(window.app)", running: command, in: window), turn: turn) }
            terminals.allow(command, in: window)
            typedCommand = ((typedCommand?.text ?? "") + text, asks)
            return
        }
        let keys = ((input["modifiers"]?.arrayValue ?? []) + [input["key"] ?? .null]).compactMap(\.stringValue)
        let selectsText = tool == "click" && input["modifier"] == nil && (input["button"] ?? "left") == "left" && role == "AXTextArea"
        if selectsText || keys == ["cmd", "n"] || keys == ["cmd", "t"] { return }
        let path = (input["path"]?.arrayValue ?? []).compactMap(\.stringValue)
        let action = switch tool {
        case "press_key": "Press \(keys.joined(separator: "+")) in \(window.app)"
        case "invoke_menu": "Choose \(path.joined(separator: " › ")) in \(window.app)"
        default: "Let Hexpert click or drag in \(window.app)"
        }
        if keys == ["cmd", "v"] || path.last?.localizedCaseInsensitiveContains("paste") == true {
            return try await requireApproval("\(action)? What is on the clipboard can run right away.", turn: turn)
        }
        let runsNothing = tool == "press_key" && (keys.count > 1 || ["escape", "esc", "tab", "delete", "up", "down", "left", "right"].contains(keys.first ?? ""))
        var command = ""
        if !runsNothing {
            defer { typedCommand = nil }
            guard let pending = try await pendingCommand(in: window, turn: turn) ?? typedCommand?.text else {
                return try await requireApproval("\(action)? Hexpert can’t read what this runs.", turn: turn)
            }
            command = pending
            if let typedCommand, typedCommand.approved, pending.contains(typedCommand.text) {
                command = pending.replacing(typedCommand.text, with: "")
                if TerminalRisk.line(in: command) == nil { return }
            }
        }
        if !terminals.allows(command, in: window) {
            try await requireApproval(terminals.question(action, running: command, in: window), turn: turn)
        }
        terminals.allow(command, in: window)
    }

    private func pendingCommand(in window: ComputerWindow, turn: UUID) async throws -> String? {
        let state = try await read(window, query: nil)
        try await check(turn)
        let sessions = state.sessions
        return sessions.isEmpty ? nil : sessions.map(TerminalRisk.pending).joined(separator: "\n")
    }

    private func startReader(_ window: ComputerWindow, turn: UUID) async throws {
        if isAutonomous, settings.allowInteraction {
            if reader == window, driver.isRunning, driverAutonomous { return }
            stopDriver()
            let config = try await validate(window, turn: turn)
            let showCursor = settings.showCursor && !config.hideFromSharing
            try await driver.start(window: window, inputs: Self.autonomousInputs, showCursor: showCursor)
            try await validate(window, turn: turn)
            reader = window
            driverAutonomous = true
            return
        }
        guard reader != window || !driver.isRunning || driverAutonomous else { return }
        stopDriver()
        try await driver.start(window: window, input: nil, showCursor: false)
        try await validate(window, turn: turn)
        reader = window
        driverAutonomous = false
    }

    private func startInputDriver(_ window: ComputerWindow, tool: String, breaksLines: Bool = false, config: OverlayConfig, turn: UUID) async throws {
        if isAutonomous {
            try await startReader(window, turn: turn)
            return
        }
        stopDriver()
        // Cua's cursor window uses NSWindowSharingReadOnly, even when its host hides from sharing.
        let showCursor = settings.showCursor && !config.hideFromSharing
        try await driver.start(window: window, inputs: breaksLines ? [tool, "press_key"] : [tool], showCursor: showCursor)
        try await validate(window, turn: turn)
    }

    private func call(_ tool: ComputerMCP.Tool, arguments: JSONValue, workflow: LocalWorkflow? = nil) async throws -> JSONValue {
        guard let turn, arguments["request"]?.stringValue == requestID, activeTool == nil, ComputerMCP.Tool.enabled(in: settings).contains(tool) else {
            throw ToolError("Computer Use needs an active assistant request and one action at a time.")
        }
        let result = try await perform(tool, arguments: arguments, workflow: workflow, turn: turn)
        if self.turn == turn, !ComputerMCP.Tool.inspection.contains(tool), result["status"] != "preparing" {
            needsRecovery = result["status"] == "needs_recovery"
        } else if self.turn == turn, tool == .read || tool == .screenshot {
            needsRecovery = false
        }
        return result
    }

    private func perform(
        _ tool: ComputerMCP.Tool, arguments: JSONValue, workflow: LocalWorkflow?, turn: UUID
    ) async throws -> JSONValue {
        activeTool = tool
        var keepReader = false
        defer {
            if self.turn == turn {
                if !keepReader { stopDriver() }
                if pendingFocus == nil { finishInput() }
                activeTool = nil
            }
        }
        try await waitForFocus(turn)
        guard self.turn == turn else { throw CancellationError() }
        if activity == nil { activity = .inspection }
        if !ComputerMCP.Tool.inspection.contains(tool) { needsRecovery = true }
        try await check(turn)
        switch tool {
        case .windows:
            return try await listWindows(turn: turn, keepReader: &keepReader)
        case .focus:
            return try await focus(arguments, turn: turn, keepReader: &keepReader)
        case .read, .screenshot:
            return try await inspect(tool, arguments: arguments, turn: turn, keepReader: &keepReader)
        case .zoom:
            return try await zoom(arguments, turn: turn, keepReader: &keepReader)
        case .highlight:
            return try await highlightControl(arguments, turn: turn, keepReader: &keepReader)
        case .click, .type, .scroll:
            return try await useControl(tool, arguments: arguments, turn: turn, keepReader: &keepReader)
        case .clickPoint:
            return try await clickPoint(arguments, turn: turn, keepReader: &keepReader)
        case .hover:
            return try await hover(arguments, turn: turn, keepReader: &keepReader)
        case .key:
            return try await pressKey(arguments, turn: turn, keepReader: &keepReader)
        case .drag:
            return try await dragPointer(arguments, turn: turn, keepReader: &keepReader)
        case .menu:
            return try await chooseMenu(arguments, turn: turn, keepReader: &keepReader)
        case .windowFrame:
            return try await setWindowFrame(arguments, turn: turn, keepReader: &keepReader)
        case .batch:
            return try await runBatch(arguments, workflow: workflow, turn: turn, keepReader: &keepReader)
        }
    }

    private static let openedPageHint =
        "Another page opened. Its title and fields can repeat the request without matching it. Compare the names, codes and dates in its results with what was asked. If any differ, the app chose something else: don't report these results, choose again."

    private static let openWhatIsNeeded =
        "Open the app or website it needs with computer_focus(app: \"<App>\") or computer_focus(url: \"https://…\"), which also brings back a hidden app, then continue."

    private func listWindows(turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        if let pending = focused { _ = await pending.value }
        listed = try await allowedWindows(turn: turn).windows
        if let reader { keepReader = listed.contains(reader) }
        if listed.isEmpty {
            return ["windows": [], "hint": .string("Every window is closed, hidden or off limits. That doesn't block the request: \(Self.openWhatIsNeeded)")]
        }
        return .array(listed.map(\.summary))
    }

    private func focus(_ arguments: JSONValue, turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        if arguments["url"] != nil { leaveWindow() }
        let query = arguments["query"]?.stringValue
        guard (query?.count ?? 0) <= 256 else { throw ToolError("Use a shorter search query.") }
        let preparing = arguments["prepare"] == true
        if preparing {
            guard isAutonomous, arguments["window_id"] != nil, arguments["app"] == nil, arguments["url"] == nil,
                !turnPrivateMode, try await !check(turn).privateMode
            else { throw ToolError("Use prepare only for an existing window in Autonomous mode outside Private Mode.") }
        }
        if arguments["url"] != nil {
            let window = try await navigate(arguments, turn: turn).window
            guard isAutonomous else { return ["focused": window.summary] }
            _ = track(window)
            try await startReader(window, turn: turn)
            let result = try await focusResult(window, query: query, turn: turn, visual: true)
            keepReader = true
            return result
        }
        if let appName = arguments["app"]?.stringValue, !appName.isEmpty, arguments["window_id"] == nil {
            let request = ApprovalRequest(summary: "Open or focus \(appName)?", verb: "Open", requestID: requestID)
            guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
            guard let matched = try await launchWindow(appName, turn: turn) else {
                return ["status": "needs_recovery", "windows": .array(listed.map(\.summary)),
                        "hint": "No matching window appeared. Inspect the listed windows before continuing."]
            }
            if isAutonomous {
                try await validateInput(matched, turn: turn)
                _ = track(matched)
                try await startReader(matched, turn: turn)
                let result = try await focusResult(matched, query: query, turn: turn, includeWindows: true)
                keepReader = true
                return result
            }
            return ["focused": .string(appName), "windows": .array(listed.map(\.summary))]
        }
        let window = try await target(arguments["window_id"], turn: turn, screenshot: false)
        let request = ApprovalRequest(summary: "Bring \(window.displayName) to the front?", verb: "Focus", requestID: requestID)
        guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
        let config = try await validate(window, turn: turn)
        snapshot = nil
        focused = nil
        try await startInputDriver(window, tool: "bring_to_front", config: config, turn: turn)
        if preparing {
            _ = track(window)
            try await validateCapture(window, turn: turn)
            let image = try await screenshot(of: window)
            let latest = try await validateCapture(window, turn: turn)
            guard !latest.privateMode, !turnPrivateMode else { throw CancellationError() }
            keepReader = true
            try await activate(window, turn: turn, preparing: true)
            outputBytes += image["data"]?.stringValue?.utf8.count ?? 0
            return ["status": "preparing", "window": window.summary, "_image": image]
        }
        try await activate(window, turn: turn)
        keepReader = isAutonomous
        if isAutonomous {
            _ = track(window)
            return try await focusResult(window, query: query, turn: turn)
        }
        return ["focused": window.summary]
    }

    private func inspect(_ tool: ComputerMCP.Tool, arguments: JSONValue, turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        let window = try await target(arguments["window_id"], turn: turn, screenshot: tool == .screenshot, reading: true)
        let previous = snapshot
        snapshot = nil
        if tool == .screenshot {
            if !isAutonomous { stopDriver() }
            let request = ApprovalRequest(
                summary: "Share a screenshot of \(window.displayName) with your assistant provider?", verb: "Share", requestID: requestID)
            guard try await confirm(request) else { throw ToolError("Screenshot declined. Stop here.") }
            try await validateCapture(window, turn: turn)
            try await startReader(window, turn: turn)
            try await validateCapture(window, turn: turn)
            let image = try await screenshot(of: window)
            try await validateCapture(window, turn: turn)
            outputBytes += image["data"]?.stringValue?.utf8.count ?? 0
            keepReader = isAutonomous
            return image
        }
        let query = arguments["query"]?.stringValue
        let since = arguments["since"]?.stringValue
        guard (query?.count ?? 0) <= 256 else { throw ToolError("Use a shorter search query.") }
        _ = track(window)
        try await startReader(window, turn: turn)
        let state = try await read(window, query: query, since: since, previous: previous)
        try await validate(window, turn: turn)
        snapshot = state
        keepReader = true
        var result = state.result
        outputBytes += result["tree"]?.stringValue?.utf8.count ?? 0
        if isAutonomous, since == nil, window.isElectron || state.diffTree.count < 240,
            case .object(var dict) = result, let img = await visualAttachment(for: window)
        {
            dict["_image"] = img
            result = .object(dict)
        }
        return result
    }

    private func zoom(_ arguments: JSONValue, turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        let window = try await target(arguments["window_id"], turn: turn, screenshot: true)
        guard let x1 = Self.parseCoordinate(arguments["x1"]), let y1 = Self.parseCoordinate(arguments["y1"]),
            let x2 = Self.parseCoordinate(arguments["x2"]), let y2 = Self.parseCoordinate(arguments["y2"]),
            x2 > x1, y2 > y1
        else { throw ToolError("Pass valid non-negative zoom coordinates with x2 > x1 and y2 > y1.") }
        snapshot = nil
        if !isAutonomous { stopDriver() }
        let request = ApprovalRequest(
            summary: "Share a zoomed region of \(window.displayName) with your assistant provider?", verb: "Share", requestID: requestID)
        guard try await confirm(request) else { throw ToolError("Screenshot declined. Stop here.") }
        try await validateCapture(window, turn: turn)
        try await startReader(window, turn: turn)
        try await validateCapture(window, turn: turn)
        try await ensureCoordinateContext(for: window, turn: turn)
        let size = captureSizes[window.id] ?? .zero
        // The driver reads points in its latest screenshot, so the next action needs one of the usual size again.
        captureSizes[window.id] = nil
        lastCaptureID[window.id] = nil
        let full = try await capture(window, maxDimension: 0, quality: 90).data
        try await validateCapture(window, turn: turn)
        let region = CGRect(x: x1, y: y1, width: x2 - x1, height: y2 - y1)
        guard let data = Data(base64Encoded: full).flatMap({ WindowPixels.cropped($0, to: region, in: size) })?.base64EncodedString(),
            data.utf8.count < 4_000_000
        else { throw ToolError("Couldn't capture a zoomed region of that window.") }
        outputBytes += data.utf8.count
        keepReader = isAutonomous && settings.allowInteraction
        return ["type": "image", "mimeType": "image/jpeg", "data": .string(data)]
    }

    private func highlightControl(_ arguments: JSONValue, turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        guard let highlight, let snapshot, arguments["snapshot"]?.stringValue == snapshot.id else { throw WindowSnapshot.stale }
        self.snapshot = nil
        try await validate(snapshot.window, turn: turn)
        try await startReader(snapshot.window, turn: turn)
        let fresh = try await read(snapshot.window, query: snapshot.query)
        let frame = try snapshot.highlight(arguments, in: fresh)
        try await validate(snapshot.window, turn: turn)
        try highlight(snapshot.window, frame)
        keepReader = true
        return "Highlighted."
    }

    private func useControl(_ tool: ComputerMCP.Tool, arguments: JSONValue, turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        if tool == .scroll, arguments["snapshot"] == nil, arguments["element"] == nil {
            guard let direction = arguments["direction"]?.stringValue, ["up", "down", "left", "right"].contains(direction) else {
                throw ToolError("Choose up, down, left or right.")
            }
            guard let x = Self.parseCoordinate(arguments["x"]), let y = Self.parseCoordinate(arguments["y"]) else {
                throw ToolError("Pass snapshot + element or non-negative x and y coordinates to scroll.")
            }
            let amount = try Self.parseScrollAmount(arguments["amount"])
            let window = try await target(arguments["window_id"], turn: turn, screenshot: !isAutonomous)
            let request = ApprovalRequest(
                summary: "Capture \(window.displayName) locally and scroll \(direction) at (\(Int(x)), \(Int(y)))?", verb: "Scroll", requestID: requestID)
            guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
            let config = try await validate(window, turn: turn)
            try await validateInput(window, turn: turn)
            try await startInputDriver(window, tool: "scroll", config: config, turn: turn)
            try await ensureCoordinateContext(for: window, turn: turn)
            var input = window.target
            input["direction"] = .string(direction)
            input["amount"] = .number(Double(amount))
            input["x"] = .number(x)
            input["y"] = .number(y)
            input["post_action_wait"] = "none"
            let result = try await send("scroll", input, to: window, turn: turn)
            try await check(turn)
            keepReader = isAutonomous
            return ["effect": result["structuredContent"]?["effect"] ?? "unverifiable"]
        }
        if tool == .type, arguments["submit"] == true, !isAutonomous {
            throw ToolError("In Supervised mode, omit submit. Request approval for Return separately with computer_key.")
        }
        if !isAutonomous { stopDriver() }
        let activeSnapshot: WindowSnapshot
        var effectiveArguments = arguments
        if let existing = snapshot, arguments["snapshot"]?.stringValue == existing.id {
            activeSnapshot = existing
            self.snapshot = nil
        } else if tool == .type, isAutonomous, arguments["element"] == nil {
            let window = try await target(arguments["window_id"], turn: turn, screenshot: false)
            try await startReader(window, turn: turn)
            if try await typeAtPointer(arguments, in: window, turn: turn) {
                keepReader = true
                return ["effect": "unverifiable", "next": "Typed where you clicked. Check it in a screenshot before you send it or type more."]
            }
            let (state, idx) = try await findEditableField(in: window, matching: nil)
            activeSnapshot = state
            if case .object(var dict) = arguments {
                dict["element"] = .number(Double(idx))
                dict["snapshot"] = .string(state.id)
                effectiveArguments = .object(dict)
            }
        } else {
            throw WindowSnapshot.stale
        }
        let action = try activeSnapshot.action(tool, arguments: effectiveArguments, autonomous: isAutonomous)
        try await validate(activeSnapshot.window, turn: turn)
        let request = ApprovalRequest(summary: action.approval.summary, verb: action.approval.verb, requestID: requestID)
        guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
        try await check(turn)
        let config = try await validate(activeSnapshot.window, turn: turn)
        let reuseSnapshot = tool != .click && isAutonomous && reader == activeSnapshot.window && driver.isRunning && driverAutonomous
        let breaksLines = action.tool == "type_text" && activeSnapshot.window.sendsOnReturn
            && action.parameters["text"]?.stringValue?.contains(where: \.isNewline) == true
        try await startInputDriver(activeSnapshot.window, tool: action.tool, breaksLines: breaksLines, config: config, turn: turn)
        let fresh = reuseSnapshot ? activeSnapshot : try await read(activeSnapshot.window, query: activeSnapshot.query)
        let input = try await checkedInput(for: action, in: fresh, turn: turn)
        try await validate(activeSnapshot.window, turn: turn)
        let result: JSONValue = if action.tool == "type_text" {
            try await deliverTypeText(action, window: activeSnapshot.window, input: input, turn: turn)
        } else {
            try await send(action.tool, input, matching: action, to: activeSnapshot.window, turn: turn)
        }
        if tool == .type, arguments["submit"] == true {
            try await submit(action, in: activeSnapshot.window, turn: turn)
        }
        try await check(turn)
        keepReader = isAutonomous
        if isAutonomous {
            var out: [String: JSONValue] = [
                "effect": result["structuredContent"]?["effect"] ?? "unverifiable",
                "window": activeSnapshot.window.summary,
            ]
            if tool == .type || tool == .click, let diffState = try? await read(activeSnapshot.window, query: nil, since: "latest") {
                try await check(turn)
                snapshot = diffState
                outputBytes += diffState.diffTree.utf8.count
                out["snapshot"] = .string(diffState.id)
                out["diff"] = .string(diffState.diffTree)
            }
            return .object(out)
        }
        return [
            "effect": result["structuredContent"]?["effect"] ?? "unverifiable",
            "next": "Read the window again to verify the result. Do not blindly repeat an action.",
        ]
    }

    private func clickPoint(_ arguments: JSONValue, turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        let window = try await target(arguments["window_id"], turn: turn, screenshot: !isAutonomous)
        guard let x = Self.parseCoordinate(arguments["x"]), let y = Self.parseCoordinate(arguments["y"]) else {
            throw ToolError("Pass non-negative x and y pixel coordinates from the window screenshot.")
        }
        let button = try Self.parseButton(arguments["button"])
        let count = try Self.parseClickCount(arguments["count"])
        let modifiers = try Self.parseModifiers(arguments["modifiers"])
        let gesture = Self.describeClickGesture(button: button, count: count, modifiers: modifiers, x: x, y: y)
        let request = ApprovalRequest(
            summary: "Capture \(window.displayName) locally and \(gesture)?", verb: "Click", requestID: requestID)
        guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
        let config = try await validate(window, turn: turn)
        try await validateInput(window, turn: turn)
        try await startInputDriver(window, tool: "click", config: config, turn: turn)
        try await ensureCoordinateContext(for: window, turn: turn)
        var input = window.target
        input["x"] = .number(x)
        input["y"] = .number(y)
        input["button"] = .string(button)
        input["count"] = .number(Double(count))
        if !modifiers.isEmpty { input["modifier"] = .array(modifiers.map(JSONValue.string)) }
        input["post_action_wait"] = "none"
        if let captureID = lastCaptureID.removeValue(forKey: window.id) { input["capture_id"] = .string(captureID) }
        let result = try await send("click", input, to: window, turn: turn)
        try await check(turn)
        keepReader = isAutonomous
        return ["effect": result["structuredContent"]?["effect"] ?? "unverifiable"]
    }

    private func hover(_ arguments: JSONValue, turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        let window = try await target(arguments["window_id"], turn: turn, screenshot: !isAutonomous)
        guard let x = Self.parseCoordinate(arguments["x"]), let y = Self.parseCoordinate(arguments["y"]) else {
            throw ToolError("Pass non-negative x and y pixel coordinates from the window screenshot.")
        }
        let request = ApprovalRequest(
            summary: "Capture \(window.displayName) locally and hover at (\(Int(x)), \(Int(y)))?", verb: "Hover", requestID: requestID)
        guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
        let config = try await validate(window, turn: turn)
        try await validateInput(window, turn: turn)
        try await startInputDriver(window, tool: "hover", config: config, turn: turn)
        try await ensureCoordinateContext(for: window, turn: turn)
        let input: [String: JSONValue] = [
            "target": ["kind": "window", "pid": .number(Double(window.pid)), "window_id": .number(Double(window.id))],
            "x": .number(x),
            "y": .number(y),
        ]
        let result = try await send("hover", input, to: window, turn: turn)
        try await check(turn)
        keepReader = isAutonomous
        return ["effect": result["structuredContent"]?["effect"] ?? "unverifiable"]
    }

    private func pressKey(_ arguments: JSONValue, turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        let window = try await target(arguments["window_id"], turn: turn, screenshot: false)
        guard let key = arguments["key"]?.stringValue.map({ $0.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() }),
            !key.isEmpty, key.count <= 24
        else { throw ToolError("Pass a key name such as return, escape, tab or a letter.") }
        let modifiers = (arguments["modifiers"]?.arrayValue ?? []).compactMap(\.stringValue)
        let summary = modifiers.isEmpty ? "Press \(key) in \(window.displayName)?" : "Press \((modifiers + [key]).joined(separator: "+")) in \(window.displayName)?"
        let request = ApprovalRequest(summary: summary, verb: "Press", requestID: requestID)
        guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
        let config = try await validate(window, turn: turn)
        try await startInputDriver(window, tool: "press_key", config: config, turn: turn)
        var input = window.target
        input["post_action_wait"] = "none"
        input["key"] = .string(key)
        if !modifiers.isEmpty { input["modifiers"] = .array(modifiers.map(JSONValue.string)) }
        let result = try await send("press_key", input, to: window, turn: turn)
        try await check(turn)
        var out: [String: JSONValue] = ["effect": result["structuredContent"]?["effect"] ?? "unverifiable"]
        if !modifiers.isEmpty {
            let refreshed = try await allowedWindows(turn: turn).windows
            listed = refreshed
            if let latest = refreshed.first(where: { $0.id == window.id && $0.pid == window.pid && $0.bundleID == window.bundleID }),
                latest != window {
                focused = Task { latest }
                out["focused"] = latest.summary
            }
        }
        keepReader = isAutonomous
        return .object(out)
    }

    private func dragPointer(_ arguments: JSONValue, turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        let window = try await target(arguments["window_id"], turn: turn, screenshot: !isAutonomous)
        let parsed = try Self.parseDragInput(arguments)
        let gesture = Self.describeDragGesture(parsed)
        let request = ApprovalRequest(
            summary: "Capture \(window.displayName) locally and \(gesture)?", verb: "Drag", requestID: requestID)
        guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
        let config = try await validate(window, turn: turn)
        try await validateInput(window, turn: turn)
        if parsed.via.isEmpty {
            try await startInputDriver(window, tool: "drag", config: config, turn: turn)
        } else {
            try await startReader(window, turn: turn)
        }
        try await ensureCoordinateContext(for: window, turn: turn)
        let effect = try await drag(parsed, in: window, turn: turn)
        try await check(turn)
        snapshot = nil
        keepReader = isAutonomous
        return ["effect": effect]
    }

    private func chooseMenu(_ arguments: JSONValue, turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        let window = try await target(arguments["window_id"], turn: turn, screenshot: false)
        let path = try Self.parseMenuPath(arguments["path"])
        let request = ApprovalRequest(
            summary: "Choose \(path.joined(separator: " › ")) in \(window.displayName)?", verb: "Choose", requestID: requestID)
        guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
        let config = try await validate(window, turn: turn)
        try await startInputDriver(window, tool: "invoke_menu", config: config, turn: turn)
        var input = window.target
        input["path"] = .array(path.map(JSONValue.string))
        let result = try await send("invoke_menu", input, to: window, turn: turn)
        try await check(turn)
        snapshot = nil
        keepReader = isAutonomous
        return ["effect": result["structuredContent"]?["effect"] ?? "unverifiable"]
    }

    private func setWindowFrame(_ arguments: JSONValue, turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        let window = try await target(arguments["window_id"], turn: turn, screenshot: false)
        guard case .number(let x) = arguments["x"], case .number(let y) = arguments["y"],
            case .number(let width) = arguments["width"], case .number(let height) = arguments["height"],
            x.isFinite, y.isFinite, abs(x) <= Self.maxCoordinate, abs(y) <= Self.maxCoordinate,
            width.isFinite, height.isFinite, (100...Self.maxCoordinate).contains(width), (100...Self.maxCoordinate).contains(height)
        else { throw ToolError("Pass finite x, y, width (>= 100), and height (>= 100) coordinates.") }
        let request = ApprovalRequest(summary: "Move or resize \(window.displayName)?", verb: "Resize", requestID: requestID)
        guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
        let config = try await validate(window, turn: turn)
        try await startInputDriver(window, tool: "set_window_frame", config: config, turn: turn)
        var input = window.target
        input["x"] = .number(x)
        input["y"] = .number(y)
        input["width"] = .number(width)
        input["height"] = .number(height)
        let result = try await send("set_window_frame", input, to: window, turn: turn)
        try await check(turn)
        snapshot = nil
        lastCaptureID.removeValue(forKey: window.id)
        captureSizes[window.id] = nil
        keepReader = isAutonomous
        return ["effect": result["structuredContent"]?["effect"] ?? "unverifiable"]
    }

    private func runBatch(_ arguments: JSONValue, workflow: LocalWorkflow?, turn: UUID, keepReader: inout Bool) async throws -> JSONValue {
        guard isAutonomous, let plan = arguments["steps"]?.arrayValue else {
            throw ToolError("Pass the steps in Autonomous mode.")
        }
        let steps = try Self.batchSteps(plan, limit: localPlan == nil ? 30 : DesktopPlan.stepLimit)
        if localPlan != nil, steps.contains(where: { $0["url"] != nil || $0["window_id"] != nil }) {
            throw LocalWorkflow.stopped
        }
        func openWindow(_ appName: String) async throws -> ComputerWindow {
            let preferred = await focused?.value
            listed = try await allowedWindows(turn: turn).windows
            if let current = matchWindow(for: appName, bundleID: localPlan == nil ? nil : appName, preferred: preferred) {
                try await validate(current, turn: turn)
                focused = Task { current }
                return current
            }
            guard let matched = try await launchWindow(appName, turn: turn) else {
                throw ToolError("Couldn't find an open window for \(appName).")
            }
            try await validateInput(matched, turn: turn)
            return matched
        }
        var window: ComputerWindow
        if let appName = arguments["app"]?.stringValue, !appName.isEmpty, arguments["window_id"] == nil {
            if let workflow {
                try await workflow.start([["action": "open", "app": .string(appName)]] + steps)
                try await workflow.open(appName)
            }
            window = try await openWindow(appName)
            try await workflow?.confirm(window)
        } else {
            window = try await target(arguments["window_id"], turn: turn, screenshot: false)
        }
        let initial = window
        var changes = track(window)
        try await startReader(window, turn: turn)
        if arguments["window_id"] != nil, let front = listed.first(where: { $0.pid == window.pid }),
            front.id != window.id, await !hasDialog(window)
        {
            try await activate(window, turn: turn)
        }
        var currentSnapshot: WindowSnapshot? =
            if let snap = snapshot, snap.window == window,
                arguments["snapshot"] == nil || arguments["snapshot"]?.stringValue == snap.id
            { snap } else { nil }
        snapshot = nil
        var completed = 0
        var verified: [JSONValue] = []
        var switchedApp = false
        var canvasWindow: (id: UInt32, pid: Int32, bundleID: String)?
        var typedField: JSONValue?
        var typedQuery: String?
        var unproven: String?
        var pressedReturn = false
        var choosing = false
        var keyedText = false
        var windowMayHaveChanged = false
        var newWindowExpected = false
        var preNewWindowIDs: Set<UInt32> = []
        func checkInput() async throws {
            try await validateInput(window, turn: turn)
        }
        func syncFrontWindowIfNeeded() async throws {
            guard windowMayHaveChanged else { return }
            windowMayHaveChanged = false
            var refreshed = try await allowedWindows(turn: turn).windows
            if !newWindowExpected, refreshed.first(where: { $0.pid == window.pid })?.id != window.id {
                refreshed = try await allowedWindows(turn: turn).windows
            }
            for delay in newWindowExpected ? [60, 120, 240, 400] : [] {
                guard !refreshed.contains(where: { $0.pid == window.pid && !preNewWindowIDs.contains($0.id) }) else { break }
                try await Task.sleep(for: .milliseconds(delay))
                refreshed = try await allowedWindows(turn: turn).windows
            }
            listed = refreshed
            let sameApp = refreshed.filter { $0.pid == window.pid && $0.bundleID == window.bundleID }
            let nextWindow = newWindowExpected
                ? sameApp.first(where: { !preNewWindowIDs.contains($0.id) })
                : sameApp.first
            if !newWindowExpected, nextWindow?.id != window.id {
                throw ToolError("The active window changed. No further keys were pressed.")
            }
            if let latest = nextWindow, latest != window {
                newWindowExpected = false
                window = latest
                focused = Task { latest }
                changes = track(latest)
                currentSnapshot = nil
                try await startReader(window, turn: turn)
            }
        }
        func openedPage() -> Bool { window.isSameWindow(as: initial) && window != initial }
        func follow(_ latest: ComputerWindow) {
            listed = listed.map { $0.isSameWindow(as: latest) ? latest : $0 }
            if reader?.isSameWindow(as: latest) == true { reader = latest }
            window = latest
            focused = Task { latest }
            changes = track(latest)
            currentSnapshot = nil
        }
        func findControl(_ query: String) async throws -> (WindowSnapshot, Int) {
            for delay in [60, 120, 200, 0] {
                let revision = changes?.revision
                let state = try await read(window, query: query)
                try await validate(window, turn: turn)
                if let index = state.findElementIndex(matching: query, textInputOnly: false) {
                    return (state, index)
                }
                guard delay > 0, let changes, let revision else { break }
                try await changes.wait(after: revision, timeout: .milliseconds(delay))
                try await validate(window, turn: turn)
            }
            throw ToolError("Couldn't find a unique match for “\(query)” in \(window.displayName).")
        }

        func recoveryPayload(
            failedStep: Int, message: String, dialog: Bool = false, windowLost: Bool = false
        ) async throws -> JSONValue {
            if localPlan != nil { throw ToolError(message) }
            var payload: [String: JSONValue] = [
                "status": "needs_recovery",
                "completed": .number(Double(completed)),
                "failed_step": .number(Double(failedStep)),
                "step_error": .string(message),
                "window": window.summary,
                "verified": .array(verified),
                "hint": "Inspect the live state. Do not repeat completed steps or any input whose effect is uncertain.",
            ]
            if dialog { payload["reason"] = "dialog" }
            if dialog || windowLost {
                try await check(turn)
                guard (try? await canDrive(window)) == true else { return .object(payload) }
            }
            do {
                try await checkInput()
            } catch let renamed as RenamedWindow {
                follow(renamed.window)
                payload["window"] = window.summary
                try await checkInput()
            }
            keepReader = true
            if let full = try? await read(window, query: nil) {
                try await check(turn)
                snapshot = full
                outputBytes += full.diffTree.utf8.count
                payload["snapshot"] = .string(full.id)
                payload["tree"] = .string(full.diffTree)
                if full.truncated { payload["truncated"] = true }
            }
            if dialog || steps[failedStep]["action"] == "drag" {
                payload["_image"] = await postBatchVisual(for: window, turn: turn)
            } else {
                payload["_image"] = await visualAttachment(for: window)
            }
            if openedPage() {
                payload["hint"] = .string(Self.openedPageHint + " Do not repeat completed steps or any input whose effect is uncertain.")
            }
            let finalConfig = try await check(turn)
            if finalConfig.privateMode || turnPrivateMode {
                payload.removeValue(forKey: "_image")
            }
            return .object(payload)
        }
        func dialogRecovery(at index: Int) async throws -> JSONValue {
            try await recoveryPayload(
                failedStep: index, message: BlockingDialog().localizedDescription, dialog: true)
        }

        for (stepIndex, step) in steps.enumerated() {
            try await check(turn)
            guard let kind = step["action"]?.stringValue else { throw ToolError("Each batch step requires an action.") }
            if kind != "verify" {
                typedField = nil
                typedQuery = nil
                if kind != "wait" { choosing = false }
            }
            if kind != "wait", await hasDialog(window) {
                return try await dialogRecovery(at: stepIndex)
            }
            if kind != "wait" { try await syncFrontWindowIfNeeded() }
            if newWindowExpected && kind != "wait" {
                return try await recoveryPayload(failedStep: stepIndex, message: "No new window appeared. Stopped before continuing in the previous window.")
            }
            if let workflow {
                guard workflow.next == stepIndex + 1 else { throw LocalWorkflow.stopped }
                if kind == "focus", let app = step["app"]?.stringValue {
                    try await workflow.open(app)
                } else {
                    let allowed = try await workflow.authorize(
                        window: window, target: step,
                        current: {
                            try await checkInput()
                            return true
                        }, review: { false })
                    guard allowed else { throw LocalWorkflow.stopped }
                }
            }
            do {
                switch kind {
                case "verify":
                    guard let expected = step["text"]?.stringValue
                    else { throw ToolError("Missing expected value.") }
                    var matched = false
                    var namesControl = false
                    var onlyTyped = false
                    for delay in [60, 120, 240, 0] {
                        let revision = changes?.revision
                        let state: WindowSnapshot
                        do {
                            try await checkInput()
                            state = try await read(window, query: typedField != nil ? typedQuery : nil)
                            try await checkInput()
                        } catch let renamed as RenamedWindow where localPlan == nil {
                            follow(renamed.window)
                            continue
                        }
                        // A long page can end before its text boxes, so look for those on their own too.
                        let boxes = typedField == nil && state.truncated ? try await read(window, query: WindowSnapshot.textInputQuery) : nil
                        func shows(ignoring typed: WindowSnapshot.TypedText?) -> Bool {
                            [state, boxes].compactMap(\.self).contains {
                                $0.hasOutput(expected, named: step["query"]?.stringValue, field: typedField, ignoring: typed)
                            }
                        }
                        let echo = typedText.flatMap { typed in
                            typedField == nil && typed.text == expected && typed.window.isSameWindow(as: window)
                                && (typed.submitted || typed.window != window) ? typed : nil
                        }
                        if shows(ignoring: echo) {
                            if keyedText { activity = .textEntry }
                            verified.append(.number(Double(stepIndex)))
                            currentSnapshot = state
                            matched = true
                            break
                        }
                        onlyTyped = echo != nil && shows(ignoring: nil)
                        if onlyTyped { currentSnapshot = state }
                        namesControl = typedField == nil && state.namesControl(expected)
                        guard delay > 0, let changes, let revision else { break }
                        try await changes.wait(after: revision, timeout: .milliseconds(delay))
                    }
                    if onlyTyped, !matched {
                        unproven = "“\(expected)” is only in the field it was typed into, which doesn't show what was chosen, found or sent. Compare the names, codes and dates in the results with what was asked. If any differ, the app chose something else: don't report these results, choose again."
                    }
                    if !matched, !onlyTyped || stepIndex + 1 < steps.count {
                        return try await recoveryPayload(
                            failedStep: stepIndex,
                            message: unproven ?? (namesControl
                                ? "“\(expected)” is the name of a control. Verify only compares text the window shows, so this says nothing about the steps before it. No later steps ran."
                                : "Expected value not confirmed. No later steps ran."))
                    }
                case "focus":
                    try await checkInput()
                    let next: ComputerWindow
                    var redirected = false
                    if step["url"] != nil {
                        leaveWindow()
                        let destination = try await navigate(step, turn: turn)
                        next = destination.window
                        redirected = destination.redirected
                    } else if let id = step["window_id"] {
                        next = try await target(id, turn: turn, screenshot: false)
                        focused = nil
                        try await startReader(next, turn: turn)
                        try await activate(next, turn: turn)
                    } else if let name = step["app"]?.stringValue {
                        next = try await openWindow(name)
                    } else {
                        throw ToolError("Missing focus target.")
                    }
                    currentSnapshot = nil
                    newWindowExpected = false
                    window = next
                    switchedApp = true
                    canvasWindow = nil
                    changes = track(next)
                    try await startReader(next, turn: turn)
                    if redirected && stepIndex + 1 < steps.count {
                        completed += 1
                        return try await recoveryPayload(
                            failedStep: stepIndex + 1, message: "The site redirected to a new page. Inspect it before continuing. Do not open the link again.")
                    }
                case "wait":
                    let ms: Int = if case .number(let n) = step["ms"], let i = Int(exactly: n) { min(2000, max(50, i)) } else { 250 }
                    try await Task.sleep(for: .milliseconds(ms))
                    currentSnapshot = nil
                case "click":
                    let snap: WindowSnapshot
                    let elemIndex: Int
                    if case .number(let n) = step["element"], let idx = Int(exactly: n) {
                        guard let existing = currentSnapshot else { throw WindowSnapshot.stale }
                        snap = existing
                        elemIndex = idx
                    } else if let q = step["query"]?.stringValue, !q.isEmpty {
                        (snap, elemIndex) = try await findControl(q)
                    } else {
                        throw ToolError("Click step requires element (with a valid snapshot) or query.")
                    }
                    let action = try snap.action(.click, arguments: ["element": .number(Double(elemIndex))], autonomous: true)
                    let fresh = try await read(window, query: snap.query)
                    let input = try await checkedInput(for: action, in: fresh, turn: turn)
                    try await checkInput()
                    _ = try await send(action.tool, input, matching: action, to: window, turn: turn)
                    currentSnapshot = nil
                    windowMayHaveChanged = true
                case "click_point":
                    guard let x = Self.parseCoordinate(step["x"]), let y = Self.parseCoordinate(step["y"]) else {
                        throw ToolError("click_point step requires non-negative x and y.")
                    }
                    let button = try Self.parseButton(step["button"])
                    let count = try Self.parseClickCount(step["count"])
                    let modifiers = try Self.parseModifiers(step["modifiers"])
                    try await checkInput()
                    try await ensureCoordinateContext(for: window, turn: turn)
                    var input = window.target
                    input["x"] = .number(x)
                    input["y"] = .number(y)
                    input["button"] = .string(button)
                    input["count"] = .number(Double(count))
                    if !modifiers.isEmpty { input["modifier"] = .array(modifiers.map(JSONValue.string)) }
                    input["post_action_wait"] = "none"
                    if let cid = lastCaptureID.removeValue(forKey: window.id) { input["capture_id"] = .string(cid) }
                    _ = try await send("click", input, to: window, turn: turn)
                    currentSnapshot = nil
                    canvasWindow = (window.id, window.pid, window.bundleID)
                    windowMayHaveChanged = true
                case "drag":
                    let gesture = try Self.parseDragInput(step)
                    try await checkInput()
                    try await ensureCoordinateContext(for: window, turn: turn)
                    let config = try await check(turn)
                    let watching = localPlan == nil && captureFrame != nil && !turnPrivateMode && !config.privateMode
                    let before = watching ? await visualFrame(for: window) : nil
                    if watching, before == nil {
                        return try await recoveryPayload(failedStep: stepIndex, message: "No current frame. The drag did not run.")
                    }
                    let effect = try await drag(gesture, in: window, turn: turn)
                    currentSnapshot = nil
                    canvasWindow = (window.id, window.pid, window.bundleID)
                    if let before {
                        let changed = try await gestureChanged(gesture, in: window, before: before, changes: changes)
                        try await checkInput()
                        if !changed {
                            return try await recoveryPayload(
                                failedStep: stepIndex,
                                message: "No change was confirmed in the drag area. Inspect the screenshot before continuing.")
                        }
                    } else if effect != "confirmed", stepIndex + 1 < steps.count {
                        return try await recoveryPayload(failedStep: stepIndex, message: "The drag ran without visual confirmation. Check the result before continuing.")
                    }
                case "hover":
                    guard let x = Self.parseCoordinate(step["x"]), let y = Self.parseCoordinate(step["y"]) else {
                        throw ToolError("hover step requires non-negative x and y.")
                    }
                    try await checkInput()
                    try await ensureCoordinateContext(for: window, turn: turn)
                    let input: [String: JSONValue] = [
                        "target": ["kind": "window", "pid": .number(Double(window.pid)), "window_id": .number(Double(window.id))],
                        "x": .number(x),
                        "y": .number(y),
                    ]
                    _ = try await send("hover", input, to: window, turn: turn)
                    currentSnapshot = nil
                case "menu":
                    let path = try Self.parseMenuPath(step["path"])
                    var input = window.target
                    input["path"] = .array(path.map(JSONValue.string))
                    try await checkInput()
                    _ = try await send("invoke_menu", input, to: window, turn: turn)
                    currentSnapshot = nil
                    windowMayHaveChanged = true
                case "type":
                    guard let text = step["text"]?.stringValue, !text.isEmpty else {
                        throw ToolError("type step requires non-empty text.")
                    }
                    let snap: WindowSnapshot
                    let elemIndex: Int
                    if case .number(let n) = step["element"], let idx = Int(exactly: n) {
                        guard let existing = currentSnapshot else { throw WindowSnapshot.stale }
                        snap = existing
                        elemIndex = idx
                    } else {
                        if try await typeAtPointer(step, in: window, turn: turn) {
                            typedText = nil
                            typedField = nil
                            typedQuery = nil
                            currentSnapshot = nil
                            break
                        }
                        (snap, elemIndex) = try await findEditableField(in: window, matching: step["query"]?.stringValue)
                    }
                    let action = try snap.action(
                        .type, arguments: ["element": .number(Double(elemIndex)), "text": .string(text)], autonomous: true)
                    let next = steps.dropFirst(stepIndex + 1).first
                    let wholeField = localPlan == nil && !window.isTerminal && step["submit"] != true && next?["action"] == "verify"
                        && next?["text"]?.stringValue == text.trimmingCharacters(in: .whitespacesAndNewlines)
                    let current = wholeField && step["element"] != nil ? try await read(window, query: snap.query) : snap
                    let input = try await checkedInput(for: action, in: current, turn: turn)
                    try await checkInput()
                    if localPlan != nil, action.element["role"] != "AXTextArea" {
                        throw ToolError("Couldn’t confirm the document editor. No text was entered.")
                    }
                    let suggests = localPlan == nil && !window.isTerminal && step["submit"] != true && action.element["role"] == "AXComboBox"
                    typedText = .init(text: text.trimmingCharacters(in: .whitespacesAndNewlines), field: action.element, window: window)
                    choosing = suggests
                    if wholeField || suggests, action.element["value"] == .string(text) {
                        if action.element["subrole"] != "AXSearchField" { activity = .textEntry }
                        typedField = action.element
                        typedQuery = snap.query
                        currentSnapshot = nil
                        break
                    }
                    if wholeField || localPlan != nil || (switchedApp && !window.isTerminal) {
                        let empty: Bool
                        if WindowSnapshot.isEmptyEditor(action.element, named: step["query"]?.stringValue) {
                            empty = true
                        } else if action.element["value"] != nil {
                            empty = false
                        } else if action.element["role"] == "AXTextArea" || action.element["role"] == "AXTextField" {
                            let frame = try snap.highlight(["element": .number(Double(elemIndex))], in: snap)
                            empty = await emptyEditor(window, frame)
                            try await checkInput()
                        } else {
                            empty = false
                        }
                        guard empty else {
                            return try await recoveryPayload(failedStep: stepIndex, message: "Couldn’t confirm an empty editor. No text was entered. If the image shows only a placeholder, use click_point on it and type again without a query. If it shows someone’s text, leave it.")
                        }
                    }
                    if action.tool == "type_text" {
                        _ = try await deliverTypeText(action, window: window, input: input, turn: turn)
                    } else {
                        _ = try await send(action.tool, input, matching: action, to: window, turn: turn)
                    }
                    typedField = step["submit"] == true ? nil : action.element
                    typedQuery = step["submit"] == true ? nil : snap.query
                    if step["submit"] == true {
                        try await submit(action, in: window, turn: turn)
                        typedText?.submitted = true
                        pressedReturn = true
                    }
                    currentSnapshot = nil
                case "key":
                    guard let key = step["key"]?.stringValue.map({ $0.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() }),
                        !key.isEmpty, key.count <= 24
                    else { throw ToolError("key step requires a valid key name.") }
                    let modifiers = (step["modifiers"]?.arrayValue ?? []).compactMap(\.stringValue)
                    if modifiers == ["cmd"], key == "n" {
                        newWindowExpected = true
                        let currentSameApp = try await allowedWindows(turn: turn).windows.filter { $0.pid == window.pid }
                        preNewWindowIDs = Set(currentSameApp.map(\.id))
                    }
                    if modifiers.isEmpty, key.count == 1 { keyedText = true }
                    var input = window.target
                    input["post_action_wait"] = "none"
                    input["key"] = .string(key)
                    if !modifiers.isEmpty { input["modifiers"] = .array(modifiers.map(JSONValue.string)) }
                    try await checkInput()
                    do {
                        _ = try await send("press_key", input, to: window, turn: turn)
                    } catch let error as ToolError where modifiers.isEmpty && key.count == 1 &&
                        error.localizedDescription.hasPrefix("Unknown key name:") {
                        try await checkInput()
                        input["key"] = nil
                        input["text"] = .string(key)
                        input["literal"] = true
                        _ = try await send("type_text", input, to: window, turn: turn)
                    }
                    currentSnapshot = nil
                    if modifiers.isEmpty, ["return", "enter"].contains(key) {
                        typedText?.submitted = true
                        pressedReturn = true
                    }
                    if !modifiers.isEmpty {
                        windowMayHaveChanged = true
                        let nextIsWait = stepIndex + 1 < steps.count && steps[stepIndex + 1]["action"]?.stringValue == "wait"
                        if !nextIsWait {
                            try await Task.sleep(for: .milliseconds(250))
                        }
                    }
                case "scroll":
                    guard let direction = step["direction"]?.stringValue, ["up", "down", "left", "right"].contains(direction) else {
                        throw ToolError("scroll step requires up, down, left, or right.")
                    }
                    let amount = try Self.parseScrollAmount(step["amount"])
                    var input = window.target
                    input["direction"] = .string(direction)
                    input["amount"] = .number(Double(amount))
                    input["post_action_wait"] = "none"
                    try await checkInput()
                    if step["x"] != nil || step["y"] != nil {
                        guard let x = Self.parseCoordinate(step["x"]), let y = Self.parseCoordinate(step["y"]) else {
                            throw ToolError("scroll step x and y must both be non-negative numbers.")
                        }
                        try await ensureCoordinateContext(for: window, turn: turn)
                        input["x"] = .number(x)
                        input["y"] = .number(y)
                    }
                    _ = try await send("scroll", input, to: window, turn: turn)
                    currentSnapshot = nil
                default:
                    throw ToolError("Unsupported batch action \(kind).")
                }
            } catch is BlockingDialog {
                return try await dialogRecovery(at: stepIndex)
            } catch let renamed as RenamedWindow where localPlan == nil {
                return try await recoveryPayload(
                    failedStep: stepIndex, message: "The window now shows \(renamed.window.displayName), so this step didn't finish.")
            } catch let block as DesktopBlock where localPlan == nil && [.changed, .needsForeground].contains(block) {
                return try await recoveryPayload(failedStep: stepIndex, message: block.localizedDescription, windowLost: true)
            } catch let error as ToolError {
                // Only recover on UI lookup/focus misses; security refusals (passwords, denials, ended turns) must still throw.
                let msg = error.errorDescription ?? ""
                guard msg.contains("Couldn't find") || msg == WindowSnapshot.stale.errorDescription else { throw error }
                return try await recoveryPayload(failedStep: stepIndex, message: error.localizedDescription)
            }
            if let workflow {
                try await syncFrontWindowIfNeeded()
                try await checkInput()
                try await workflow.confirm(window)
            }
            completed += 1
        }
        if await hasDialog(window) { return try await dialogRecovery(at: steps.count - 1) }
        let previousTitle = window.title
        if windowMayHaveChanged, !newWindowExpected, localPlan == nil, changes != nil {
            try await waitForNavigation(from: window, turn: turn)
        }
        try await syncFrontWindowIfNeeded()
        if pressedReturn, localPlan == nil,
            let latest = try await allowedWindows(turn: turn).windows.first(where: { $0.isSameWindow(as: window) }), latest != window
        {
            follow(latest)
        }
        if window.title != previousTitle { onNavigated(window) }
        try await check(turn)
        keepReader = true
        let missedNewWindow = newWindowExpected
        let diffState: WindowSnapshot? = if choosing {
            try? await readSuggestions(in: window, changes: changes)
        } else if steps.last?["action"] == "verify" {
            currentSnapshot
        } else {
            try? await read(window, query: nil, since: missedNewWindow || steps.last?["action"] == "focus" ? nil : "latest")
        }
        try await check(turn)
        var out: [String: JSONValue] = [
            "completed": .number(Double(completed)),
            "window": window.summary,
        ]
        if !verified.isEmpty { out["verified"] = .array(verified) }
        if let unproven { out["verification_warning"] = .string(unproven) }
        if choosing {
            out["hint"] = "If this field offers suggestions, typing hasn't chosen one yet. Click the right one from this result. Don't type it again or press Return to choose."
        } else if openedPage() {
            out["hint"] = .string(Self.openedPageHint)
        }
        if let diffState {
            snapshot = diffState
            outputBytes += diffState.diffTree.utf8.count
            out["snapshot"] = .string(diffState.id)
            out["diff"] = .string(diffState.diffTree)
        }
        let visualInput = canvasWindow.map { $0.id == window.id && $0.pid == window.pid && $0.bundleID == window.bundleID } ?? false
        let navigation = ["key", "click", "menu", "scroll", "hover", "focus"].contains(steps.last?["action"]?.stringValue ?? "")
        let sparse = window.isElectron || (diffState?.diffTree.count ?? 0) < 240
        if missedNewWindow {
            out["verification_warning"] = "No new window appeared after Cmd+N. Check the live screenshot/tree and retry if a dialog blocked it."
            if let img = await visualAttachment(for: window) {
                out["_image"] = img
            }
        } else if localPlan == nil, visualInput || (captureFrame != nil && navigation && sparse) {
            if steps.last?["action"] != "drag", let changes {
                try await changes.wait(after: changes.revision, timeout: .milliseconds(120))
            }
            out["_image"] = await postBatchVisual(for: window, turn: turn)
        }
        let finalConfig = try await check(turn)
        if finalConfig.privateMode || turnPrivateMode {
            out.removeValue(forKey: "_image")
        }
        return .object(out)
    }

    /// Suggestions are looked up as you type, so read until they arrive and stop changing.
    private func readSuggestions(in window: ComputerWindow, changes: WindowChanges?) async throws -> WindowSnapshot {
        let deadline = ContinuousClock.now + .milliseconds(900)
        var state = try await read(window, query: nil)
        var arrived = false
        while ContinuousClock.now < deadline {
            if let changes {
                try await changes.wait(after: changes.revision, timeout: .milliseconds(150))
            } else {
                try await Task.sleep(for: .milliseconds(150))
            }
            let latest = try await read(window, query: nil)
            let changed = latest.diffTree != state.diffTree
            state = latest
            if arrived, !changed { break }
            arrived = arrived || changed
        }
        return state
    }

    /// Apps rename a window a moment after the click that navigates it, so give the new title time to arrive.
    private func waitForNavigation(from window: ComputerWindow, turn: UUID) async throws {
        for _ in 0..<8 {
            let latest = try await allowedWindows(turn: turn).windows.first { $0.isSameWindow(as: window) }
            guard latest == window else { return }
            try await Task.sleep(for: .milliseconds(75))
        }
    }

    private func waitForFocus(_ turn: UUID) async throws {
        guard let pendingFocus else { return }
        defer { if self.turn == turn { self.pendingFocus = nil } }
        try await pendingFocus.value
    }

    private func activate(_ window: ComputerWindow, turn: UUID, preparing: Bool = false, named: String? = nil) async throws {
        guard self.turn == turn else { throw CancellationError() }
        pendingFocus = Task {
            defer { if preparing, self.turn == turn { finishInput() } }
            let config = try await check(turn)
            if named != nil, config.privateMode || !config.localRouting { throw CancellationError() }
            guard try await prepareInput(window, .activate) == .foreground else { throw DesktopBlock.needsForeground }
            if let named {
                let current = try await allowedWindows(turn: turn)
                guard LocalComputerAction.matchingWindow(named, in: current.windows, settings: settings) == window
                else { throw DesktopBlock.changed }
            } else {
                try await validate(window, turn: turn)
            }
            guard try await canCapture(window) else { throw DesktopBlock.password }
            let latest = try await check(turn)
            if named != nil, latest.privateMode || !latest.localRouting { throw CancellationError() }
            if isAutonomous, let raiseWindow {
                try await raiseWindow(window)
            } else {
                _ = try await driver.call("bring_to_front", arguments: window.target)
            }
            try await validateInput(window, turn: turn)
            if named == nil { recordInteraction() }
            focused = Task { window }
            if preparing { needsRecovery = false }
        }
        if !preparing { try await waitForFocus(turn) }
    }

    private func focusResult(
        _ window: ComputerWindow, query: String?, turn: UUID, visual: Bool = false, includeWindows: Bool = false
    ) async throws -> JSONValue {
        let state = try await read(window, query: query)
        try await validate(window, turn: turn)
        snapshot = state
        outputBytes += state.diffTree.utf8.count
        var payload: [String: JSONValue] = [
            "focused": window.summary, "snapshot": .string(state.id), "tree": .string(state.diffTree), "truncated": .bool(state.truncated),
        ]
        if includeWindows { payload["windows"] = .array(listed.map(\.summary)) }
        let isOpenPanel = !state.hasTextArea && state.findElementIndex(matching: "new document", textInputOnly: false) != nil
        if visual {
            payload["_image"] = await postBatchVisual(for: window, turn: turn)
        } else if includeWindows && (isOpenPanel || state.diffTree.count < 160) {
            payload["_image"] = await visualAttachment(for: window)
        }
        let final = try await check(turn)
        if turnPrivateMode || final.privateMode { payload["_image"] = nil }
        return .object(payload)
    }

    private static let maxCoordinate: Double = 32_768

    private static func parseCoordinate(_ value: JSONValue?) -> Double? {
        guard case .number(let n) = value, n.isFinite, n >= 0, n <= maxCoordinate else { return nil }
        return n
    }

    private static func describeClickGesture(button: String, count: Int, modifiers: [String], x: Double, y: Double) -> String {
        let modPrefix = modifiers.isEmpty ? "" : modifiers.joined(separator: "+") + "+"
        let buttonPrefix = button == "left" ? "" : "\(button)-"
        let countPrefix = switch count {
        case 2: "double-"
        case 3: "triple-"
        default: ""
        }
        return "\(modPrefix)\(buttonPrefix)\(countPrefix)click (\(Int(x)), \(Int(y)))"
    }

    private static func describeDragGesture(_ gesture: WindowGesture) -> String {
        let modPrefix = gesture.modifiers.isEmpty ? "" : gesture.modifiers.joined(separator: "+") + "+"
        let buttonPrefix = gesture.button == "left" ? "" : "\(gesture.button)-"
        let path = gesture.via.isEmpty ? "" : " through \(gesture.via.count) waypoints"
        return "\(modPrefix)\(buttonPrefix)drag from (\(Int(gesture.start.x)), \(Int(gesture.start.y)))\(path) to (\(Int(gesture.end.x)), \(Int(gesture.end.y)))"
    }

    @discardableResult private func validateCapture(_ window: ComputerWindow, turn: UUID) async throws -> OverlayConfig {
        _ = try await validate(window, turn: turn, screenshot: true)
        guard try await canCapture(window) else { throw ToolError("Focus changed or the field is protected. Stop here.") }
        return try await check(turn)
    }

    private func ensureCoordinateContext(for window: ComputerWindow, turn: UUID) async throws {
        guard captureSizes[window.id] == nil else { return }
        try await validateCapture(window, turn: turn)
        _ = try await screenshot(of: window)
        try await validateCapture(window, turn: turn)
    }

    private func postBatchVisual(for window: ComputerWindow, turn: UUID) async -> JSONValue? {
        guard !turnPrivateMode, isAutonomous, settings.allows(window.bundleID),
            let before = try? await validateCapture(window, turn: turn), !before.privateMode,
            (try? await canDrive(window)) == true,
            let beforeFinal = try? await check(turn), !beforeFinal.privateMode, !turnPrivateMode,
            let image = try? await screenshot(of: window),
            let after = try? await validateCapture(window, turn: turn), !after.privateMode,
            (try? await canDrive(window)) == true,
            let afterFinal = try? await check(turn), !afterFinal.privateMode, !turnPrivateMode
        else { return nil }
        outputBytes += image["data"]?.stringValue?.utf8.count ?? 0
        return image
    }

    private static let allowedModifiers: Set<String> = ["cmd", "shift", "option", "ctrl"]

    private static func parseButton(_ value: JSONValue?) throws -> String {
        guard let value else { return "left" }
        guard let button = value.stringValue, ["left", "right", "middle"].contains(button) else {
            throw ToolError("Use left, right, or middle for button.")
        }
        return button
    }

    private static func parseClickCount(_ value: JSONValue?) throws -> Int {
        guard let value else { return 1 }
        guard case .number(let n) = value, let i = Int(exactly: n), (1...3).contains(i) else {
            throw ToolError("Pass a click count from 1 to 3.")
        }
        return i
    }

    private static func parseModifiers(_ value: JSONValue?) throws -> [String] {
        guard let value else { return [] }
        guard let items = value.arrayValue else { throw ToolError("Pass modifiers as an array of cmd, shift, option, or ctrl.") }
        var result: [String] = []
        for item in items {
            guard let mod = item.stringValue?.trimmingCharacters(in: .whitespacesAndNewlines).lowercased(),
                allowedModifiers.contains(mod)
            else { throw ToolError("Use cmd, shift, option, or ctrl for modifiers.") }
            result.append(mod)
        }
        return result
    }

    private static func parseScrollAmount(_ value: JSONValue?) throws -> Int {
        guard let value else { return 5 }
        guard case .number(let n) = value, let i = Int(exactly: n), (1...50).contains(i) else {
            throw ToolError("Pass an integer scroll amount from 1 to 50.")
        }
        return i
    }

    private static func parseMenuPath(_ value: JSONValue?) throws -> [String] {
        guard let items = value?.arrayValue, (1...16).contains(items.count) else {
            throw ToolError("Pass 1 to 16 menu path labels.")
        }
        var path: [String] = []
        for item in items {
            guard let label = item.stringValue?.trimmingCharacters(in: .whitespacesAndNewlines),
                !label.isEmpty, label.count <= 200
            else { throw ToolError("Each menu path label must be a non-empty string up to 200 characters.") }
            path.append(label)
        }
        return path
    }

    private static func parseDragInput(_ arguments: JSONValue) throws -> WindowGesture {
        guard let fx = parseCoordinate(arguments["from_x"]), let fy = parseCoordinate(arguments["from_y"]),
            let tx = parseCoordinate(arguments["to_x"]), let ty = parseCoordinate(arguments["to_y"])
        else { throw ToolError("Pass non-negative from_x, from_y, to_x and to_y pixel coordinates.") }
        let button = try parseButton(arguments["button"])
        let modifiers = try parseModifiers(arguments["modifiers"])
        var via: [CGPoint] = []
        if let value = arguments["via"] {
            guard button == "left", modifiers.isEmpty, let points = value.arrayValue, (1...WindowGesture.maxWaypoints).contains(points.count) else {
                throw ToolError("Use 1 to \(WindowGesture.maxWaypoints) via points with an unmodified left drag.")
            }
            for pair in points {
                guard let xy = pair.arrayValue, xy.count == 2,
                    let x = parseCoordinate(xy[0]), let y = parseCoordinate(xy[1])
                else { throw ToolError("Each via point must be a pair of non-negative pixel coordinates.") }
                via.append(CGPoint(x: x, y: y))
            }
        }
        var durationMs: Int?
        if let raw = arguments["duration_ms"] {
            guard case .number(let n) = raw, let i = Int(exactly: n), (0...5000).contains(i) else {
                throw ToolError("Pass an integer duration_ms from 0 to 5000.")
            }
            durationMs = i
        }
        let steps: Int
        if let raw = arguments["steps"] {
            guard case .number(let n) = raw, let i = Int(exactly: n), (1...200).contains(i) else {
                throw ToolError("Pass an integer steps count from 1 to 200.")
            }
            steps = i
        } else {
            steps = 12
        }
        return WindowGesture(start: CGPoint(x: fx, y: fy), via: via, end: CGPoint(x: tx, y: ty),
            durationMs: durationMs, steps: steps, button: button, modifiers: modifiers)
    }

    private func drag(_ gesture: WindowGesture, in window: ComputerWindow, turn: UUID) async throws -> JSONValue {
        lastCaptureID[window.id] = nil
        if !gesture.via.isEmpty {
            guard let beginStroke, let size = captureSizes[window.id], size.width > 0, size.height > 0 else {
                throw ToolError("A continuous drag needs a current window screenshot and pointer support.")
            }
            let samples = try gesture.samples(in: size)
            try await confirmSensitive("drag", [:], in: window, turn: turn)
            guard try await prepareInput(window, .foreground) == .foreground else { throw DesktopBlock.needsForeground }
            try await validateCapture(window, turn: turn)
            try await validateDelivery(window, turn: turn)
            let press: PointerContact
            do {
                press = try beginStroke(window, size, gesture.start)
            } catch DesktopBlock.changed {
                // Beginning throws only before the pen goes down, so nothing is drawn twice.
                try await validateCapture(window, turn: turn)
                try await validateDelivery(window, turn: turn)
                press = try beginStroke(window, size, gesture.start)
            }
            recordInteraction()
            contact = press
            defer {
                press.release()
                if contact === press { contact = nil }
            }
            let duration = gesture.durationMs ?? min(760, max(144, samples.count * 6))
            let interval = max(Duration.milliseconds(3), Duration.milliseconds(duration) / samples.count)
            var due = ContinuousClock.now
            var checkAt = ContinuousClock.now + .milliseconds(50)
            for point in samples {
                due = max(.now, due + interval)
                try await Task.sleep(until: due, clock: .continuous)
                guard self.turn == turn else { throw CancellationError() }
                if ContinuousClock.now >= checkAt {
                    try await validateDelivery(window, turn: turn)
                    checkAt = .now + .milliseconds(50)
                }
                try Task.checkCancellation()
                try press.move(to: point)
            }
            return "unverifiable"
        }
        var input = window.target
        input["from_x"] = .number(gesture.start.x)
        input["from_y"] = .number(gesture.start.y)
        input["to_x"] = .number(gesture.end.x)
        input["to_y"] = .number(gesture.end.y)
        input["button"] = .string(gesture.button)
        if !gesture.modifiers.isEmpty { input["modifier"] = .array(gesture.modifiers.map(JSONValue.string)) }
        input["duration_ms"] = .number(Double(gesture.durationMs ?? (activeTool == .batch ? 160 : 200)))
        input["steps"] = .number(Double(gesture.steps))
        input["post_action_wait"] = "none"
        let result = try await send("drag", input, to: window, turn: turn)
        return result["structuredContent"]?["effect"] ?? "unverifiable"
    }

    private func visualFrame(for window: ComputerWindow) async -> Data? {
        guard let turn, !turnPrivateMode, isAutonomous, settings.allows(window.bundleID), let captureFrame,
            let before = try? await validate(window, turn: turn), !before.privateMode,
            (try? await canCapture(window)) == true,
            let beforeFinal = try? await check(turn), !beforeFinal.privateMode, !turnPrivateMode,
            let jpeg = await captureFrame(window), !jpeg.isEmpty,
            let after = try? await validate(window, turn: turn), !after.privateMode,
            (try? await canCapture(window)) == true,
            let afterFinal = try? await check(turn), !afterFinal.privateMode, !turnPrivateMode
        else { return nil }
        return jpeg
    }

    private func gestureChanged(
        _ gesture: WindowGesture, in window: ComputerWindow, before: Data, changes: WindowChanges?
    ) async throws -> Bool {
        guard let size = captureSizes[window.id] else { return false }
        let deadline = ContinuousClock.now + .milliseconds(450)
        var previous = changes?.revision
        repeat {
            if let changes, let previous, ContinuousClock.now < deadline {
                try await changes.wait(after: previous, timeout: deadline - .now)
            }
            previous = changes?.revision
            guard let after = await visualFrame(for: window) else { return false }
            if await WindowPixels.changed(from: before, to: after, for: gesture, size: size) { return true }
        } while changes != nil && ContinuousClock.now < deadline
        return false
    }

    private func visualAttachment(for window: ComputerWindow) async -> JSONValue? {
        guard let turn, var jpeg = await visualFrame(for: window) else { return nil }
        // Points are measured in the driver's own screenshot, so a picture of any other size would put every click off.
        try? await ensureCoordinateContext(for: window, turn: turn)
        guard self.turn == turn else { return nil }
        if let size = captureSizes[window.id], size != WindowPixels.size(of: jpeg) {
            guard let matching = WindowPixels.resized(jpeg, to: size) else { return await postBatchVisual(for: window, turn: turn) }
            jpeg = matching
        }
        let encoded = jpeg.base64EncodedString()
        outputBytes += encoded.utf8.count
        return ["type": "image", "data": .string(encoded), "mimeType": "image/jpeg"]
    }

    private static func batchSteps(_ plan: [JSONValue], limit count: Int) throws -> [JSONValue] {
        let limit = ToolError("Pass 1 to \(count) steps, counting each key separately.")
        guard (1...count).contains(plan.count) else { throw limit }
        var steps: [JSONValue] = []
        for (offset, step) in plan.enumerated() {
            switch step["action"]?.stringValue {
            case "keys":
                guard let keys = step["keys"]?.arrayValue, !keys.isEmpty, keys.count <= count - steps.count,
                    step["modifiers"] == nil else { throw limit }
                for key in keys {
                    guard let name = key.stringValue?.trimmingCharacters(in: .whitespacesAndNewlines),
                        !name.isEmpty, name.count <= 24 else { throw ToolError("Invalid key name.") }
                    steps.append(["action": "key", "key": key])
                }
                continue
            case "focus":
                guard steps.last?["action"] == "verify" else { throw ToolError("Use focus immediately after verify.") }
                if step["url"] != nil {
                    _ = try Website(step)
                } else if step["window_id"] != nil {
                    guard step["app"] == nil, case .number(let n) = step["window_id"], UInt32(exactly: n) != nil
                    else { throw ToolError("Choose a single window ID.") }
                } else if step["app"]?.stringValue?.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty != false {
                    throw ToolError("Pass an app, window ID or website for focus.")
                }
            case "verify":
                let previous = steps.last
                // Asking to verify without saying what, as the last step, asks to see the result, which every batch returns.
                if step["text"] == nil, previous != nil, previous?["action"] != "type", offset == plan.count - 1 { continue }
                let typed = previous?["action"] == "type" && previous?["submit"] != true ? previous?["text"] : nil
                guard let text = (step["text"] ?? typed)?.stringValue, text.count <= 1000,
                    !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
                else { throw ToolError("Pass the expected visible value as text for verify.") }
                if case .object(var fields) = step {
                    fields["text"] = .string(text.trimmingCharacters(in: .whitespacesAndNewlines))
                    steps.append(.object(fields))
                    continue
                }
            case "drag":
                _ = try parseDragInput(step)
            case "key", "type", "click", "click_point", "hover", "menu", "scroll", "wait": break
            default: throw ToolError("Unsupported batch action.")
            }
            steps.append(step)
        }
        guard steps.count <= count else { throw limit }
        return steps
    }

    private func validateInput(_ window: ComputerWindow, turn: UUID) async throws {
        try await validate(window, turn: turn)
        guard try await canDrive(window) else { throw ToolError("Focus changed or the field is protected. Stop here.") }
        try await check(turn)
    }

    private struct BlockingDialog: LocalizedError {
        var errorDescription: String? { "A dialog is blocking the window. Check the result before continuing." }
    }

    private func validateDelivery(_ window: ComputerWindow, turn: UUID) async throws {
        try await validateInput(window, turn: turn)
        if activeTool == .batch || activeTool == .drag, await hasDialog(window) { throw BlockingDialog() }
        guard self.turn == turn else { throw CancellationError() }
    }

    private func checkedInput(
        for action: WindowSnapshot.Action, in state: WindowSnapshot, turn: UUID
    ) async throws -> [String: JSONValue] {
        if desktopRequest?.destination != nil, state.query != nil, action.tool == "type_text" || action.tool == "set_value" {
            let full = try await read(state.window, query: nil)
            try validateDestination(in: full, for: action, turn: turn)
            let current = try await read(state.window, query: state.query)
            try await check(turn)
            return try action.input(in: current)
        }
        try validateDestination(in: state, for: action, turn: turn)
        return try action.input(in: state)
    }

    private func validateDestination(in state: WindowSnapshot, for action: WindowSnapshot.Action? = nil, turn: UUID) throws {
        guard self.turn == turn else { throw CancellationError() }
        guard let name = desktopRequest?.destination, action?.tool != "scroll" else { return }
        if state.conflicts(with: name, clicking: action?.tool == "click" ? action?.element : nil) {
            destinationMismatch = true
            throw ToolError("The destination doesn’t match “\(name)”. Choose the exact name or ask the user. Don’t substitute a similar name.")
        }
    }

    private func send(
        _ tool: String, _ arguments: [String: JSONValue], matching action: WindowSnapshot.Action? = nil, to window: ComputerWindow, turn: UUID
    ) async throws -> JSONValue {
        try await check(turn)
        if action == nil, desktopRequest?.destination != nil, ["click", "press_key", "type_text"].contains(tool) {
            let state = try await read(window, query: nil)
            try await check(turn)
            try validateDestination(in: state, turn: turn)
        }
        try await confirmSensitive(tool, arguments, on: action?.element["role"], in: window, turn: turn)
        let result = try await driver.send(tool, arguments: arguments, to: window, matching: action, prepare: prepareInput) {
            try await validateDelivery(window, turn: turn)
        }
        if self.turn == turn {
            recordInteraction()
            pointed = tool == "click" && action == nil ? window : nil
            if tool == "type_text" || tool == "set_value", let action, action.element["subrole"] != "AXSearchField" {
                activity = .textEntry
            }
            if action != nil { destinationMismatch = false }
        }
        return result
    }

    private func validateDraft(
        _ action: WindowSnapshot.Action, expected: JSONValue?, in window: ComputerWindow, turn: UUID
    ) async throws {
        try await validateInput(window, turn: turn)
        let state = try await read(window, query: action.query)
        guard state.holds(expected, in: action.element) else {
            throw ToolError("Couldn’t verify the draft in the same focused field. No further input was sent.")
        }
        try await validateDelivery(window, turn: turn)
    }

    private func submit(_ action: WindowSnapshot.Action, in window: ComputerWindow, turn: UUID) async throws {
        try await check(turn)
        guard let text = action.parameters["text"] else { throw WindowSnapshot.stale }
        var key = window.target
        key["key"] = "return"
        key["post_action_wait"] = "none"
        try await confirmSensitive("press_key", key, in: window, turn: turn)
        _ = try await driver.send("press_key", arguments: key, to: window, prepare: prepareInput) {
            try await validateDraft(action, expected: text, in: window, turn: turn)
        }
    }

    /// Types text whose line breaks must not send it. `type` puts in the first line, and the rest follows where that left the cursor.
    private func typeLines(
        _ input: [String: JSONValue], in window: ComputerWindow, turn: UUID, type: ([String: JSONValue]) async throws -> JSONValue
    ) async throws -> JSONValue {
        guard window.sendsOnReturn, let text = input["text"]?.stringValue, text.contains(where: \.isNewline) else { return try await type(input) }
        let lines = text.drop(while: \.isNewline).split(omittingEmptySubsequences: false, whereSeparator: \.isNewline).map(String.init)
        guard let start = lines.first, !start.isEmpty else { throw ToolError("type step requires non-empty text.") }
        var first = input
        first["text"] = .string(start)
        let result = try await type(first)
        for line in lines.dropFirst() {
            var lineBreak = window.target
            lineBreak["key"] = "return"
            lineBreak["modifiers"] = ["shift"]
            lineBreak["post_action_wait"] = "none"
            _ = try await send("press_key", lineBreak, to: window, turn: turn)
            guard !line.isEmpty else { continue }
            var next = window.target
            next["text"] = .string(line)
            next["literal"] = true
            next["post_action_wait"] = "none"
            _ = try await send("type_text", next, to: window, turn: turn)
        }
        return result
    }

    private func deliverTypeText(
        _ action: WindowSnapshot.Action, window: ComputerWindow, input: [String: JSONValue], turn: UUID
    ) async throws -> JSONValue {
        try await typeLines(input, in: window, turn: turn) { try await deliverTypeText(action, window: window, line: $0, turn: turn) }
    }

    private func deliverTypeText(
        _ action: WindowSnapshot.Action, window: ComputerWindow, line input: [String: JSONValue], turn: UUID
    ) async throws -> JSONValue {
        do {
            return try await send("type_text", input, matching: action, to: window, turn: turn)
        } catch let error as InputRefusal {
            guard isAutonomous, case .keyboardFocus = error, let text = input["text"] else { throw error }
            let state = try await read(window, query: action.query)
            var click = try action.input(in: state)
            click["text"] = nil
            click["literal"] = nil
            _ = try await send("click", click, matching: action, to: window, turn: turn)
            try await Task.sleep(for: .milliseconds(90))
            try await check(turn)
            var fallback = window.target
            fallback["text"] = text
            fallback["literal"] = true
            fallback["post_action_wait"] = "none"
            let result = try await driver.send("type_text", arguments: fallback, to: window, prepare: prepareInput) {
                try await validateDraft(action, expected: action.element["value"], in: window, turn: turn)
            }
            if self.turn == turn, action.element["subrole"] != "AXSearchField" { activity = .textEntry }
            return result
        }
    }

    private func findEditableField(in window: ComputerWindow, matching query: String?) async throws -> (WindowSnapshot, Int) {
        let initial = try await read(window, query: query)
        let initialMatch = initial.findElementIndex(matching: query, textInputOnly: true)
        if let idx = initialMatch, !(query == nil && initial.truncated && !initial.isPrimaryTextInput(at: idx)) {
            return (initial, idx)
        }
        if let query {
            let full = try await read(window, query: nil)
            if let idx = full.findElementIndex(matching: query, textInputOnly: true) {
                return (full, idx)
            }
            if full.truncated {
                let inputs = try await read(window, query: WindowSnapshot.textInputQuery)
                if let idx = inputs.findElementIndex(matching: query, textInputOnly: true) {
                    return (inputs, idx)
                }
            }
            throw ToolError("Couldn't find an editable text field matching “\(query)” in \(window.displayName).")
        }
        if initial.truncated {
            let inputs = try await read(window, query: WindowSnapshot.textInputQuery)
            if let idx = inputs.findElementIndex(matching: nil, textInputOnly: true) {
                return (inputs, idx)
            }
        }
        if let idx = initialMatch {
            return (initial, idx)
        }
        throw ToolError("Couldn't find an editable text field in \(window.displayName). If you can see one, click into it at its point and type again without a query.")
    }

    private func read(
        _ window: ComputerWindow, query: String?, since: String? = nil, previous: WindowSnapshot? = nil
    ) async throws -> WindowSnapshot {
        if window.isTerminal, try await !canCapture(window) { throw DesktopBlock.password }
        let prior = (previous ?? snapshot).flatMap { $0.window == window ? $0 : nil }
        return try await driver.read(window, query: query, maxElements: 400, since: window.isTerminal ? nil : since, previous: prior)
    }

    private func screenshot(of window: ComputerWindow) async throws -> JSONValue {
        let (data, captureID) = try await capture(window, maxDimension: 1440, quality: 78)
        guard data.utf8.count < 4_000_000 else { throw Self.captureFailed }
        captureSizes[window.id] = Data(base64Encoded: data).flatMap(WindowPixels.size) ?? .zero
        if let captureID, !captureID.isEmpty { lastCaptureID[window.id] = captureID }
        return ["type": "image", "mimeType": "image/jpeg", "data": .string(data)]
    }

    private static let captureFailed = ToolError("Couldn't capture that window. Check Screen Recording in Settings › Mac Control.")

    /// A `maxDimension` of 0 keeps the window's own resolution.
    private func capture(_ window: ComputerWindow, maxDimension: Int, quality: Int) async throws -> (data: String, id: String?) {
        var arguments = window.target
        arguments["include_accessibility_tree"] = false
        arguments["include_screenshot"] = true
        arguments["max_image_dimension"] = .number(Double(maxDimension))
        arguments["screenshot_format"] = "jpeg"
        arguments["screenshot_quality"] = .number(Double(quality))
        let result = try await driver.call("get_window_state", arguments: arguments)
        let state = result["structuredContent"]
        guard state?["pid"] == arguments["pid"], state?["window_id"] == arguments["window_id"],
            state?["screenshot_frame_valid"] == true,
            let image = result["content"]?.arrayValue?.first(where: { $0["type"] == "image" }),
            image["mimeType"] == "image/jpeg", let data = image["data"]?.stringValue, !data.isEmpty
        else { throw Self.captureFailed }
        return (data, state?["capture_id"]?.stringValue)
    }
}
