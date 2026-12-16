import Foundation
import Testing

@testable import HexpertCore

@MainActor final class ComputerUseTests {
    let folder = FileManager.default.temporaryDirectory.appending(path: "computer-\(UUID())")
    var store: ConfigStore { ConfigStore(url: folder.appending(path: "config.json")) }
    private let driver = TestDriver()
    private let window = ComputerWindow(id: 16, pid: 72, bundleID: "example.Editor", app: "Editor", title: "Outline", isElectron: true)

    deinit { try? FileManager.default.removeItem(at: folder) }

    private func session(interactive: Bool = true, approve: @escaping (ApprovalRequest) -> Bool) throws -> (ComputerUse, ComputerMCP) {
        var config = OverlayConfig.defaults(name: "Test")
        config.setupComplete = true
        config.computerUse.enabled = true
        config.computerUse.allowInteraction = interactive
        config.computerUse.allowedApps = [window.bundleID]
        try store.save(config)
        let other = ComputerWindow(id: 27, pid: 99, bundleID: "example.Private", app: "Private", title: "Confidential")
        let host = try ComputerUse(
            store: store, config: config, driver: driver, windows: { [window] _ in [other, window] }, approve: approve)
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
}

@MainActor private final class TestDriver: WindowDriver {
    var beforeRead: (() async -> Void)?
    var isRunning = false
    var starts = 0
    var label = "Save"
    var destination = "https://example.org/doc"
    var draft: String?
    var lastTool: String?
    var cursor: Bool?
    var inputs: [JSONValue] = []
    var captures = 0
    private var input: String?

    func start(window: ComputerWindow, input: String?, showCursor: Bool) {
        #expect(window.id == 16 && window.pid == 72)
        #expect(!isRunning)
        isRunning = true
        starts += 1
        self.input = input
        if input != nil { cursor = showCursor }
    }

    func call(_ tool: String, arguments: [String: JSONValue]) async throws -> JSONValue {
        #expect(isRunning)
        if let beforeRead {
            self.beforeRead = nil
            await beforeRead()
        }
        if tool != "get_window_state" {
            #expect(tool == input)
            lastTool = tool
            inputs.append(.object(arguments))
            return ["structuredContent": ["effect": "confirmed"]]
        }
        if arguments["include_screenshot"] == true {
            captures += 1
            return [
                "structuredContent": ["pid": 72, "window_id": 16, "screenshot_frame_valid": true],
                "content": [["type": "image", "mimeType": "image/jpeg", "data": .string(String(repeating: "A", count: 256_000))]],
            ]
        }
        #expect(arguments["include_screenshot"] == false)
        var editor: [String: JSONValue] = [
            "element_index": 8, "role": "AXTextArea", "in_web_content": true, "description": "Message",
            "placeholder": "Write a message", "element_token": input == nil ? "old:8" : "fresh:8",
        ]
        editor["value"] = draft.map(JSONValue.string)
        return [
            "structuredContent": [
                "pid": 72, "window_id": 16, "tree_markdown": "- [4] Save",
                "elements": [
                    [
                        "element_index": 4, "role": "AXButton", "label": .string(label), "element_token": input == nil ? "old:4" : "fresh:4",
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
        input = nil
    }
}
