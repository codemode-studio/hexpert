import Foundation
import OSLog

package struct ComputerWindow: Equatable, Sendable {
    package let id: UInt32
    package let pid: Int32
    package let bundleID: String
    package let app: String
    package let title: String
    package let isElectron: Bool

    package init(id: UInt32, pid: Int32, bundleID: String, app: String, title: String, isElectron: Bool = false) {
        self.id = id
        self.pid = pid
        self.bundleID = bundleID
        self.app = app
        self.title = title
        self.isElectron = isElectron
    }

    var target: [String: JSONValue] { ["pid": .number(Double(pid)), "window_id": .number(Double(id))] }

    package var displayName: String {
        let shortTitle = title.split(whereSeparator: \.isWhitespace).joined(separator: " ")
        if shortTitle.isEmpty || shortTitle == app { return app }
        return "“\(shortTitle.prefix(90))\(shortTitle.count > 90 ? "…" : "")” (\(app))"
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
    package var highlight: ((ComputerWindow, CGRect) throws -> Void)?
    package var prepareInput: InputDelivery.Prepare = InputDelivery.windowScoped
    package var finishInput: () -> Void = {}
    package var emptyEditor: (ComputerWindow, CGRect) async -> Bool = { _, _ in false }
    package var canDrive: (ComputerWindow) async throws -> Bool = { _ in true }
    package var dismissDialogs: (Int32) -> Bool = { _ in false }
    package var onTrackWindow: (ComputerWindow?) -> WindowChanges? = { _ in nil }
    package var captureFrame: ((ComputerWindow) async -> Data?)?
    package private(set) var outputBytes = 0
    private let driver: any WindowDriver
    private var listener: LocalListener?
    private let token = UUID().uuidString
    private var turn: UUID?
    private var requestID: String?
    private var focused: Task<ComputerWindow?, Never>?
    private var busy = false
    private var reader: ComputerWindow?
    private var driverAutonomous = false
    private var listed: [ComputerWindow] = []
    private var snapshot: WindowSnapshot?
    private var lastCaptureID: [UInt32: String] = [:]

    private static let autonomousInputs = [
        "click", "type_text", "set_value", "scroll", "press_key", "hotkey", "drag", "bring_to_front",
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

    package func beginTurn(requestID: String? = nil, focused: Task<ComputerWindow?, Never>? = nil) {
        endTurn()
        turn = UUID()
        self.requestID = requestID
        self.focused = focused
    }

    package func endTurn() {
        turn = nil
        requestID = nil
        focused?.cancel()
        focused = nil
        if busy { finishInput() }
        busy = false
        listed = []
        snapshot = nil
        lastCaptureID = [:]
        _ = onTrackWindow(nil)
        stopDriver()
    }

    private func stopDriver() {
        reader = nil
        driverAutonomous = false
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
        let active = localPlan == nil ? config.assistantAgent(skipping: limitedProviders) == provider : config.localRouting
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
            throw ToolError("The window changed. List the allowed windows again.")
        }
        return allowed.config
    }

    private func target(_ id: JSONValue?, turn: UUID, screenshot: Bool) async throws -> ComputerWindow {
        if id == nil, let window = await focused?.value {
            try await validate(window, turn: turn, screenshot: screenshot)
            return window
        }
        guard case .number(let number) = id, let id = UInt32(exactly: number) else {
            throw ToolError("Choose an open window from computer_windows.")
        }
        if let original = listed.first(where: { $0.id == id }) {
            try await validate(original, turn: turn, screenshot: screenshot)
            return original
        }
        if let window = await focused?.value, window.id == id {
            try await validate(window, turn: turn, screenshot: screenshot)
            return window
        }
        if isAutonomous {
            let allowed = try await allowedWindows(turn: turn, screenshot: screenshot).windows
            if let matched = allowed.first(where: { $0.id == id }) {
                listed = allowed
                return matched
            }
        }
        throw ToolError("Choose an open window from computer_windows.")
    }

    private func matchWindow(for appName: String, in windows: [ComputerWindow]) async -> ComputerWindow? {
        let trimmed = appName.trimmingCharacters(in: .whitespacesAndNewlines)
        let normalized = trimmed.lowercased().filter { $0.isLetter || $0.isNumber }
        guard !normalized.isEmpty else { return nil }
        let exact = windows.filter { w in
            w.bundleID.caseInsensitiveCompare(trimmed) == .orderedSame
                || w.app.lowercased().filter { $0.isLetter || $0.isNumber } == normalized
        }
        let candidates = exact.isEmpty ? windows.filter { w in
            let candidate = w.app.lowercased().filter { $0.isLetter || $0.isNumber }
            return !candidate.isEmpty && (candidate.contains(normalized) || normalized.contains(candidate))
        } : exact
        guard !candidates.isEmpty else { return nil }
        if let current = await focused?.value,
            let matched = candidates.first(where: { $0.id == current.id && $0.pid == current.pid && $0.bundleID == current.bundleID })
        {
            return matched
        }
        return candidates.first
    }

    private var isAutonomous: Bool { settings.autonomy == .autonomous }

    private func confirm(_ request: ApprovalRequest) async throws -> Bool {
        if isAutonomous { return true }
        return try await approve(request)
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

    private func startInputDriver(_ window: ComputerWindow, tool: String, config: OverlayConfig, turn: UUID) async throws {
        if isAutonomous {
            try await startReader(window, turn: turn)
            return
        }
        stopDriver()
        // Cua's cursor window uses NSWindowSharingReadOnly, even when its host hides from sharing.
        let showCursor = settings.showCursor && !config.hideFromSharing
        try await driver.start(window: window, input: tool, showCursor: showCursor)
        try await validate(window, turn: turn)
    }

    private func call(_ tool: ComputerMCP.Tool, arguments: JSONValue, workflow: LocalWorkflow? = nil) async throws -> JSONValue {
        guard let turn, arguments["request"]?.stringValue == requestID, !busy, ComputerMCP.Tool.enabled(in: settings).contains(tool) else {
            throw ToolError("Computer Use needs an active assistant request and one action at a time.")
        }
        busy = true
        var keepReader = false
        defer {
            if self.turn == turn {
                if !keepReader { stopDriver() }
                finishInput()
                busy = false
            }
        }
        try await check(turn)
        switch tool {
        case .windows:
            if let pending = focused { _ = await pending.value }
            listed = try await allowedWindows(turn: turn).windows
            if let reader { keepReader = listed.contains(reader) }
            return .array(listed.map(\.summary))
        case .focus:
            let query = arguments["query"]?.stringValue
            guard (query?.count ?? 0) <= 256 else { throw ToolError("Use a shorter search query.") }
            if let appName = arguments["app"]?.stringValue, !appName.isEmpty, arguments["window_id"] == nil {
                guard let openApp else { throw ToolError("App launching isn't available here.") }
                if let pending = focused { _ = await pending.value }
                let request = ApprovalRequest(summary: "Open or focus \(appName)?", verb: "Open", requestID: requestID)
                guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
                let bundleID = try await openApp(appName)
                listed = try await allowedWindows(turn: turn).windows
                let matched = await matchWindow(for: bundleID ?? appName, in: listed)
                if let matched { focused = Task { matched } }
                if isAutonomous, let matched {
                    try await validateInput(matched, turn: turn)
                    if dismissDialogs(matched.pid) {
                        try await Task.sleep(for: .milliseconds(160))
                        try await validateInput(matched, turn: turn)
                    }
                    _ = onTrackWindow(matched)
                    try await startReader(matched, turn: turn)
                    let state = try await read(matched, query: query)
                    try await validate(matched, turn: turn)
                    snapshot = state
                    keepReader = true
                    outputBytes += state.diffTree.utf8.count
                    var payload: [String: JSONValue] = [
                        "focused": matched.summary,
                        "snapshot": .string(state.id),
                        "tree": .string(state.diffTree),
                        "windows": .array(listed.map(\.summary)),
                    ]
                    let isOpenPanel = !state.hasTextArea && state.findElementIndex(matching: "new document", textInputOnly: false) != nil
                    if isOpenPanel || state.diffTree.count < 160, let img = await visualAttachment(for: matched) {
                        payload["_image"] = img
                    }
                    return .object(payload)
                }
                return ["focused": .string(appName), "windows": .array(listed.map(\.summary))]
            }
            let window = try await target(arguments["window_id"], turn: turn, screenshot: false)
            let request = ApprovalRequest(summary: "Bring \(window.displayName) to the front?", verb: "Focus", requestID: requestID)
            guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
            let config = try await validate(window, turn: turn)
            try await startInputDriver(window, tool: "bring_to_front", config: config, turn: turn)
            _ = try await driver.send("bring_to_front", arguments: window.target, to: window, prepare: prepareInput) {
                try await validate(window, turn: turn)
            }
            try await check(turn)
            focused = Task { window }
            keepReader = isAutonomous
            if isAutonomous {
                let state = try await read(window, query: query)
                snapshot = state
                outputBytes += state.diffTree.utf8.count
                return ["focused": window.summary, "snapshot": .string(state.id), "tree": .string(state.diffTree)]
            }
            return ["focused": window.summary]
        case .read, .screenshot:
            let window = try await target(arguments["window_id"], turn: turn, screenshot: tool == .screenshot)
            let previous = snapshot
            snapshot = nil
            if tool == .screenshot {
                if !isAutonomous { stopDriver() }
                let request = ApprovalRequest(
                    summary: "Share a screenshot of \(window.displayName) with your assistant provider?", verb: "Share", requestID: requestID)
                guard try await confirm(request) else { throw ToolError("Screenshot declined. Stop here.") }
                try await validate(window, turn: turn, screenshot: true)
                try await startReader(window, turn: turn)
                try await validate(window, turn: turn, screenshot: true)
                let image = try await screenshot(of: window)
                try await validate(window, turn: turn, screenshot: true)
                outputBytes += image["data"]?.stringValue?.utf8.count ?? 0
                keepReader = isAutonomous
                return image
            }
            let query = arguments["query"]?.stringValue
            let since = arguments["since"]?.stringValue
            guard (query?.count ?? 0) <= 256 else { throw ToolError("Use a shorter search query.") }
            _ = onTrackWindow(window)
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
        case .highlight:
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
        case .click, .type, .scroll:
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
                let state = try await read(window, query: nil)
                guard let idx = state.findElementIndex(matching: nil, textInputOnly: true) else {
                    throw ToolError("Couldn't find an editable text field in \(window.displayName).")
                }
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
            try await startInputDriver(activeSnapshot.window, tool: action.tool, config: config, turn: turn)
            let fresh = reuseSnapshot ? activeSnapshot : try await read(activeSnapshot.window, query: activeSnapshot.query)
            let input = try action.input(in: fresh)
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
        case .clickPoint:
            let window = try await target(arguments["window_id"], turn: turn, screenshot: false)
            guard case .number(let x) = arguments["x"], case .number(let y) = arguments["y"], x >= 0, y >= 0 else {
                throw ToolError("Pass non-negative x and y pixel coordinates from the window screenshot.")
            }
            let button = arguments["button"]?.stringValue ?? "left"
            let count: Int = if case .number(let n) = arguments["count"], let i = Int(exactly: n), (1...3).contains(i) { i } else { 1 }
            let request = ApprovalRequest(summary: "Click (\(Int(x)), \(Int(y))) in \(window.displayName)?", verb: "Click", requestID: requestID)
            guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
            let config = try await validate(window, turn: turn)
            try await startInputDriver(window, tool: "click", config: config, turn: turn)
            var input = window.target
            input["x"] = .number(x)
            input["y"] = .number(y)
            input["button"] = .string(button)
            input["count"] = .number(Double(count))
            input["post_action_wait"] = "none"
            if let captureID = lastCaptureID[window.id] { input["capture_id"] = .string(captureID) }
            let result = try await send("click", input, to: window, turn: turn)
            try await check(turn)
            keepReader = isAutonomous
            return ["effect": result["structuredContent"]?["effect"] ?? "unverifiable"]
        case .key:
            let window = try await target(arguments["window_id"], turn: turn, screenshot: false)
            guard let key = arguments["key"]?.stringValue.map({ $0.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() }),
                !key.isEmpty, key.count <= 24
            else { throw ToolError("Pass a key name such as return, escape, tab or a letter.") }
            let modifiers = (arguments["modifiers"]?.arrayValue ?? []).compactMap(\.stringValue)
            let summary = modifiers.isEmpty ? "Press \(key) in \(window.displayName)?" : "Press \((modifiers + [key]).joined(separator: "+")) in \(window.displayName)?"
            let request = ApprovalRequest(summary: summary, verb: "Press", requestID: requestID)
            guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
            let config = try await validate(window, turn: turn)
            let driverTool = modifiers.isEmpty ? "press_key" : "hotkey"
            try await startInputDriver(window, tool: driverTool, config: config, turn: turn)
            var input = window.target
            input["post_action_wait"] = "none"
            if modifiers.isEmpty {
                input["key"] = .string(key)
            } else {
                input["keys"] = .array((modifiers + [key]).map(JSONValue.string))
            }
            let result = try await send(driverTool, input, to: window, turn: turn)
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
        case .drag:
            let window = try await target(arguments["window_id"], turn: turn, screenshot: false)
            guard case .number(let fx) = arguments["from_x"], case .number(let fy) = arguments["from_y"],
                case .number(let tx) = arguments["to_x"], case .number(let ty) = arguments["to_y"]
            else { throw ToolError("Pass from_x, from_y, to_x and to_y pixel coordinates.") }
            let request = ApprovalRequest(summary: "Drag in \(window.displayName)?", verb: "Drag", requestID: requestID)
            guard try await confirm(request) else { throw ToolError("Action declined. Stop here.") }
            let config = try await validate(window, turn: turn)
            try await startInputDriver(window, tool: "drag", config: config, turn: turn)
            var input = window.target
            input["from_x"] = .number(fx)
            input["from_y"] = .number(fy)
            input["to_x"] = .number(tx)
            input["to_y"] = .number(ty)
            let result = try await send("drag", input, to: window, turn: turn)
            try await check(turn)
            keepReader = isAutonomous
            return ["effect": result["structuredContent"]?["effect"] ?? "unverifiable"]
        case .batch:
            guard isAutonomous, let plan = arguments["steps"]?.arrayValue else {
                throw ToolError("Pass the steps in Autonomous mode.")
            }
            let steps = try Self.batchSteps(plan, limit: localPlan == nil ? 10 : DesktopPlan.stepLimit)
            func openWindow(_ appName: String) async throws -> ComputerWindow {
                if let pending = focused { _ = await pending.value }
                listed = try await allowedWindows(turn: turn).windows
                let matches = listed.filter {
                    $0.bundleID == appName || (localPlan == nil && $0.app.caseInsensitiveCompare(appName) == .orderedSame)
                }
                if let current = await matchWindow(for: appName, in: matches), matches.allSatisfy({ $0.bundleID == current.bundleID }) {
                    try await validate(current, turn: turn)
                    focused = Task { current }
                    return current
                }
                guard let openApp else { throw ToolError("App launching isn't available here.") }
                let bundleID = try await openApp(appName)
                listed = try await allowedWindows(turn: turn).windows
                let target = localPlan == nil ? await matchWindow(for: bundleID ?? appName, in: listed) : listed.first { $0.bundleID == appName }
                guard let matched = target else {
                    throw ToolError("Couldn't find an open window for \(appName).")
                }
                try await validateInput(matched, turn: turn)
                if dismissDialogs(matched.pid) {
                    try await Task.sleep(for: .milliseconds(160))
                }
                try await validate(matched, turn: turn)
                focused = Task { matched }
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
            var changes = onTrackWindow(window)
            try await startReader(window, turn: turn)
            var currentSnapshot: WindowSnapshot? =
                if let snap = snapshot, snap.window == window,
                    arguments["snapshot"] == nil || arguments["snapshot"]?.stringValue == snap.id
                { snap } else { nil }
            snapshot = nil
            var completed = 0
            var verified: [JSONValue] = []
            var switchedApp = false
            var typedField: JSONValue?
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
                    changes = onTrackWindow(latest)
                    currentSnapshot = nil
                    try await startReader(window, turn: turn)
                }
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
                throw ToolError("Couldn't find “\(query)” in \(window.displayName).")
            }

            func recoveryPayload(failedStep: Int, message: String) async throws -> JSONValue {
                if localPlan != nil { throw ToolError(message) }
                try await checkInput()
                keepReader = true
                var payload: [String: JSONValue] = [
                    "status": "needs_recovery",
                    "completed": .number(Double(completed)),
                    "failed_step": .number(Double(failedStep)),
                    "step_error": .string(message),
                    "window": window.summary,
                    "verified": .array(verified),
                    "hint": "Inspect the live state. Do not repeat completed steps or any input whose effect is uncertain.",
                ]
                if let full = try? await read(window, query: nil) {
                    try await check(turn)
                    snapshot = full
                    outputBytes += full.diffTree.utf8.count
                    payload["snapshot"] = .string(full.id)
                    payload["tree"] = .string(full.diffTree)
                }
                if let img = await visualAttachment(for: window) {
                    payload["_image"] = img
                }
                try await check(turn)
                return .object(payload)
            }
            for (stepIndex, step) in steps.enumerated() {
                try await check(turn)
                guard let kind = step["action"]?.stringValue else { throw ToolError("Each batch step requires an action.") }
                if kind != "verify" { typedField = nil }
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
                        for delay in [60, 120, 240, 0] {
                            let revision = changes?.revision
                            try await checkInput()
                            let state = try await read(window, query: nil)
                            try await checkInput()
                            if state.hasOutput(expected, named: step["query"]?.stringValue, field: typedField) {
                                verified.append(.number(Double(stepIndex)))
                                currentSnapshot = state
                                matched = true
                                break
                            }
                            guard delay > 0, let changes, let revision else { break }
                            try await changes.wait(after: revision, timeout: .milliseconds(delay))
                        }
                        if !matched {
                            return try await recoveryPayload(failedStep: stepIndex, message: "Expected value not confirmed. No later steps ran.")
                        }
                    case "focus":
                        guard let name = step["app"]?.stringValue else { throw ToolError("Missing app name.") }
                        try await checkInput()
                        let next = try await openWindow(name)
                        currentSnapshot = nil
                        newWindowExpected = false
                        window = next
                        switchedApp = true
                        changes = onTrackWindow(next)
                        try await startReader(next, turn: turn)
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
                        let input = try action.input(in: fresh)
                        try await checkInput()
                        _ = try await send(action.tool, input, matching: action, to: window, turn: turn)
                        currentSnapshot = nil
                        windowMayHaveChanged = true
                    case "click_point":
                        guard case .number(let x) = step["x"], case .number(let y) = step["y"], x >= 0, y >= 0 else {
                            throw ToolError("click_point step requires non-negative x and y.")
                        }
                        var input = window.target
                        input["x"] = .number(x)
                        input["y"] = .number(y)
                        input["post_action_wait"] = "none"
                        if let cid = lastCaptureID[window.id] { input["capture_id"] = .string(cid) }
                        try await checkInput()
                        _ = try await send("click", input, to: window, turn: turn)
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
                            let q = step["query"]?.stringValue
                            let fresh = try await read(window, query: q)
                            if let idx = fresh.findElementIndex(matching: q, textInputOnly: true) {
                                snap = fresh
                                elemIndex = idx
                            } else if let q {
                                let full = try await read(window, query: nil)
                                guard let idx = full.findElementIndex(matching: q, textInputOnly: true) else {
                                    throw ToolError("Couldn't find an editable text field matching “\(q)” in \(window.displayName).")
                                }
                                snap = full
                                elemIndex = idx
                            } else {
                                throw ToolError("Couldn't find an editable text field in \(window.displayName).")
                            }
                        }
                        let action = try snap.action(
                            .type, arguments: ["element": .number(Double(elemIndex)), "text": .string(text)], autonomous: true)
                        let input = try action.input(in: snap)
                        try await checkInput()
                        if localPlan != nil, action.element["role"] != "AXTextArea" {
                            throw ToolError("Couldn’t confirm the document editor. No text was entered.")
                        }
                        if switchedApp || localPlan != nil {
                            let empty: Bool
                            if let value = action.element["value"] {
                                empty = value == ""
                            } else if action.element["role"] == "AXTextArea" {
                                let frame = try snap.highlight(["element": .number(Double(elemIndex))], in: snap)
                                empty = await emptyEditor(window, frame)
                                try await checkInput()
                            } else {
                                empty = false
                            }
                            guard empty else {
                                return try await recoveryPayload(failedStep: stepIndex, message: "Couldn’t confirm an empty editor. No text was entered.")
                            }
                        }
                        if action.tool == "type_text" {
                            _ = try await deliverTypeText(action, window: window, input: input, turn: turn)
                        } else {
                            _ = try await send(action.tool, input, matching: action, to: window, turn: turn)
                        }
                        typedField = step["submit"] == true ? nil : action.element
                        if step["submit"] == true {
                            try await submit(action, in: window, turn: turn)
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
                        let driverTool = modifiers.isEmpty ? "press_key" : "hotkey"
                        var input = window.target
                        input["post_action_wait"] = "none"
                        if modifiers.isEmpty { input["key"] = .string(key) }
                        else { input["keys"] = .array((modifiers + [key]).map(JSONValue.string)) }
                        try await checkInput()
                        do {
                            _ = try await send(driverTool, input, to: window, turn: turn)
                        } catch let error as ToolError where modifiers.isEmpty && key.count == 1 &&
                            error.localizedDescription.hasPrefix("Unknown key name:") {
                            try await checkInput()
                            input["key"] = nil
                            input["text"] = .string(key)
                            input["literal"] = true
                            _ = try await send("type_text", input, to: window, turn: turn)
                        }
                        currentSnapshot = nil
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
                        var input = window.target
                        input["direction"] = .string(direction)
                        input["amount"] = 5
                        input["post_action_wait"] = "none"
                        try await checkInput()
                        _ = try await send("scroll", input, to: window, turn: turn)
                        currentSnapshot = nil
                    default:
                        throw ToolError("Unsupported batch action \(kind).")
                    }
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
            try await syncFrontWindowIfNeeded()
            try await check(turn)
            keepReader = true
            let missedNewWindow = newWindowExpected
            let diffState: WindowSnapshot? = if steps.last?["action"] == "verify" {
                currentSnapshot
            } else {
                try? await read(window, query: nil, since: missedNewWindow ? nil : "latest")
            }
            try await check(turn)
            var out: [String: JSONValue] = [
                "completed": .number(Double(completed)),
                "window": window.summary,
            ]
            if !verified.isEmpty { out["verified"] = .array(verified) }
            if let diffState {
                snapshot = diffState
                outputBytes += diffState.diffTree.utf8.count
                out["snapshot"] = .string(diffState.id)
                out["diff"] = .string(diffState.diffTree)
            }
            if missedNewWindow {
                out["verification_warning"] = "No new window appeared after Cmd+N. Check the live screenshot/tree and retry if a dialog blocked it."
                if let img = await visualAttachment(for: window) {
                    out["_image"] = img
                }
            }
            return .object(out)
        }
    }

    private func visualAttachment(for window: ComputerWindow) async -> JSONValue? {
        guard let turn, isAutonomous, settings.allows(window.bundleID), let captureFrame,
            (try? await validate(window, turn: turn)) != nil,
            let jpeg = await captureFrame(window), !jpeg.isEmpty,
            (try? await validate(window, turn: turn)) != nil
        else { return nil }
        let encoded = jpeg.base64EncodedString()
        outputBytes += encoded.utf8.count
        return ["type": "image", "data": .string(encoded), "mimeType": "image/jpeg"]
    }

    private static func batchSteps(_ plan: [JSONValue], limit count: Int) throws -> [JSONValue] {
        let limit = ToolError("Pass 1 to \(count) steps, counting each key separately.")
        guard (1...count).contains(plan.count) else { throw limit }
        var steps: [JSONValue] = []
        for step in plan {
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
                guard steps.last?["action"] == "verify", let name = step["app"]?.stringValue,
                    !name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
                else { throw ToolError("Use focus with an app name immediately after verify.") }
            case "verify":
                let previous = steps.last
                let typed = previous?["action"] == "type" && previous?["submit"] != true ? previous?["text"] : nil
                guard let text = (step["text"] ?? typed)?.stringValue, text.count <= 1000,
                    !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
                else { throw ToolError("Pass the expected visible value as text for verify.") }
                if case .object(var fields) = step {
                    fields["text"] = .string(text.trimmingCharacters(in: .whitespacesAndNewlines))
                    steps.append(.object(fields))
                    continue
                }
            case "key", "type", "click", "click_point", "scroll", "wait": break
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

    private func send(
        _ tool: String, _ arguments: [String: JSONValue], matching action: WindowSnapshot.Action? = nil, to window: ComputerWindow, turn: UUID
    ) async throws -> JSONValue {
        try await check(turn)
        return try await driver.send(tool, arguments: arguments, to: window, matching: action, prepare: prepareInput) {
            try await validateInput(window, turn: turn)
        }
    }

    private func validateDraft(
        _ action: WindowSnapshot.Action, expected: JSONValue?, in window: ComputerWindow, turn: UUID
    ) async throws {
        try await validateInput(window, turn: turn)
        let state = try await read(window, query: action.query)
        guard let draft = state.editor(matching: action.element), draft["focused"] == true, draft["value"] == expected else {
            throw ToolError("Couldn’t verify the draft in the same focused field. No further input was sent.")
        }
        try await validateInput(window, turn: turn)
    }

    private func submit(_ action: WindowSnapshot.Action, in window: ComputerWindow, turn: UUID) async throws {
        try await check(turn)
        guard let text = action.parameters["text"] else { throw WindowSnapshot.stale }
        var key = window.target
        key["key"] = "return"
        key["post_action_wait"] = "none"
        _ = try await driver.send("press_key", arguments: key, to: window, prepare: prepareInput) {
            try await validateDraft(action, expected: text, in: window, turn: turn)
        }
    }

    private func deliverTypeText(
        _ action: WindowSnapshot.Action, window: ComputerWindow, input: [String: JSONValue], turn: UUID
    ) async throws -> JSONValue {
        do {
            return try await send("type_text", input, matching: action, to: window, turn: turn)
        } catch let error as InputRefusal {
            guard isAutonomous, case .keyboardFocus = error, let text = input["text"] else { throw error }
            let state = try await read(window, query: nil)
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
            return try await driver.send("type_text", arguments: fallback, to: window, prepare: prepareInput) {
                try await validateDraft(action, expected: action.element["value"], in: window, turn: turn)
            }
        }
    }

    private func read(
        _ window: ComputerWindow, query: String?, since: String? = nil, previous: WindowSnapshot? = nil
    ) async throws -> WindowSnapshot {
        let prior = (previous ?? snapshot).flatMap { $0.window == window ? $0 : nil }
        return try await driver.read(window, query: query, maxElements: 150, since: since, previous: prior)
    }

    private func screenshot(of window: ComputerWindow) async throws -> JSONValue {
        var arguments = window.target
        arguments["include_accessibility_tree"] = false
        arguments["include_screenshot"] = true
        arguments["max_dimension"] = 1440
        arguments["screenshot_format"] = "jpeg"
        arguments["screenshot_quality"] = 78
        let result = try await driver.call("get_window_state", arguments: arguments)
        let state = result["structuredContent"]
        guard state?["pid"] == arguments["pid"], state?["window_id"] == arguments["window_id"],
            state?["screenshot_frame_valid"] == true,
            let image = result["content"]?.arrayValue?.first(where: { $0["type"] == "image" }),
            image["mimeType"] == "image/jpeg", let data = image["data"]?.stringValue, !data.isEmpty, data.utf8.count < 4_000_000
        else { throw ToolError("Couldn't capture that window. Check Screen Recording in Settings › Computer Use.") }
        if let cid = state?["capture_id"]?.stringValue, !cid.isEmpty {
            lastCaptureID[window.id] = cid
        }
        return ["type": "image", "mimeType": "image/jpeg", "data": .string(data)]
    }
}
