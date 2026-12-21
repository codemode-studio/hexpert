import Foundation
import Testing

@testable import HexpertCore

@MainActor final class ComputerUseTests {
    let folder = FileManager.default.temporaryDirectory.appending(path: "computer-\(UUID())")
    var store: ConfigStore { ConfigStore(url: folder.appending(path: "config.json")) }
    private let driver = TestDriver()
    private let window = ComputerWindow(id: 16, pid: 72, bundleID: "example.Editor", app: "Editor", title: "Outline", isElectron: true)

    deinit { try? FileManager.default.removeItem(at: folder) }

    private func session(
        interactive: Bool = true, autonomy: ComputerUseSettings.Autonomy = .supervised,
        listing: (() -> [ComputerWindow])? = nil,
        openApp: ((String) async throws -> String?)? = nil,
        approve: @escaping (ApprovalRequest) -> Bool
    ) throws -> (ComputerUse, ComputerMCP) {
        var config = OverlayConfig.defaults(name: "Test")
        config.setupComplete = true
        config.computerUse.enabled = true
        config.computerUse.autonomy = autonomy
        config.computerUse.allowInteraction = interactive
        config.computerUse.allowedApps = autonomy == .supervised ? [window.bundleID] : []
        try store.save(config)
        let other = ComputerWindow(id: 27, pid: 99, bundleID: "example.Private", app: "Private", title: "Confidential")
        let passwords = ComputerWindow(id: 33, pid: 105, bundleID: "com.apple.Passwords", app: "Passwords", title: "Vault")
        let host = try ComputerUse(
            store: store, config: config, driver: driver,
            windows: { [window] _ in listing?() ?? [other, window, passwords] },
            openApp: openApp,
            approve: approve)
        let server = ComputerMCP(version: "test", store: store, environment: host.environment)
        return (host, server)
    }

    private func read(_ server: ComputerMCP) async throws -> JSONValue {
        let windows = try await server.call("computer_windows", arguments: [:])
        #expect(windows == [window.summary])
        let read = try await server.call("computer_read", arguments: ["window_id": 16])
        return try #require(read?["snapshot"])
    }

    @Test func `a read-only request can point to a current control without a screenshot, click, or arbitrary coordinates`() async throws {
        let (host, server) = try session(interactive: false) { _ in
            Issue.record("Guidance must not request input")
            return false
        }
        defer { host.stop() }
        var frames: [CGRect] = []
        host.highlight = { [window] target, frame in
            #expect(target == window)
            frames.append(frame)
        }
        host.beginTurn(focused: Task { window })
        let focused = try await server.call("computer_read", arguments: [:])
        let snapshot = try #require(focused?["snapshot"])
        let args: JSONValue = ["snapshot": snapshot, "element": 4, "x": 612, "y": 930]
        await #expect(throws: ToolError.self) { try await server.call("computer_click", arguments: args) }
        #expect(try await server.call("computer_highlight", arguments: args) == "Highlighted.")
        await #expect(throws: ToolError.self) { try await server.call("computer_highlight", arguments: args) }
        let changed = try await read(server)
        driver.label = "Delete"
        await #expect(throws: ToolError.self) {
            try await server.call("computer_highlight", arguments: ["snapshot": changed, "element": 4])
        }
        let secure = try await read(server)
        await #expect(throws: ToolError.self) {
            try await server.call("computer_highlight", arguments: ["snapshot": secure, "element": 5])
        }
        host.beginTurn()
        await #expect(throws: ToolError.self) { try await server.call("computer_read", arguments: [:]) }
        #expect(frames == [CGRect(x: -90, y: 84, width: 72, height: 24)])
        #expect(driver.inputs.isEmpty && driver.captures == 0)
    }

    @Test func `a cancelled read cannot block the next request or close its driver`() async throws {
        let (host, server) = try session { _ in true }
        defer { host.stop() }
        host.beginTurn()
        let (started, signal) = AsyncStream<Void>.makeStream()
        let (resume, release) = AsyncStream<Void>.makeStream()
        driver.beforeRead = {
            signal.finish()
            for await _ in resume {}
        }
        let old = Task { try await read(server) }
        for await _ in started {}
        defer { release.finish() }
        host.beginTurn()
        let fresh = try await read(server)
        release.finish()
        await #expect(throws: ToolError.self) { try await old.value }
        #expect(driver.isRunning)
        _ = try await server.call("computer_click", arguments: ["snapshot": fresh, "element": 4])
        #expect(driver.inputs.count == 1)
        #expect(!driver.isRunning)
    }

    @Test func `only reads of the same window in a single request share a read-only helper`() async throws {
        let (host, server) = try session { _ in true }
        defer { host.stop() }
        host.beginTurn()
        _ = try await read(server)
        let next = try await read(server)
        #expect(driver.starts == 1)
        _ = try await server.call("computer_click", arguments: ["snapshot": next, "element": 4])
        #expect(driver.starts == 2)
        #expect(!driver.isRunning)
        _ = try await read(server)
        #expect(driver.starts == 3)
        host.endTurn()
        #expect(!driver.isRunning)
    }

    @Test func `only an authenticated assistant turn can read an allowed window and use a control once`() async throws {
        var approvals: [ApprovalRequest] = []
        let (host, server) = try session { approvals.append($0); return true }
        defer { host.stop() }
        await #expect(throws: ToolError.self) { try await server.call("computer_windows", arguments: [:]) }
        host.beginTurn()
        var environment = host.environment
        environment[ComputerMCP.tokenKey] = "wrong"
        let other = ComputerMCP(version: "test", store: store, environment: environment)
        await #expect(throws: ToolError.self) { try await other.call("computer_windows", arguments: [:]) }
        await #expect(throws: ToolError.self) { try await server.call("computer_read", arguments: ["window_id": 16]) }
        await #expect(throws: ToolError.self) { try await server.call("computer_windows", arguments: ["request": "earlier"]) }
        let snapshot = try await read(server)
        await #expect(throws: ToolError.self) { try await server.call("computer_read", arguments: ["window_id": 27]) }
        let arguments: JSONValue = ["snapshot": snapshot, "element": 4, "pid": 99, "delivery_mode": "foreground", "x": 20]
        let result = try await server.call("computer_click", arguments: arguments)
        #expect(result?["effect"] == "confirmed")
        #expect(approvals == [ApprovalRequest(summary: "Click “Save” in “Outline” (Editor)?", verb: "Click")])
        #expect(driver.cursor == false)
        #expect(driver.inputs.count == 1)
        #expect(driver.inputs.first == [
            "pid": 72, "window_id": 16, "element_token": "fresh:4", "delivery_mode": "background", "post_action_wait": "none",
        ])
        await #expect(throws: ToolError.self) { try await server.call("computer_click", arguments: arguments) }
        let original = try store.load()
        var changed = original
        changed.assistant = AgentSpec.codex.id
        try store.save(changed)
        await #expect(throws: ToolError.self) { try await server.call("computer_windows", arguments: [:]) }
        host.endTurn()
        try store.save(original)
        await #expect(throws: ToolError.self) { try await server.call("computer_windows", arguments: [:]) }
        #expect(approvals.count == 1)
    }

    @Test func `a link with the same label but a different destination cannot reuse approval`() async throws {
        let (host, server) = try session { [driver] _ in
            driver.destination = "https://example.org/other"
            return true
        }
        defer { host.stop() }
        host.beginTurn()
        let snapshot = try await read(server)
        await #expect(throws: ToolError.self) {
            try await server.call("computer_click", arguments: ["snapshot": snapshot, "element": 7])
        }
        #expect(driver.inputs.isEmpty)
    }

    @Test func `a changed control or revoked access while the user decides prevents input`() async throws {
        var revoke = false
        let (host, server) = try session { [store, driver] _ in
            if revoke {
                try? store.save(.defaults(name: "Test"))
            } else {
                driver.label = "Delete"
            }
            return true
        }
        defer { host.stop() }
        host.beginTurn()
        let initial = try await read(server)
        await #expect(throws: ToolError.self) {
            try await server.call("computer_click", arguments: ["snapshot": initial, "element": 4])
        }
        revoke = true
        let fresh = try await read(server)
        await #expect(throws: ToolError.self) {
            try await server.call("computer_click", arguments: ["snapshot": fresh, "element": 4])
        }
        #expect(server.tools.isEmpty)
        #expect(driver.inputs.isEmpty)
    }

    @Test func `password fields and declined actions never get input or capture an image`() async throws {
        var requests: [ApprovalRequest] = []
        let (host, server) = try session { requests.append($0); return false }
        defer { host.stop() }
        host.beginTurn()
        let password = try await read(server)
        await #expect(throws: ToolError.self) {
            try await server.call("computer_type", arguments: ["snapshot": password, "element": 5, "text": "private"])
        }
        let field = try await read(server)
        await #expect(throws: ToolError.self) {
            try await server.call("computer_type", arguments: ["snapshot": field, "element": 6, "text": "Draft"])
        }
        await #expect(throws: ToolError.self) { try await server.call("computer_screenshot", arguments: ["window_id": 16]) }
        #expect(requests.map(\.verb) == ["Type", "Share"])
        #expect(requests.first?.summary.contains("Draft") == true)
        #expect(driver.inputs.isEmpty)
        #expect(driver.captures == 0)
    }

    @Test func `background typing fills an empty web editor without replacing a draft`() async throws {
        var requests: [ApprovalRequest] = []
        let (host, server) = try session { [driver] request in
            requests.append(request)
            if requests.count == 2 { driver.draft = "User started typing" }
            return true
        }
        defer { host.stop() }
        host.beginTurn()
        func typeDraft() async throws {
            let snapshot = try await read(server)
            _ = try await server.call("computer_type", arguments: ["snapshot": snapshot, "element": 8, "text": "For review"])
        }
        try await typeDraft()
        #expect(requests.first?.summary == "Type “For review” into “Message” in “Outline” (Editor)?")
        #expect(driver.lastTool == "set_value")
        #expect(driver.inputs.first == [
            "pid": 72, "window_id": 16, "element_token": "fresh:8", "value": "For review", "post_action_wait": "none",
        ])
        await #expect(throws: ToolError.self) { try await typeDraft() }
        await #expect(throws: ToolError.self) { try await typeDraft() }
        #expect(requests.count == 2)
        #expect(driver.inputs.count == 1)
    }

    @Test func `an approved screenshot travels intact as an MCP image even above the socket buffer size`() async throws {
        let (host, server) = try session { $0.verb == "Share" }
        defer { host.stop() }
        host.beginTurn()
        _ = try await server.call("computer_windows", arguments: [:])
        let result = try await server.result(for: "tools/call", params: ["name": "computer_screenshot", "arguments": ["window_id": 16]])
        let content = result["content"]?.arrayValue
        #expect(content?.count == 1)
        #expect(content?.first?["type"] == "image")
        #expect(content?.first?["mimeType"] == "image/jpeg")
        #expect(content?.first?["data"]?.stringValue?.count == 256_000)
        #expect(driver.captures == 1)
        #expect(host.outputBytes == 256_000)
    }

    @Test func `autonomous mode drives non-protected apps hands-free on one warm driver while blocking passwords and security apps`() async throws {
        var openedApps: [String] = []
        let (host, server) = try session(
            interactive: true, autonomy: .autonomous,
            openApp: { openedApps.append($0); return $0 == "Private Editor" ? "example.Editor" : nil }
        ) { _ in
            Issue.record("Autonomous mode must not prompt for approval")
            return false
        }
        defer { host.stop() }
        host.beginTurn()

        // Lists all non-protected windows (even with allowedApps empty), still excluding Passwords.
        let windows = try await server.call("computer_windows", arguments: [:])?.arrayValue
        #expect(windows?.count == 2)
        #expect(windows?.contains(where: { $0["app"] == "Passwords" }) == false)

        // App launching via computer_focus works hands-free.
        _ = try await server.call("computer_focus", arguments: ["app": "Chrome"])
        #expect(openedApps == ["Chrome"])

        // Multi-step sequence on window 16 reuses ONE warm driver across screenshot, clickPoint, key, hotkey, drag, and read+click.
        _ = try await server.result(for: "tools/call", params: ["name": "computer_screenshot", "arguments": ["window_id": 16]])
        _ = try await server.call("computer_click_point", arguments: ["window_id": 16, "x": 140, "y": 220])
        _ = try await server.call("computer_key", arguments: ["window_id": 16, "key": "return"])
        _ = try await server.call("computer_key", arguments: ["window_id": 16, "key": "enter", "modifiers": ["cmd"]])
        _ = try await server.call("computer_drag", arguments: ["window_id": 16, "from_x": 10, "from_y": 20, "to_x": 100, "to_y": 120])
        let read = try await server.call("computer_read", arguments: ["window_id": 16])
        let snapshot = try #require(read?["snapshot"])
        _ = try await server.call("computer_click", arguments: ["snapshot": snapshot, "element": 4])

        #expect(driver.starts == 1)
        #expect(driver.isRunning)
        #expect(driver.captures == 1)
        #expect(driver.inputs.count == 5)
        #expect(driver.inputs[0]["capture_id"] == "cap-1")
        #expect(driver.inputs[1]["key"] == "return")
        #expect(driver.inputs[2]["keys"] == ["cmd", "enter"])
        #expect(driver.inputs[3]["to_x"] == 100)
        #expect(driver.inputs[3]["delivery_mode"] == "foreground")
        #expect([driver.inputs[0], driver.inputs[1], driver.inputs[2], driver.inputs[4]].allSatisfy { $0["delivery_mode"] == "background" })

        // Password fields are STILL strictly blocked even in autonomous mode.
        let secureRead = try await server.call("computer_read", arguments: ["window_id": 16])
        let secureSnapshot = try #require(secureRead?["snapshot"])
        await #expect(throws: ToolError.self) {
            try await server.call("computer_type", arguments: ["snapshot": secureSnapshot, "element": 5, "text": "secret"])
        }

        // Batch tool runs multi-step click + type(submit:true) in one call while still blocking password fields.
        let batchResult = try await server.call("computer_batch", arguments: [
            "window_id": 16,
            "steps": [
                ["action": "click", "query": "Save"],
                ["action": "type", "query": "Message", "text": "Hello from batch", "submit": true],
            ],
        ])
        #expect(batchResult?["completed"] == 2)
        #expect(driver.inputs.contains(where: { $0["text"] == "Hello from batch" }))
        #expect(driver.inputs.contains(where: { $0["key"] == "return" }))
        let freshSnap = try #require(batchResult?["snapshot"])
        await #expect(throws: ToolError.self) {
            try await server.call("computer_batch", arguments: [
                "window_id": 16,
                "snapshot": freshSnap,
                "steps": [["action": "type", "element": 5, "text": "secret"]],
            ])
        }

        let focused = try await server.call("computer_focus", arguments: ["app": "Private Editor"])
        #expect(focused?["focused"]?["window_id"] == 16)
        host.endTurn()
        #expect(!driver.isRunning)
    }

    @Test func `clicking a thread counts as done when the window then shows that thread's name`() throws {
        let window = ComputerWindow(id: 16, pid: 72, bundleID: "com.t3tools.t3code", app: "T3 Code", title: "T3 Code")
        func snapshot(_ elements: [JSONValue]) throws -> WindowSnapshot {
            try WindowSnapshot(window: window, query: nil, state: ["pid": 72, "window_id": 16, "tree_markdown": "-", "elements": .array(elements)])
        }
        let row: JSONValue = ["element_index": 4, "role": "AXButton", "label": "Hexpert, hexpert", "element_token": "t:4"]
        let before = try snapshot([row, ["element_index": 9, "role": "AXHeading", "label": "Release notes"]])
        let opened = try snapshot([row, ["element_index": 9, "role": "AXHeading", "label": "Hexpert"]])
        #expect(opened.changedControl(row, since: before))
        #expect(!before.changedControl(row, since: before))

        let send: JSONValue = ["element_index": 7, "role": "AXButton", "description": "Submit message", "element_token": "t:7"]
        let titled = try snapshot([["element_index": 0, "role": "AXWindow", "title": "hexpert / Hexpert"], row, send])
        let elsewhere = try snapshot([["element_index": 0, "role": "AXWindow", "title": "hexpert / Release notes"], row, send])
        #expect(titled.changedControl(row, since: elsewhere))
        #expect(titled.changedControl(row, since: titled))
        #expect(!titled.changedControl(send, since: titled))
        let ok: JSONValue = ["element_index": 8, "role": "AXButton", "title": "Book", "element_token": "t:8"]
        let bookmarks = try snapshot([["element_index": 0, "role": "AXWindow", "title": "Bookmarks"], ok])
        #expect(!bookmarks.changedControl(ok, since: bookmarks))
    }

    @Test func `controls beside the focused field come first, so a long sidebar can't crowd out its Send button`() throws {
        let window = ComputerWindow(id: 16, pid: 72, bundleID: "com.t3tools.t3code", app: "T3 Code", title: "T3 Code")
        let sidebar: [JSONValue] = (2..<40).map {
            ["element_index": .number(Double($0)), "role": "AXButton", "title": .string("Thread \($0)"), "frame": ["x": 10, "y": .number(Double($0 * 24)), "w": 260, "h": 22]]
        }
        let snapshot = try WindowSnapshot(window: window, query: nil, state: [
            "pid": 72, "window_id": 16, "tree_markdown": "-",
            "elements": .array(sidebar + [
                ["element_index": 51, "role": "AXTextArea", "label": "Message", "frame": ["x": 680, "y": 1050, "w": 710, "h": 54]],
                ["element_index": 52, "role": "AXButton", "description": "Submit message", "frame": ["x": 1362, "y": 1108, "w": 32, "h": 32]],
            ]),
        ])
        #expect(snapshot.clickableControls().first?.index == 2)
        #expect(snapshot.clickableControls(near: CGRect(x: 680, y: 1050, width: 710, height: 54)).prefix(2).map(\.index) == [51, 52])
    }

    @Test func textInputFallbackPrefersTextAreaOverToolbarComboBox() throws {
        let window = ComputerWindow(id: 16, pid: 72, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled")
        let snapshot = try WindowSnapshot(window: window, query: nil, state: [
            "pid": 72, "window_id": 16, "tree_markdown": "- [1] First Text View\n- [26] font size",
            "elements": [
                ["element_index": 1, "role": "AXTextArea", "label": "First Text View", "element_token": "t:1", "frame": ["x": 0, "y": 80, "w": 580, "h": 380]],
                ["element_index": 26, "role": "AXComboBox", "label": "font size", "element_token": "t:26", "frame": ["x": 500, "y": 20, "w": 52, "h": 22]],
            ],
        ])
        #expect(snapshot.findElementIndex(matching: nil, textInputOnly: true) == 1)
    }

    @Test func `prioritize puts each app's focused or main window first without disturbing cross-app order or injecting off-screen windows`() {
        let chrome = ComputerWindow(id: 10, pid: 50, bundleID: "com.google.Chrome", app: "Google Chrome", title: "Docs")
        let untitled1 = ComputerWindow(id: 200, pid: 72, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled")
        let untitled2 = ComputerWindow(id: 201, pid: 72, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled 2")
        let safari = ComputerWindow(id: 30, pid: 60, bundleID: "com.apple.Safari", app: "Safari", title: "Search")
        let untitled3 = ComputerWindow(id: 202, pid: 72, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled 3")

        // Focused (202) then main (201) come ahead of 200 inside TextEdit's own z-order slots while Chrome and Safari keep theirs.
        let ordered = ComputerWindow.prioritize(
            [chrome, untitled1, untitled2, safari, untitled3],
            preferredIDsByPID: [72: [202, 201]])
        #expect(ordered.map(\.id) == [10, 202, 201, 30, 200])

        // An off-screen / other-Space window ID not in the visible list is ignored, preserving on-screen front-to-back order.
        let untouched = ComputerWindow.prioritize(
            [chrome, untitled3, untitled2],
            preferredIDsByPID: [72: [999]])
        #expect(untouched.map(\.id) == [10, 202, 201])
    }

    @Test func `focus and batch prefer the captured focused window and frontmost window when an app has multiple windows`() async throws {
        var config = OverlayConfig.defaults(name: "Test")
        config.setupComplete = true
        config.computerUse.enabled = true
        config.computerUse.autonomy = .autonomous
        config.computerUse.allowInteraction = true
        try store.save(config)

        let untitled2 = ComputerWindow(id: 201, pid: 72, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled 2")
        let untitled3 = ComputerWindow(id: 202, pid: 72, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled 3")
        let stickyNotes = ComputerWindow(id: 301, pid: 80, bundleID: "example.StickyNotes", app: "Sticky Notes", title: "Memo")
        let notes = ComputerWindow(id: 302, pid: 81, bundleID: "com.apple.Notes", app: "Notes", title: "Daily")
        var currentWindows = [untitled2, untitled3, stickyNotes, notes]

        driver.expectedWindowID = nil
        let host = try ComputerUse(
            store: store, config: config, driver: driver,
            windows: { _ in currentWindows },
            openApp: { _ in nil },
            approve: { _ in true })
        defer { host.stop() }
        let server = ComputerMCP(version: "test", store: store, environment: host.environment)

        // When focused already captured Untitled 3, computer_focus(app:) and computer_batch(app:) target Untitled 3 even if Untitled 2 is listed first.
        host.beginTurn(focused: Task { untitled3 })
        let focusedResult = try await server.call("computer_focus", arguments: ["app": "TextEdit"])
        #expect(focusedResult?["focused"]?["window_id"] == 202)
        #expect(driver.startedWindows.last?.id == 202)

        _ = try await server.call("computer_batch", arguments: [
            "app": "TextEdit",
            "steps": [["action": "type", "query": "Message", "text": "Hello in 3"]],
        ])
        #expect(driver.inputs.last?["window_id"] == 202)

        // Explicitly focusing Untitled 2 updates the active target for subsequent same-app calls.
        _ = try await server.call("computer_focus", arguments: ["window_id": 201])
        #expect(driver.inputs.last?["window_id"] == 201)
        _ = try await server.call("computer_batch", arguments: [
            "app": "TextEdit",
            "steps": [["action": "type", "query": "Message", "text": "Hello in 2"]],
        ])
        #expect(driver.inputs.last?["window_id"] == 201)

        // Without a prior focused window for TextEdit, frontmost-first order wins (Untitled 3 first) and exact app name beats substring match.
        currentWindows = [untitled3, untitled2, stickyNotes, notes]
        host.beginTurn(focused: Task { notes })
        let frontTextEdit = try await server.call("computer_focus", arguments: ["app": "TextEdit"])
        #expect(frontTextEdit?["focused"]?["window_id"] == 202)

        let exactNotes = try await server.call("computer_focus", arguments: ["app": "Notes"])
        #expect(exactNotes?["focused"]?["window_id"] == 302)
    }

    @Test func `a local plan requires autonomy and an exact app and stops at unverified output without a provider`() async throws {
        let engine = try makeDecisionEngine()
        defer { Task { await engine.stop() } }
        let plan = try #require(DesktopPlan([
            "appId": "com.apple.calculator", "intent": "transfer", "argument": "3+4", "destination": "com.apple.TextEdit",
        ]))
        var config = OverlayConfig.defaults(name: "Test")
        config.agents = []
        config.setupComplete = true
        config.computerUse.enabled = true
        var opened: [String] = []
        var visible = [ComputerWindow(id: 16, pid: 72, bundleID: "example.Other", app: plan.app, title: "Calculator")]
        var leftoverExpression: String?
        var openingWindow: ComputerWindow?
        func calculatorDisplay(after keys: [String], from leftover: String) -> String {
            var expression = leftover, entry = "", cleared = false
            for key in keys {
                if key == "escape" {
                    if cleared { expression = "" } else { entry = "" }
                    cleared = true
                    continue
                }
                cleared = false
                switch key {
                case "+": expression += entry + "+"; entry = ""
                case "=": entry = String((expression + entry).split(separator: "+").compactMap { Int($0) }.reduce(0, +)); expression = ""
                default: entry += key
                }
            }
            return expression + entry
        }
        func makeHost() throws -> ComputerUse {
            try ComputerUse(store: store, config: config, driver: driver, localPlan: plan,
                windows: { [driver] _ in
                    if let leftoverExpression, visible.first?.bundleID == plan.app {
                        driver.draft = calculatorDisplay(after: driver.inputs.compactMap { $0["key"]?.stringValue }, from: leftoverExpression)
                    }
                    if driver.inputs.last?["text"] == "7" { driver.draft = "7" }
                    defer {
                        if visible.isEmpty, let opening = openingWindow {
                            visible = [opening]
                            openingWindow = nil
                        }
                    }
                    return visible
                }, openApp: { [driver] app in
                    opened.append(app)
                    if app == plan.destination {
                        visible = [ComputerWindow(id: 17, pid: 73, bundleID: app, app: "TextEdit", title: "Previous")]
                        driver.draft = ""
                    }
                    return nil
                }, approve: { _ in false })
        }
        #expect(throws: ToolError.self) { try makeHost() }
        config.computerUse.autonomy = .autonomous
        try store.save(config)
        let host = try makeHost()
        defer { host.stop() }
        #expect(host.environment.isEmpty)
        await #expect(throws: ToolError.self) { try await host.runLocalPlan(engine: engine) }
        #expect(driver.inputs.isEmpty)
        visible = [ComputerWindow(id: 16, pid: 72, bundleID: plan.app, app: "Calculator", title: "Calculator")]
        opened.removeAll()
        driver.draft = "17"
        await #expect(throws: ToolError.self) { try await host.runLocalPlan(engine: engine) }
        #expect(opened.isEmpty)
        #expect(driver.inputs.compactMap { $0["key"]?.stringValue } == ["escape", "escape", "3", "+", "4", "="])
        #expect(!driver.isRunning)
        driver.inputs.removeAll()
        driver.expectedWindowID = nil
        leftoverExpression = "1+"
        // TextEdit's launch Open panel closes on Cmd+N before the new document is listed.
        driver.onHotkey = {
            visible = []
            openingWindow = ComputerWindow(id: 18, pid: 73, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled")
        }
        opened.removeAll()
        _ = try await host.runLocalPlan(engine: engine)
        #expect(opened == [plan.destination])
        #expect(driver.inputs.last?["window_id"] == 18)
        #expect(driver.inputs.last?["text"] == "7")
        opened.removeAll()
        config.localRouting = false
        try store.save(config)
        await #expect(throws: ToolError.self) { try await host.runLocalPlan(engine: engine) }
        #expect(opened.isEmpty)
    }

    @Test func `a batch verifies the current output before switching apps and never replays an input`() async throws {
        var opened: [String] = []
        let (host, server) = try session(autonomy: .autonomous, openApp: { app in
            opened.append(app)
            return nil
        }) { _ in false }
        defer { host.stop() }
        driver.drafts[27] = "Existing draft"
        driver.expectedWindowID = nil
        driver.draft = "124"
        let plan: JSONValue = ["steps": [
            ["action": "key", "key": "return"],
            ["action": "verify", "text": "24"],
            ["action": "focus", "app": "Private"],
            ["action": "type", "text": "24 attendees"],
        ]]
        host.beginTurn(focused: Task { window })
        let miss = try await server.call("computer_batch", arguments: plan)
        #expect(miss?["status"] == "needs_recovery")
        #expect(miss?["completed"] == 1)
        #expect(opened.isEmpty)
        #expect(driver.inputs.count == 1)

        host.beginTurn(focused: Task { window })
        driver.inputs.removeAll()
        driver.draft = "24"
        let occupied = try await server.call("computer_batch", arguments: plan)
        #expect(occupied?["status"] == "needs_recovery")
        #expect(driver.inputs.map { $0["window_id"] } == [16])

        host.beginTurn(focused: Task { window })
        driver.inputs.removeAll()
        opened.removeAll()
        driver.draft = "24"
        driver.drafts[27] = ""
        let success = try await server.call("computer_batch", arguments: plan)
        #expect(success?["completed"] == 4)
        #expect(opened.isEmpty)
        #expect(driver.inputs.map { $0["window_id"] } == [16, 27])
    }

    @Test func `a transiently missing target gets one more look without replaying input or following another window`() async throws {
        let other = ComputerWindow(id: 17, pid: window.pid, bundleID: window.bundleID, app: window.app, title: "Other")
        var missing = 1
        let (host, server) = try session(autonomy: .autonomous, listing: { [window] in
            guard missing > 0 else { return [window] }
            missing -= 1
            return [other]
        }) { _ in false }
        defer { host.stop() }
        host.beginTurn(focused: Task { window })
        _ = try await server.call("computer_key", arguments: ["key": "down"])
        #expect(driver.inputs.map { $0["window_id"] } == [16])
        missing = 2
        await #expect(throws: ToolError.self) {
            try await server.call("computer_key", arguments: ["key": "return"])
        }
        #expect(missing == 0)
        #expect(driver.inputs.count == 1)
    }

    @Test func `submit stops on takeover or a different draft between typing and Return`() async throws {
        let (host, server) = try session(autonomy: .autonomous) { _ in false }
        defer { host.stop() }
        host.beginTurn(focused: Task { window })
        host.canDrive = { [driver] _ in driver.inputs.isEmpty }
        let state = try await server.call("computer_read", arguments: [:])
        let snapshot = try #require(state?["snapshot"])
        await #expect(throws: ToolError.self) {
            try await server.call("computer_type", arguments: [
                "snapshot": snapshot, "element": 8, "text": "Draft", "submit": true,
            ])
        }
        #expect(driver.inputs.count == 1)
        #expect(driver.inputs.first?["text"] == "Draft")

        host.beginTurn(focused: Task { window })
        host.canDrive = { _ in true }
        driver.inputs.removeAll()
        driver.draft = "A different draft"
        await #expect(throws: ToolError.self) {
            try await server.call("computer_batch", arguments: ["steps": [
                ["action": "type", "text": "Draft", "submit": true],
            ]])
        }
        #expect(driver.inputs.count == 1)
        #expect(driver.inputs.first?["text"] == "Draft")
    }

    @Test func `only a refused background route can ask for a foreground action`() async throws {
        let native = ComputerWindow(id: 16, pid: 72, bundleID: "example.Editor", app: "Editor", title: "Outline")
        let (host, server) = try session(autonomy: .autonomous, listing: { [native] }) { _ in false }
        defer { host.stop() }
        host.beginTurn(focused: Task { native })
        var requirements: [InputDelivery.Requirement] = []
        host.prepareInput = { _, requirement in
            requirements.append(requirement)
            return requirement == .ask ? .foreground : .background
        }
        let plan: JSONValue = ["steps": [["action": "type", "text": "Draft"]]]
        for isError in [true, false] {
            driver.typeReply = ["isError": .bool(isError), "structuredContent": ["code": "background_unavailable", "effect": "partial"]]
            await #expect(throws: ToolError.self) { try await server.call("computer_batch", arguments: plan) }
            #expect(requirements == [.window])
            #expect(driver.inputs.isEmpty)
            requirements.removeAll()
        }
        driver.typeReply = ["isError": true, "structuredContent": ["code": "background_unavailable", "effect": "refused"]]
        _ = try await server.call("computer_batch", arguments: plan)
        #expect(requirements == [.window, .ask])
        #expect(driver.inputs.map { $0["delivery_mode"] } == ["foreground"])
    }

    @Test func `a control changed while waiting for the foreground cannot reuse the old click`() async throws {
        let (host, server) = try session(autonomy: .autonomous) { _ in false }
        defer { host.stop() }
        host.beginTurn(focused: Task { window })
        let state = try await server.call("computer_read", arguments: [:])
        let snapshot = try #require(state?["snapshot"])
        host.prepareInput = { [driver] _, _ in
            driver.label = "Delete"
            return .foreground
        }
        await #expect(throws: ToolError.self) {
            try await server.call("computer_click", arguments: ["snapshot": snapshot, "element": 4])
        }
        #expect(driver.inputs.isEmpty)
    }

    @Test func `an ambiguous driver failure can never authorize a second typing attempt`() async throws {
        let (host, server) = try session(autonomy: .autonomous) { _ in false }
        defer { host.stop() }
        host.beginTurn(focused: Task { window })
        driver.typeError = ToolError("Previous attempt did not acquire keyboard focus; no key was dispatched. Current attempt timed out.")
        await #expect(throws: ToolError.self) {
            try await server.call("computer_batch", arguments: ["steps": [["action": "type", "text": "Only once"]]])
        }
        #expect(driver.inputs.isEmpty)
    }

    @Test func `typing after a focus click stops if the draft changes during foreground approval`() async throws {
        let (host, server) = try session(autonomy: .autonomous) { _ in false }
        defer { host.stop() }
        host.beginTurn(focused: Task { window })
        driver.failNextTypeFocus = true
        host.prepareInput = { [driver] _, _ in
            if driver.lastTool == "click" { driver.draft = "My own draft" }
            return .foreground
        }
        await #expect(throws: ToolError.self) {
            try await server.call("computer_batch", arguments: ["steps": [["action": "type", "text": "Only once"]]])
        }
        #expect(driver.inputs.count == 1)
        #expect(driver.lastTool == "click")
    }

    @Test func `batched keys stop on focus loss and verifying typed text checks the whole value`() async throws {
        let (host, server) = try session(autonomy: .autonomous) { _ in false }
        defer { host.stop() }
        host.beginTurn(focused: Task { window })
        host.canDrive = { [driver] _ in driver.inputs.isEmpty }
        await #expect(throws: ToolError.self) {
            try await server.call("computer_batch", arguments: ["steps": [["action": "keys", "keys": ["down", "return"]]]])
        }
        #expect(driver.inputs.map { $0["key"] } == ["down"])
        host.canDrive = { _ in true }
        let plan: JSONValue = ["steps": [["action": "type", "text": "Item"], ["action": "verify"]]]
        driver.draft = "Item 2"
        let miss = try await server.call("computer_batch", arguments: plan)
        #expect(miss?["status"] == "needs_recovery")
        driver.draft = "Item"
        let success = try await server.call("computer_batch", arguments: plan)
        #expect(success?["verified"] == [1])
    }

    @Test func `a blocked new window never sends text to the previous document`() async throws {
        let (host, server) = try session(autonomy: .autonomous) { _ in false }
        defer { host.stop() }
        host.beginTurn(focused: Task { window })
        let result = try await server.call("computer_batch", arguments: ["steps": [
            ["action": "key", "modifiers": ["cmd"], "key": "n"],
            ["action": "type", "text": "Only for a new window"],
        ]])
        #expect(result?["status"] == "needs_recovery")
        #expect(driver.inputs.count == 1)
    }

    @Test func `a shortcut cannot redirect the remaining steps to an unrelated document`() async throws {
        let replacement = ComputerWindow(id: 17, pid: window.pid, bundleID: window.bundleID, app: window.app, title: "Other")
        var visible = [window]
        let (host, server) = try session(autonomy: .autonomous, listing: { visible }) { _ in false }
        defer { host.stop() }
        driver.expectedWindowID = nil
        driver.onHotkey = { visible = [replacement] }
        host.beginTurn(focused: Task { window })
        await #expect(throws: ToolError.self) {
            try await server.call("computer_batch", arguments: ["steps": [
                ["action": "key", "modifiers": ["cmd"], "key": "="],
                ["action": "key", "key": "return"],
            ]])
        }
        #expect(driver.inputs.map { $0["window_id"] } == [16])
    }

    @Test func `computer_batch follows newly opened window after Cmd+N and Messages is allowed in Computer Use`() async throws {
        #expect(ComputerUseSettings.canAdd("com.apple.MobileSMS"))
        #expect(ComputerUseSettings.canAdd("com.apple.mail"))
        #expect(!ComputerUseSettings.canAdd("com.apple.passwords"))
        #expect(!ComputerUseSettings.canAdd("com.apple.keychainaccess"))

        let oldDoc = ComputerWindow(id: 401, pid: 72, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Old Doc.rtf")
        let newDoc = ComputerWindow(id: 402, pid: 72, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled")
        var currentWindows = [oldDoc]

        var config = OverlayConfig.defaults(name: "Donald")
        config.setupComplete = true
        config.computerUse.enabled = true
        config.computerUse.autonomy = .autonomous
        config.computerUse.allowInteraction = true
        try store.save(config)

        driver.expectedWindowID = nil
        driver.onHotkey = {
            // Simulate Cmd+N opening a brand-new frontmost document window.
            currentWindows = [newDoc, oldDoc]
        }
        let host = try ComputerUse(
            store: store, config: config, driver: driver,
            windows: { _ in currentWindows },
            openApp: { _ in nil },
            approve: { _ in Issue.record("Autonomous batch should not prompt"); return false })
        defer { host.stop() }
        let server = ComputerMCP(version: "test", store: store, environment: host.environment)
        host.beginTurn(focused: Task { oldDoc })

        let batch = try await server.call("computer_batch", arguments: [
            "app": "TextEdit",
            "steps": [
                ["action": "key", "key": "n", "modifiers": ["cmd"]],
                ["action": "type", "query": "Message", "text": "Fresh doc text"],
            ],
        ])
        #expect(batch?["window"]?["window_id"] == 402)
        // Hotkey ran on oldDoc (401), then typing automatically switched to newly created newDoc (402).
        #expect(driver.inputs.count == 2)
        #expect(driver.inputs[0]["window_id"] == 401)
        #expect(driver.inputs[1]["window_id"] == 402)

        driver.inputs.removeAll()
        driver.failNextTypeFocus = true
        _ = try await server.call("computer_batch", arguments: [
            "steps": [["action": "type", "query": "Message", "text": "Draft to Amor"]],
        ])
        #expect(driver.inputs.count == 2)
        #expect(driver.inputs[0]["element_token"] != nil)
        #expect(driver.inputs[1]["element_token"] == nil)
        #expect(driver.inputs[1]["text"] == "Draft to Amor")

        // `computer_read(since: "latest")` accepts cua-driver's `tree_diff` payload and rebases unchanged elements.
        let diffRead = try await server.call("computer_read", arguments: ["window_id": 402, "since": "latest"])
        #expect(diffRead?["tree"]?.stringValue?.contains("no change") == true)
        #expect(diffRead?["snapshot"]?.stringValue != nil)

        // Explicit `query` in computer_batch type never silently falls back to an unrelated field;
        // instead it returns a structured recovery payload with live state and a verification screenshot.
        driver.inputs.removeAll()
        host.captureFrame = { _ in Data([0xFF, 0xD8, 0xFF, 0xD9]) }
        let recovery = try await server.call("computer_batch", arguments: [
            "steps": [["action": "type", "query": "NonexistentToField", "text": "Amor"]],
        ])
        #expect(driver.inputs.isEmpty)
        #expect(recovery?["status"] == "needs_recovery")
        #expect(recovery?["failed_step"] == 0)
        #expect(recovery?["step_error"]?.stringValue?.contains("NonexistentToField") == true)
        #expect(recovery?["tree"]?.stringValue != nil)
        #expect(recovery?["_image"]?["type"] == "image")
        let mcpContent = server.content(for: "computer_batch", output: recovery ?? .null)
        #expect(mcpContent.arrayValue?.count == 2)
        #expect(mcpContent.arrayValue?[0]["type"] == "text")
        #expect(mcpContent.arrayValue?[1]["type"] == "image")

        // When Cmd+N doesn't open a new window, computer_batch attaches verification_warning + live image.
        driver.onHotkey = nil
        let stalledNew = try await server.call("computer_batch", arguments: [
            "steps": [["action": "key", "key": "n", "modifiers": ["cmd"]]],
        ])
        #expect(stalledNew?["verification_warning"]?.stringValue?.contains("No new window") == true)
        #expect(stalledNew?["_image"]?["type"] == "image")

        // Autonomous mode: remembered window_id works in a fresh turn without re-listing, focused screenshot needs no window_id,
        // and computer_read on Electron windows attaches the live frame.
        let electronWin = ComputerWindow(id: 402, pid: 72, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled 2", isElectron: true)
        let passwordsWin = ComputerWindow(id: 33, pid: 105, bundleID: "com.apple.Passwords", app: "Passwords", title: "Vault")
        currentWindows = [electronWin, passwordsWin]
        host.beginTurn(focused: Task { electronWin })
        let directShot = try await server.result(for: "tools/call", params: ["name": "computer_screenshot", "arguments": [:]])
        #expect(directShot["content"]?.arrayValue?.first?["type"] == "image")
        host.beginTurn()
        let rememberedRead = try await server.call("computer_read", arguments: ["window_id": 402])
        #expect(rememberedRead?["snapshot"]?.stringValue != nil)
        #expect(rememberedRead?["_image"]?["type"] == "image")
        let readContent = server.content(for: "computer_read", output: rememberedRead ?? .null)
        #expect(readContent.arrayValue?.count == 2)
        #expect(readContent.arrayValue?[1]["type"] == "image")
        // Protected apps remain strictly blocked even with a direct window_id in autonomous mode.
        await #expect(throws: ToolError.self) {
            try await server.call("computer_read", arguments: ["window_id": 33])
        }

        // Open File dialog: untargeted typing never falls back to AXSearchField, and "new document" prefers AXButton over AXImage.
        let openPanel = ComputerWindow(id: 403, pid: 72, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Open")
        let openSnap = try WindowSnapshot(
            window: openPanel,
            query: nil,
            state: [
                "pid": 72, "window_id": 403, "tree_markdown": "Open dialog",
                "elements": [
                    ["element_index": 31, "role": "AXImage", "label": "New Document", "element_token": "o:31"],
                    ["element_index": 37, "role": "AXTextField", "subrole": "AXSearchField", "label": "Search", "element_token": "o:37"],
                    ["element_index": 39, "role": "AXButton", "label": "New Document", "element_token": "o:39"],
                ],
            ])
        #expect(!openSnap.hasTextArea)
        #expect(openSnap.findElementIndex(matching: nil, textInputOnly: true) == nil)
        #expect(openSnap.findElementIndex(matching: "search", textInputOnly: true) == 37)
        #expect(openSnap.findElementIndex(matching: "new document", textInputOnly: false) == 39)
        let ambiguous = try WindowSnapshot(
            window: openPanel, query: nil,
            state: [
                "pid": 72, "window_id": 403, "tree_markdown": "Two conversations",
                "elements": [
                    ["element_index": 38, "role": "AXTextArea", "label": "Message", "value": ""],
                    ["element_index": 39, "role": "AXTextArea", "label": "Message", "value": ""],
                ],
            ])
        #expect(ambiguous.findElementIndex(matching: nil, textInputOnly: true) == nil)
        #expect(ambiguous.findElementIndex(matching: "Message", textInputOnly: true) == nil)
    }

    @Test func `autonomous batch runs up to 30 canvas, hover, menu, and scroll steps with foreground drags and post-batch visual verification`() async throws {
        let (host, server) = try session(interactive: true, autonomy: .autonomous) { _ in
            Issue.record("Autonomous mode must not prompt for approval")
            return false
        }
        defer { host.stop() }
        host.beginTurn()

        var steps: [JSONValue] = [
            ["action": "click_point", "x": 120, "y": 40, "modifiers": ["shift"]],
            ["action": "click_point", "x": 160, "y": 40, "button": "right", "count": 2],
            ["action": "hover", "x": 200, "y": 200],
            ["action": "menu", "path": ["Edit", "Select All"]],
            ["action": "scroll", "direction": "down", "amount": 8, "x": 400, "y": 300],
        ]
        for i in 0..<8 {
            steps.append([
                "action": "drag",
                "from_x": .number(Double(300 + i * 20)),
                "from_y": .number(Double(250 + i * 10)),
                "to_x": .number(Double(360 + i * 20)),
                "to_y": .number(Double(310 + i * 10)),
                "modifiers": i == 0 ? ["shift"] : [],
                "duration_ms": 120,
                "steps": 10,
            ])
        }
        let batchResult = try await server.call("computer_batch", arguments: ["window_id": 16, "steps": .array(steps)])
        #expect(batchResult?["completed"] == 13)
        #expect(batchResult?["_image"]?["type"] == "image")
        #expect(batchResult?["_image"]?["mimeType"] == "image/jpeg")
        // 1 capture to prime coordinate context on step 0, plus 1 fresh post-batch capture after canvas input.
        #expect(driver.captures == 2)
        #expect(driver.inputs.count == 13)

        // Modified click uses foreground delivery and consumes capture_id atomically; second click_point does not resend consumed capture_id.
        #expect(driver.inputs[0]["delivery_mode"] == "foreground")
        #expect(driver.inputs[0]["modifier"] == ["shift"])
        #expect(driver.inputs[0]["capture_id"] == "cap-1")
        #expect(driver.inputs[1]["delivery_mode"] == "background")
        #expect(driver.inputs[1]["button"] == "right")
        #expect(driver.inputs[1]["count"] == 2)
        #expect(driver.inputs[1]["capture_id"] == nil)

        // Hover sends window target without delivery_mode.
        #expect(driver.inputs[2]["target"] == ["kind": "window", "pid": 72, "window_id": 16])
        #expect(driver.inputs[2]["delivery_mode"] == nil)

        // Menu sends exact path.
        #expect(driver.inputs[3]["path"] == ["Edit", "Select All"])

        // Coordinate scroll passes x, y, and amount.
        #expect(driver.inputs[4]["x"] == 400)
        #expect(driver.inputs[4]["y"] == 300)
        #expect(driver.inputs[4]["amount"] == 8)

        // Drags always run foreground, map modifiers -> modifier, and never pass capture_id.
        #expect(driver.inputs[5]["delivery_mode"] == "foreground")
        #expect(driver.inputs[5]["modifier"] == ["shift"])
        #expect(driver.inputs[5]["duration_ms"] == 120)
        #expect(driver.inputs[5]["steps"] == 10)
        #expect(driver.inputs[5]["capture_id"] == nil)

        // Private Mode suppresses automatic post-batch visual attachment.
        var privateConfig = try store.load()
        privateConfig.privateMode = true
        try store.save(privateConfig)
        let privateBatch = try await server.call("computer_batch", arguments: [
            "window_id": 16,
            "steps": [["action": "drag", "from_x": 10, "from_y": 10, "to_x": 80, "to_y": 80]],
        ])
        #expect(privateBatch?["completed"] == 1)
        #expect(privateBatch?["_image"] == nil)
    }

    @Test func `zoom, hover, menu, window frame, and coordinate scroll enforce approval, schemas, and protected apps`() async throws {
        var approvals: [ApprovalRequest] = []
        let (host, server) = try session(interactive: true, autonomy: .supervised) { req in
            approvals.append(req)
            return true
        }
        defer { host.stop() }
        host.beginTurn()
        _ = try await server.call("computer_windows", arguments: [:])

        let zoomed = try await server.result(
            for: "tools/call",
            params: ["name": "computer_zoom", "arguments": ["window_id": 16, "x1": 10, "y1": 20, "x2": 210, "y2": 180]])
        #expect(zoomed["content"]?.arrayValue?.first?["type"] == "image")
        #expect(zoomed["content"]?.arrayValue?.first?["mimeType"] == "image/jpeg")
        #expect(driver.inputs.last?["x1"] == 10)
        #expect(driver.inputs.last?["delivery_mode"] == nil)

        _ = try await server.call("computer_hover", arguments: ["window_id": 16, "x": 55, "y": 75])
        #expect(driver.lastTool == "move_cursor")
        #expect(driver.inputs.last?["target"] == ["kind": "window", "pid": 72, "window_id": 16])
        #expect(driver.inputs.last?["delivery_mode"] == nil)

        _ = try await server.call("computer_menu", arguments: ["window_id": 16, "path": ["File", "Export As..."]])
        #expect(driver.lastTool == "invoke_menu")
        #expect(driver.inputs.last?["path"] == ["File", "Export As..."])

        _ = try await server.call("computer_window_frame", arguments: ["window_id": 16, "x": 40, "y": 50, "width": 900, "height": 700])
        #expect(driver.lastTool == "set_window_frame")
        #expect(driver.inputs.last?["width"] == 900)
        #expect(driver.inputs.last?["delivery_mode"] == nil)

        _ = try await server.call("computer_scroll", arguments: ["window_id": 16, "direction": "up", "amount": 6, "x": 120, "y": 140])
        #expect(driver.lastTool == "scroll")
        #expect(driver.inputs.last?["x"] == 120)
        #expect(driver.inputs.last?["amount"] == 6)

        _ = try await server.call(
            "computer_click_point",
            arguments: ["window_id": 16, "x": 88, "y": 99, "button": "right", "count": 2, "modifiers": ["cmd"]])
        _ = try await server.call(
            "computer_drag",
            arguments: ["window_id": 16, "from_x": 10, "from_y": 20, "to_x": 110, "to_y": 120, "button": "middle", "modifiers": ["shift"]])

        #expect(approvals.map(\.verb) == ["Share", "Hover", "Choose", "Resize", "Scroll", "Click", "Drag"])
        #expect(approvals[1].summary.contains("Capture"))
        #expect(approvals[4].summary.contains("Capture"))
        #expect(approvals[5].summary.contains("cmd+right-double-click (88, 99)"))
        #expect(approvals[6].summary.contains("shift+middle-drag from (10, 20) to (110, 120)"))

        // Huge finite coordinates are rejected cleanly without trapping Int(x).
        for (name, args) in [
            ("computer_click_point", JSONValue.object(["window_id": 16, "x": .number(1e30), "y": 10])),
            ("computer_hover", JSONValue.object(["window_id": 16, "x": 10, "y": .number(1e30)])),
            ("computer_scroll", JSONValue.object(["window_id": 16, "direction": "down", "x": .number(1e30), "y": 10])),
            ("computer_zoom", JSONValue.object(["window_id": 16, "x1": 0, "y1": 0, "x2": .number(1e30), "y2": 100])),
            ("computer_window_frame", JSONValue.object(["window_id": 16, "x": .number(1e30), "y": 0, "width": 500, "height": 500])),
        ] {
            await #expect(throws: ToolError.self) {
                try await server.call(name, arguments: args)
            }
        }

        // Protected apps remain strictly blocked on all new tools.
        for (name, args) in [
            ("computer_zoom", JSONValue.object(["window_id": 33, "x1": 0, "y1": 0, "x2": 100, "y2": 100])),
            ("computer_hover", JSONValue.object(["window_id": 33, "x": 10, "y": 10])),
            ("computer_menu", JSONValue.object(["window_id": 33, "path": ["File", "Close"]])),
            ("computer_window_frame", JSONValue.object(["window_id": 33, "x": 0, "y": 0, "width": 500, "height": 500])),
        ] {
            await #expect(throws: ToolError.self) {
                try await server.call(name, arguments: args)
            }
        }

        // Every ComputerMCP tool activity label maps back to the .computerUse channel.
        for tool in ComputerMCP.Tool.allCases {
            let label = ToolActivity.label(for: tool.rawValue)
            #expect(ToolActivity.channel(forActivity: label) == .computerUse)
        }
    }

    @Test func `protected focus, private turn lock, and foreground click retry strip capture_id`() async throws {
        // 1. Read-only zoom enforces protected focus check even when allowInteraction is false.
        let (roHost, roServer) = try session(interactive: false, autonomy: .autonomous) { _ in true }
        defer { roHost.stop() }
        roHost.canCapture = { _ in false }
        roHost.beginTurn()
        await #expect(throws: ToolError.self) {
            try await roServer.call("computer_zoom", arguments: ["window_id": 16, "x1": 0, "y1": 0, "x2": 100, "y2": 100])
        }
        #expect(driver.captures == 0)

        // 2. Post-batch visual skips capture if the final click_point focused a password field.
        let (host, server) = try session(interactive: true, autonomy: .autonomous) { _ in true }
        defer { host.stop() }
        var blockNextCapture = false
        host.canCapture = { _ in !blockNextCapture }
        host.prepareInput = { _, _ in .foreground }
        host.beginTurn()
        driver.onClick = { blockNextCapture = true }
        let guarded = try await server.call("computer_batch", arguments: [
            "window_id": 16,
            "steps": [["action": "click_point", "x": 50, "y": 50]],
        ])
        driver.onClick = nil
        #expect(guarded?["completed"] == 1)
        #expect(guarded?["_image"] == nil)

        // 3. Turn started in Private Mode never attaches post-batch visuals even if Private Mode is turned off mid-turn.
        blockNextCapture = false
        host.beginTurn(privateMode: true)
        let privateTurnBatch = try await server.call("computer_batch", arguments: [
            "window_id": 16,
            "steps": [["action": "drag", "from_x": 10, "from_y": 10, "to_x": 60, "to_y": 60]],
        ])
        #expect(privateTurnBatch?["completed"] == 1)
        #expect(privateTurnBatch?["_image"] == nil)

        // 4. Foreground retry on backgroundUnavailable strips consumed capture_id.
        driver.inputs.removeAll()
        host.prepareInput = { _, requirement in requirement == .window ? .background : .foreground }
        host.beginTurn()
        _ = try await server.result(for: "tools/call", params: ["name": "computer_screenshot", "arguments": ["window_id": 16]])
        driver.failNextBackgroundClick = true
        _ = try await server.call("computer_click_point", arguments: ["window_id": 16, "x": 140, "y": 220])
        #expect(driver.inputs.count == 2)
        #expect(driver.inputs[0]["delivery_mode"] == "background")
        #expect(driver.inputs[0]["capture_id"] == "cap-1")
        #expect(driver.inputs[1]["delivery_mode"] == "foreground")
        #expect(driver.inputs[1]["capture_id"] == nil)

        // 5. Post-batch canvas verification does NOT share a screenshot of a second app after focus switch.
        let otherWin = ComputerWindow(id: 27, pid: 72, bundleID: "example.Notes", app: "Notes", title: "Scratch")
        driver.expectedWindowID = nil
        driver.draft = "Ready"
        let (switchHost, switchServer) = try session(
            interactive: true, autonomy: .autonomous,
            listing: { [window, otherWin] in [window, otherWin] },
            openApp: { _ in otherWin.bundleID }
        ) { _ in true }
        defer {
            driver.expectedWindowID = 16
            driver.draft = nil
            switchHost.stop()
        }
        switchHost.prepareInput = { _, _ in .foreground }
        switchHost.beginTurn()
        let switched = try await switchServer.call("computer_batch", arguments: [
            "window_id": 16,
            "steps": [
                ["action": "click_point", "x": 40, "y": 40],
                ["action": "verify", "text": "Ready"],
                ["action": "focus", "app": "Notes"],
            ],
        ])
        #expect(switched?["completed"] == 3)
        #expect(switched?["window"]?["window_id"] == 27)
        #expect(switched?["_image"] == nil)
    }
}

@MainActor private final class TestDriver: WindowDriver {
    var beforeRead: (() async -> Void)?
    var onHotkey: (() -> Void)?
    var onClick: (() -> Void)?
    var failNextBackgroundClick = false
    var failNextTypeFocus = false
    var typeError: ToolError?
    var typeReply: JSONValue?
    var isRunning = false
    var starts = 0
    var expectedWindowID: UInt32? = 16
    var startedWindows: [ComputerWindow] = []
    private var activeWindow = ComputerWindow(id: 16, pid: 72, bundleID: "example.Editor", app: "Editor", title: "Outline")
    var label = "Save"
    var destination = "https://example.org/doc"
    var drafts: [UInt32: String] = [:]
    var draft: String?
    var lastTool: String?
    var cursor: Bool?
    var inputs: [JSONValue] = []
    var captures = 0
    private var allowedInputs: Set<String> = []

    func start(window: ComputerWindow, inputs: [String], showCursor: Bool) {
        if let expectedWindowID {
            #expect(window.id == expectedWindowID && window.pid == 72)
        }
        #expect(!isRunning)
        activeWindow = window
        startedWindows.append(window)
        isRunning = true
        starts += 1
        self.allowedInputs = Set(inputs)
        if !inputs.isEmpty { cursor = showCursor }
    }

    func call(_ tool: String, arguments: [String: JSONValue]) async throws -> JSONValue {
        #expect(isRunning)
        if let beforeRead {
            self.beforeRead = nil
            await beforeRead()
        }
        if tool != "get_window_state" {
            #expect(allowedInputs.contains(tool))
            if tool == "type_text", let typeError {
                self.typeError = nil
                throw typeError
            }
            if tool == "type_text", let typeReply {
                self.typeReply = nil
                return try CuaDriver.checkedResult(typeReply, tool: tool)
            }
            if tool == "type_text", failNextTypeFocus {
                failNextTypeFocus = false
                return try CuaDriver.checkedResult([
                    "isError": true, "structuredContent": [
                        "effect": "refused", "message": "the addressed element did not acquire keyboard focus; no key was dispatched",
                    ],
                ], tool: tool)
            }
            lastTool = tool
            inputs.append(.object(arguments))
            if tool == "click", failNextBackgroundClick, arguments["delivery_mode"] == "background" {
                failNextBackgroundClick = false
                return try CuaDriver.checkedResult([
                    "isError": true,
                    "structuredContent": ["effect": "refused", "code": "background_unavailable", "message": "needs foreground"],
                ], tool: tool)
            }
            if tool == "click" { onClick?() }
            if tool == "zoom" {
                return [
                    "structuredContent": [
                        "pid": .number(Double(activeWindow.pid)), "window_id": .number(Double(activeWindow.id)),
                    ],
                    "content": [["type": "image", "mimeType": "image/jpeg", "data": .string(String(repeating: "Z", count: 8_192))]],
                ]
            }
            if tool == "hotkey" { onHotkey?() }
            return ["structuredContent": ["effect": "confirmed"]]
        }
        if arguments["include_screenshot"] == true {
            captures += 1
            return [
                "structuredContent": [
                    "pid": .number(Double(activeWindow.pid)), "window_id": .number(Double(activeWindow.id)),
                    "screenshot_frame_valid": true, "capture_id": "cap-1",
                ],
                "content": [["type": "image", "mimeType": "image/jpeg", "data": .string(String(repeating: "A", count: 256_000))]],
            ]
        }
        #expect(arguments["include_screenshot"] == false)
        if arguments["since"] != nil {
            return [
                "structuredContent": [
                    "pid": .number(Double(activeWindow.pid)),
                    "window_id": .number(Double(activeWindow.id)),
                    "snapshot_id": "s00000002",
                    "since_status": "no_change",
                    "elements_complete": false,
                    "elements": [],
                    "tree_diff": "no change since s00000001. Rows and indices are as before; use snapshot_id s00000002 in element_tokens (s00000002:N).",
                ]
            ]
        }
        var editor: [String: JSONValue] = [
            "element_index": 8, "role": "AXTextArea", "in_web_content": true, "description": "Message",
            "placeholder": "Write a message", "element_token": allowedInputs.isEmpty ? "old:8" : "fresh:8",
        ]
        editor["value"] = (drafts[activeWindow.id] ?? draft).map(JSONValue.string)
        if lastTool == "type_text", editor["value"] == nil { editor["value"] = inputs.last?["text"] }
        if lastTool == "click" || lastTool == "type_text" { editor["focused"] = true }
        return [
            "structuredContent": [
                "pid": .number(Double(activeWindow.pid)), "window_id": .number(Double(activeWindow.id)), "tree_markdown": "- [4] Save",
                "elements": [
                    [
                        "element_index": 4, "role": "AXButton", "label": .string(label), "element_token": allowedInputs.isEmpty ? "old:4" : "fresh:4",
                        "frame": ["x": -90, "y": 84, "w": 72, "h": 24],
                    ],
                    ["element_index": 5, "role": "AXTextField", "subrole": "AXSecureTextField"],
                    ["element_index": 6, "role": "AXTextField", "label": "Note"],
                    ["element_index": 7, "role": "AXLink", "label": "Read", "url": .string(destination), "element_token": "link:7"],
                    .object(editor),
                ],
            ]
        ]
    }

    func stop() {
        isRunning = false
        allowedInputs = []
    }
}
