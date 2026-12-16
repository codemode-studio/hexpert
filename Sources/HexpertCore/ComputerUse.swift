import Foundation

package struct ComputerWindow: Equatable, Sendable {
    package let id: UInt32
    package let pid: Int32
    package let bundleID: String
    let app: String
    let title: String
    let isElectron: Bool

    package init(id: UInt32, pid: Int32, bundleID: String, app: String, title: String, isElectron: Bool = false) {
        self.id = id
        self.pid = pid
        self.bundleID = bundleID
        self.app = app
        self.title = title
        self.isElectron = isElectron
    }

    var target: [String: JSONValue] { ["pid": .number(Double(pid)), "window_id": .number(Double(id))] }

    var displayName: String {
        let shortTitle = title.split(whereSeparator: \.isWhitespace).joined(separator: " ")
        if shortTitle.isEmpty || shortTitle == app { return app }
        return "“\(shortTitle.prefix(90))\(shortTitle.count > 90 ? "…" : "")” (\(app))"
    }

    var summary: JSONValue {
        ["window_id": .number(Double(id)), "app": .string(app), "title": .string(String(title.prefix(160)))]
    }
}

/// Only an active user request can access the windows and single-use controls discovered during that request.
@MainActor package final class ComputerUse {
    private let store: ConfigStore
    private let settings: ComputerUseSettings
    private let provider: AgentSpec
    private let limitedProviders: Set<String>
    private let windows: (_ screenshot: Bool) async throws -> [ComputerWindow]
    private let approve: (ApprovalRequest) async -> Bool
    package var highlight: ((ComputerWindow, CGRect) throws -> Void)?
    package var inputActive: (Bool) -> Void = { _ in }
    package private(set) var outputBytes = 0
    private let driver: any WindowDriver
    private var listener: LocalListener?
    private let token = UUID().uuidString
    private var turn: UUID?
    private var requestID: String?
    private var focused: Task<ComputerWindow?, Never>?
    private var busy = false
    private var reader: ComputerWindow?
    private var listed: [ComputerWindow] = []
    private var snapshot: WindowSnapshot?

    package convenience init(
        config: OverlayConfig, limitedProviders: Set<String>, executable: URL, windows: @escaping (Bool) async throws -> [ComputerWindow],
        approve: @escaping (ApprovalRequest) async -> Bool
    ) throws {
        try self.init(store: .standard, config: config, limitedProviders: limitedProviders, driver: CuaDriver(executable: executable), windows: windows, approve: approve)
    }

    init(
        store: ConfigStore, config: OverlayConfig, limitedProviders: Set<String> = [], driver: any WindowDriver,
        windows: @escaping (Bool) async throws -> [ComputerWindow], approve: @escaping (ApprovalRequest) async -> Bool
    ) throws {
        guard let provider = config.assistantAgent(skipping: limitedProviders) else { throw ToolError("Choose a provider to use Computer Use.") }
        self.store = store
        self.provider = provider
        self.limitedProviders = limitedProviders
        settings = config.computerUse
        self.driver = driver
        self.windows = windows
        self.approve = approve
        let path = FileManager.default.temporaryDirectory.appending(path: "hc-\(UUID().uuidString.prefix(12)).sock").path
        listener = try LocalListener(path: path) { [weak self, token] line in
            let request = try JSONDecoder().decode(ComputerMCP.Request.self, from: line)
            guard let self, request.token == token else { throw ToolError("This Computer Use session has ended.") }
            return try await self.call(request.tool, arguments: request.arguments)
        }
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
        inputActive(false)
        busy = false
        listed = []
        snapshot = nil
        stopDriver()
    }

    private func stopDriver() {
        reader = nil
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
        guard turn == id, config.setupComplete, config.assistantAgent(skipping: limitedProviders) == provider, config.computerUse == settings else {
            throw ToolError("The request ended or assistant settings changed.")
        }
        return config
    }

    private func allowedWindows(turn: UUID, screenshot: Bool = false) async throws -> (windows: [ComputerWindow], config: OverlayConfig) {
        let candidates = try await windows(screenshot)
        let config = try await check(turn)
        let allowed = candidates.filter { settings.allowedApps.contains($0.bundleID) && ComputerUseSettings.canAdd($0.bundleID) }
        return (allowed, config)
    }

    @discardableResult private func validate(_ window: ComputerWindow, turn: UUID, screenshot: Bool = false) async throws -> OverlayConfig {
        let allowed = try await allowedWindows(turn: turn, screenshot: screenshot)
        guard allowed.windows.contains(window) else {
            throw ToolError("The window changed. List the allowed windows again.")
        }
        return allowed.config
    }

    private func target(_ id: JSONValue?, turn: UUID, screenshot: Bool) async throws -> ComputerWindow {
        if id == nil, !screenshot, let window = await focused?.value {
            try await validate(window, turn: turn)
            return window
        }
        guard case .number(let number) = id, let id = UInt32(exactly: number),
            let original = listed.first(where: { $0.id == id }),
            let window = try await allowedWindows(turn: turn, screenshot: screenshot).windows.first(where: {
                $0.id == id && $0.pid == original.pid && $0.bundleID == original.bundleID
            })
        else { throw ToolError("Choose an open window from computer_windows.") }
        return window
    }

    private func startReader(_ window: ComputerWindow, turn: UUID) async throws {
        guard reader != window || !driver.isRunning else { return }
        stopDriver()
        try await driver.start(window: window, input: nil, showCursor: false)
        try await validate(window, turn: turn)
        reader = window
    }

    private func call(_ tool: ComputerMCP.Tool, arguments: JSONValue) async throws -> JSONValue {
        guard let turn, arguments["request"]?.stringValue == requestID, !busy, ComputerMCP.Tool.enabled(in: settings).contains(tool) else {
            throw ToolError("Computer Use needs an active assistant request and one action at a time.")
        }
        busy = true
        var keepReader = false
        defer {
            if self.turn == turn {
                if !keepReader { stopDriver() }
                busy = false
            }
        }
        try await check(turn)
        switch tool {
        case .windows:
            listed = try await allowedWindows(turn: turn).windows
            if let reader { keepReader = listed.contains(reader) }
            return .array(listed.map(\.summary))
        case .read, .screenshot:
            let window = try await target(arguments["window_id"], turn: turn, screenshot: tool == .screenshot)
            snapshot = nil
            if tool == .screenshot {
                stopDriver()
                let request = ApprovalRequest(
                    summary: "Share a screenshot of \(window.displayName) with your assistant provider?", verb: "Share", requestID: requestID)
                guard await approve(request) else { throw ToolError("Screenshot declined. Stop here.") }
                try await validate(window, turn: turn, screenshot: true)
                try await driver.start(window: window, input: nil, showCursor: false)
                try await validate(window, turn: turn, screenshot: true)
                let image = try await screenshot(of: window)
                try await validate(window, turn: turn, screenshot: true)
                outputBytes += image["data"]?.stringValue?.utf8.count ?? 0
                return image
            }
            let query = arguments["query"]?.stringValue
            guard (query?.count ?? 0) <= 256 else { throw ToolError("Use a shorter search query.") }
            try await startReader(window, turn: turn)
            let state = try await read(window, query: query)
            try await validate(window, turn: turn)
            snapshot = state
            keepReader = true
            let result = state.result
            outputBytes += result["tree"]?.stringValue?.utf8.count ?? 0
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
            stopDriver()
            guard let snapshot, arguments["snapshot"]?.stringValue == snapshot.id else { throw WindowSnapshot.stale }
            self.snapshot = nil
            let action = try snapshot.action(tool, arguments: arguments)
            try await validate(snapshot.window, turn: turn)
            let request = ApprovalRequest(summary: action.approval.summary, verb: action.approval.verb, requestID: requestID)
            guard await approve(request) else { throw ToolError("Action declined. Stop here.") }
            try await check(turn)
            let config = try await validate(snapshot.window, turn: turn)
            // Cua's cursor window uses NSWindowSharingReadOnly, even when its host hides from sharing.
            let showCursor = settings.showCursor && !config.hideFromSharing
            try await driver.start(window: snapshot.window, input: action.tool, showCursor: showCursor)
            try await validate(snapshot.window, turn: turn)
            let fresh = try await read(snapshot.window, query: snapshot.query)
            let input = try action.input(in: fresh)
            try await validate(snapshot.window, turn: turn)
            // Watch for manual takeover only while input is being delivered, not during post-approval setup.
            inputActive(true)
            defer { if self.turn == turn { inputActive(false) } }
            let result = try await driver.call(action.tool, arguments: input)
            try await check(turn)
            return [
                "effect": result["structuredContent"]?["effect"] ?? "unverifiable",
                "next": "Read the window again to verify the result. Do not blindly repeat an action.",
            ]
        }
    }

    private func read(_ window: ComputerWindow, query: String?) async throws -> WindowSnapshot {
        var arguments = window.target
        arguments["include_screenshot"] = false
        arguments["tree_format"] = "both"
        arguments["max_elements"] = 300
        if let query { arguments["query"] = .string(query) }
        let result = try await driver.call("get_window_state", arguments: arguments)
        return try WindowSnapshot(window: window, query: query, state: result["structuredContent"])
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
        return ["type": "image", "mimeType": "image/jpeg", "data": .string(data)]
    }
}
