import CryptoKit
import Darwin
import Foundation
import Testing

@testable import HexpertCore

struct DecisionEngineTests {
    @Test func `parses all local router responses and falls back to delegate on incomplete payloads`() {
        let quit = DecisionResult.parse([
            "action": "quit_app", "appId": "ai.opencode.desktop", "appName": "OpenCode",
            "force": false, "source": "rules", "confidence": .number(1.0), "latencyMs": .number(0.2),
        ])
        #expect(quit.decision == .quitApp(id: "ai.opencode.desktop", name: "OpenCode", force: false))
        #expect(quit.source == "rules")

        let open = DecisionResult.parse([
            "action": "open_app", "appId": "com.spotify.client", "appName": "Spotify",
            "source": "systemone", "confidence": .number(0.94), "latencyMs": .number(148.5),
        ])
        #expect(open.decision == .openApp(id: "com.spotify.client", name: "Spotify"))

        #expect(DecisionResult.parse(["action": "start_recording"]).decision == .startRecording)
        #expect(DecisionResult.parse(["action": "stop_recording"]).decision == .stopRecording)
        #expect(DecisionResult.parse(["action": "ignore"]).decision == .ignore)
        #expect(DecisionResult.parse(["action": "quit_app"]).decision == .delegate)
        #expect(DecisionResult.parse(["action": "delegate"]).decision == .delegate)

        let openInApp = DecisionResult.parse([
            "action": "open_in_app", "appId": "com.t3tools.t3code", "appName": "T3 Code (Nightly)", "target": "unblock",
            "source": "rules", "confidence": .number(1.0), "latencyMs": .number(0.1),
        ])
        #expect(openInApp.decision == .openInApp(id: "com.t3tools.t3code", name: "T3 Code (Nightly)", target: "unblock"))
        #expect(DecisionResult.parse(["action": "click_control", "target": "unblock"]).decision == .clickControl(target: "unblock"))
        #expect(DecisionResult.parse(["action": "scroll_window", "direction": "down"]).decision == .scrollWindow(appID: nil, appName: nil, direction: "down"))
        #expect(DecisionResult.parse([
            "action": "type_in_app", "appId": "com.t3tools.t3code", "appName": "T3 Code (Nightly)",
            "target": "unblock", "text": "hello", "submit": true,
        ]).decision == .typeInApp(appID: "com.t3tools.t3code", appName: "T3 Code (Nightly)", target: "unblock", text: "hello", submit: true))
        #expect(DecisionResult.parse(["action": "open_in_app", "appId": "com.t3tools.t3code", "appName": "T3 Code"]).decision == .delegate)

        let purePlan = DecisionResult.parse([
            "action": "plan",
            "localTask": .array([
                ["step": "open_app", "appId": "com.apple.TextEdit", "appName": "TextEdit"],
                ["step": "hotkey", "key": "n", "modifiers": .array(["cmd"]), "label": "New document"],
                ["step": "type_text", "text": "hello world", "submit": false],
            ]),
            "source": "rules", "confidence": .number(1.0), "latencyMs": .number(0.1),
        ])
        #expect(
            purePlan.decision == .plan(
                localTask: [
                    .openApp(id: "com.apple.TextEdit", name: "TextEdit"),
                    .hotkey(key: "n", modifiers: ["cmd"], label: "New document"),
                    .typeText(target: nil, text: "hello world", submit: false),
                ],
                cloudTask: nil))

        let hybridPlan = DecisionResult.parse([
            "action": "plan",
            "localTask": .array([
                ["step": "open_app", "appId": "com.apple.TextEdit", "appName": "TextEdit"],
                ["step": "hotkey", "key": "n", "modifiers": .array(["cmd"]), "label": "New document"],
            ]),
            "cloudTask": "write a short five word greeting",
        ])
        #expect(
            hybridPlan.decision == .plan(
                localTask: [
                    .openApp(id: "com.apple.TextEdit", name: "TextEdit"),
                    .hotkey(key: "n", modifiers: ["cmd"], label: "New document"),
                ],
                cloudTask: "write a short five word greeting"))

        #expect(DecisionResult.parse(["action": "plan", "localTask": .array([])]).decision == .delegate)
    }

    @Test func `communicates with a stdio decision helper and falls back cleanly after stop`() async throws {
        let script = FileManager.default.temporaryDirectory.appending(path: "fake-decide-\(UUID()).sh")
        defer { try? FileManager.default.removeItem(at: script) }
        let body = #"""
            #!/bin/sh
            i=0
            while IFS= read -r line; do
              i=$((i + 1))
              case "$line" in
                *configure*) echo "{\"id\":$i,\"result\":{\"modelReady\":false}}" ;;
                *"Stop OpenCode"*) echo "{\"id\":$i,\"result\":{\"action\":\"quit_app\",\"appId\":\"ai.opencode.desktop\",\"appName\":\"OpenCode\",\"force\":false,\"source\":\"rules\",\"confidence\":1,\"latencyMs\":0.2}}" ;;
                *) echo "{\"id\":$i,\"result\":{\"action\":\"delegate\",\"source\":\"fallback\",\"confidence\":1,\"latencyMs\":0.1}}" ;;
              esac
            done
            """#
        try Data(body.utf8).write(to: script)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: script.path)

        let engine = try DecisionEngine(executable: script)
        let ready = try await engine.configure(llamaServerPath: nil, modelPath: nil)
        #expect(!ready)

        let apps = [DecisionApp(id: "ai.opencode.desktop", name: "OpenCode", running: true, background: true)]
        let hit = await engine.decide(
            text: "Stop OpenCode from running in background", apps: apps, recordingActive: false, meetingsEnabled: true)
        #expect(hit.decision == .quitApp(id: "ai.opencode.desktop", name: "OpenCode", force: false))

        let miss = await engine.decide(
            text: "Explain why this build failed", apps: apps, recordingActive: false, meetingsEnabled: true)
        #expect(miss.decision == .delegate)

        let spec = SpeculationHint.parse(["appId": "dev.t3.code", "appName": "T3 Code", "needsDesktop": true])
        #expect(spec == SpeculationHint(appID: "dev.t3.code", appName: "T3 Code", needsDesktop: true))

        await engine.stop()
        let afterStop = await engine.decide(
            text: "Stop OpenCode", apps: apps, recordingActive: false, meetingsEnabled: true)
        #expect(afterStop == .delegateFallback)
    }

    @Test func `downloads, verifies checksums, extracts llama-server, installs model and removes cleanly`() async throws {
        let root = FileManager.default.temporaryDirectory.appending(path: "decision-store-\(UUID())")
        defer { try? FileManager.default.removeItem(at: root) }

        let archive = try makeFakeLlamaArchive(in: root)
        let modelData = Data("GGUF-fake-d1-2b-weights".utf8)
        let server = try LocalHTTPFixture(routes: [
            "/llama.tar.gz": archive,
            "/model.gguf": modelData,
        ])
        defer { server.stop() }

        let spec = DecisionModelSpec(
            name: "d1-2B",
            llamaServerURL: URL(string: "http://127.0.0.1:\(server.port)/llama.tar.gz")!,
            llamaServerSHA256: sha256Hex(archive),
            llamaServerBytes: Int64(archive.count),
            modelURL: URL(string: "http://127.0.0.1:\(server.port)/model.gguf")!,
            modelSHA256: sha256Hex(modelData),
            modelBytes: Int64(modelData.count),
            modelFilename: "d1-2B-Q4_K_M.gguf"
        )
        let store = DecisionModelStore(root: root.appending(path: "installed"), spec: spec, allowLoopbackHTTP: true)
        #expect(store.installed == nil)

        let seenStages = LockedBox<[String]>([])
        let installed = try await store.install { progress in
            switch progress {
            case .downloading(let stage, _), .verifying(let stage):
                seenStages.withLock { $0.append(stage) }
            }
        }
        #expect(FileManager.default.isExecutableFile(atPath: installed.llamaServer.path))
        #expect(try Data(contentsOf: installed.model) == modelData)
        #expect(store.installed == installed)
        #expect(seenStages.withLock { $0.contains("llama-server") && $0.contains("d1-2B") })

        try store.remove()
        #expect(store.installed == nil)
    }

    @Test func `rejects a corrupted decision model download without leaving files installed`() async throws {
        let root = FileManager.default.temporaryDirectory.appending(path: "decision-bad-\(UUID())")
        defer { try? FileManager.default.removeItem(at: root) }

        let archive = try makeFakeLlamaArchive(in: root)
        let modelData = Data("tampered-weights".utf8)
        let server = try LocalHTTPFixture(routes: [
            "/llama.tar.gz": archive,
            "/model.gguf": modelData,
        ])
        defer { server.stop() }

        let spec = DecisionModelSpec(
            name: "d1-2B",
            llamaServerURL: URL(string: "http://127.0.0.1:\(server.port)/llama.tar.gz")!,
            llamaServerSHA256: sha256Hex(archive),
            llamaServerBytes: Int64(archive.count),
            modelURL: URL(string: "http://127.0.0.1:\(server.port)/model.gguf")!,
            modelSHA256: String(repeating: "0", count: 64),
            modelBytes: Int64(modelData.count),
            modelFilename: "d1-2B-Q4_K_M.gguf"
        )
        let store = DecisionModelStore(root: root.appending(path: "installed"), spec: spec, allowLoopbackHTTP: true)
        await #expect(throws: HexEngineError.self) {
            _ = try await store.install()
        }
        #expect(store.installed == nil)
    }

    @MainActor @Test func `local computer action falls back to full tree on ASR typo, excludes passwords, and clicks after approval`() async throws {
        let window = ComputerWindow(id: 10041, pid: 99907, bundleID: "com.t3tools.t3code", app: "T3 Code (Nightly)", title: "T3 Code (Nightly)", isElectron: true)
        var allowed = ComputerUseSettings()
        allowed.enabled = true
        allowed.allowedApps = [window.bundleID]
        allowed.allowInteraction = true
        allowed.showCursor = true
        let driver = FakeLocalDriver(window: window)

        // Blocked app never starts the driver.
        var otherApp = ComputerUseSettings()
        otherApp.enabled = true
        otherApp.allowedApps = ["com.apple.Notes"]
        otherApp.allowInteraction = true
        otherApp.showCursor = false
        let blocked = try await LocalComputerAction.click(
            window: window, query: "unblock",
            settings: otherApp,
            hideFromSharing: true, driver: driver,
            pick: { _, _ in .none }, windows: { [window] }, approve: { _ in true })
        #expect(blocked == .notAllowed)
        #expect(driver.calls.isEmpty)

        // ASR typo ("on block") returns empty on filtered query, retries with full tree, skips password field, asks approval, clicks button #21.
        var seenControls: [DecisionControl] = []
        var approvalPrompt: String?
        let outcome = try await LocalComputerAction.click(
            window: window, query: "on block", settings: allowed, hideFromSharing: true, driver: driver,
            pick: { _, controls in
                seenControls = controls
                return ControlPickResult(index: 21, label: "Unblock, Working, ade", source: "rules", confidence: 0.96, latencyMs: 0.1)
            },
            windows: { [window] },
            approve: { req in
                approvalPrompt = req.summary
                return true
            })
        #expect(outcome == .clicked(label: "Unblock, Working, ade", windowName: "T3 Code (Nightly)", source: "rules"))
        #expect(approvalPrompt == "Click “Unblock, Working, ade” in T3 Code (Nightly)?")
        #expect(!seenControls.contains(where: { $0.label.contains("Password") }))
        #expect(driver.calls.filter { $0.tool == "click" }.count == 1)

        // Declined approval stops without sending click.
        let declinedDriver = FakeLocalDriver(window: window)
        let declined = try await LocalComputerAction.click(
            window: window, query: "unblock", settings: allowed, hideFromSharing: true, driver: declinedDriver,
            pick: { _, _ in ControlPickResult(index: 21, label: "Unblock, Working, ade", source: "rules", confidence: 0.96, latencyMs: 0.1) },
            windows: { [window] },
            approve: { _ in false })
        #expect(declined == .declined)
        #expect(declinedDriver.calls.filter { $0.tool == "click" }.isEmpty)

        // Local scroll targets AXWebArea/AXScrollArea and asks approval before scrolling.
        let scrollDriver = FakeLocalDriver(window: window)
        var scrollApproval: String?
        let scrolled = try await LocalComputerAction.scroll(
            window: window, direction: "down", settings: allowed, hideFromSharing: true, driver: scrollDriver,
            windows: { [window] },
            approve: { req in
                scrollApproval = req.summary
                return true
            })
        #expect(scrolled == .clicked(label: "Scrolled down", windowName: "T3 Code (Nightly)", source: "systemone"))
        #expect(scrollApproval == "Scroll down in T3 Code (Nightly)?")
        #expect(scrollDriver.calls.filter { $0.tool == "scroll" }.count == 1)

        // Autonomous mode skips approval and clicks in a single read across any non-protected app.
        var autonomous = ComputerUseSettings()
        autonomous.enabled = true
        autonomous.autonomy = .autonomous
        autonomous.allowInteraction = true
        let autoDriver = FakeLocalDriver(window: window)
        let autoClick = try await LocalComputerAction.click(
            window: window, query: "unblock", settings: autonomous, hideFromSharing: true, driver: autoDriver,
            pick: { _, _ in ControlPickResult(index: 21, label: "Unblock, Working, ade", source: "systemone", confidence: 0.96, latencyMs: 0.1) },
            windows: { [window] },
            approve: { _ in
                Issue.record("Autonomous local click must not prompt")
                return false
            })
        #expect(autoClick == .clicked(label: "Unblock, Working, ade", windowName: "T3 Code (Nightly)", source: "systemone"))
        #expect(autoDriver.calls.filter { $0.tool == "get_window_state" }.count == 1)
        #expect(autoDriver.calls.filter { $0.tool == "click" }.count == 1)
    }

    @MainActor @Test func `local task executes multi-step plan, follows new window after Cmd+N, and reports partial progress on miss`() async throws {
        let oldDoc = ComputerWindow(id: 201, pid: 500, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled 1")
        let newDoc = ComputerWindow(id: 202, pid: 500, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled 2")
        var settings = ComputerUseSettings()
        settings.enabled = true
        settings.autonomy = .autonomous
        settings.allowInteraction = true

        var frontWindow = oldDoc
        let driver = FakePlanDriver(currentWindow: { frontWindow }, onHotkey: { frontWindow = newDoc })
        let outcome = try await LocalComputerAction.runTask(
            steps: [
                .openApp(id: "com.apple.TextEdit", name: "TextEdit"),
                .hotkey(key: "n", modifiers: ["cmd"], label: "New document"),
                .typeText(target: nil, text: "Shipping Hexpert 0.2.12", submit: false),
            ],
            initialWindow: nil,
            settings: settings,
            hideFromSharing: true,
            driver: driver,
            openApp: { _ in oldDoc },
            pick: { _, _ in .none },
            windows: { _ in [frontWindow] },
            approve: { _ in true })

        #expect(
            outcome == .completed(
                summary: "Opened TextEdit → New document → Typed “Shipping Hexpert 0.2.12”.",
                window: newDoc,
                completedSteps: ["Opened TextEdit", "New document", "Typed “Shipping Hexpert 0.2.12”"]))
        let typed = driver.calls.first(where: { $0.tool == "type_text" })
        #expect(typed?.arguments["window_id"] == .number(Double(newDoc.id)))
        #expect(typed?.arguments["text"] == .string("Shipping Hexpert 0.2.12"))

        // Partial fallback preserves the focused window and already-completed steps for cloud continuation.
        let partialDriver = FakePlanDriver(currentWindow: { oldDoc }, onHotkey: {})
        let partial = try await LocalComputerAction.runTask(
            steps: [
                .openApp(id: "com.apple.TextEdit", name: "TextEdit"),
                .clickControl(target: "Nonexistent Button"),
            ],
            initialWindow: nil,
            settings: settings,
            hideFromSharing: true,
            driver: partialDriver,
            openApp: { _ in oldDoc },
            pick: { _, _ in .none },
            windows: { _ in [oldDoc] },
            approve: { _ in true })
        #expect(partial == .partial(window: oldDoc, completedSteps: ["Opened TextEdit"]))

        // Parallel prompt includes localPrep note without changing base formatting when nil.
        let withPrep = Prompts.task("Write a greeting", at: .now, requestID: "r1", localPrep: "Opened TextEdit → New document")
        #expect(withPrep.contains("Opened TextEdit → New document"))
        let withoutPrep = Prompts.task("Write a greeting", at: .now, requestID: "r1")
        #expect(!withoutPrep.contains("locally in parallel"))

        // Blocking modal dialog is dismissed before Cmd+N so a real new document is created and typed into.
        var modalActive = true
        var modalFront = oldDoc
        let modalDriver = FakePlanDriver(
            currentWindow: { modalFront },
            textValue: { modalFront == oldDoc ? "existing notes" : "" },
            onHotkey: { if !modalActive { modalFront = newDoc } })
        let clearedOutcome = try await LocalComputerAction.runTask(
            steps: [
                .openApp(id: "com.apple.TextEdit", name: "TextEdit"),
                .hotkey(key: "n", modifiers: ["cmd"], label: "New document"),
                .typeText(target: nil, text: "fresh draft", submit: false),
            ],
            initialWindow: nil,
            settings: settings,
            hideFromSharing: true,
            driver: modalDriver,
            openApp: { _ in oldDoc },
            pick: { _, _ in .none },
            windows: { _ in [modalFront] },
            approve: { _ in true },
            dismissDialogs: { _ in
                guard modalActive else { return false }
                modalActive = false
                return true
            })
        #expect(
            clearedOutcome == .completed(
                summary: "Opened TextEdit → New document → Typed “fresh draft”.",
                window: newDoc,
                completedSteps: ["Opened TextEdit", "New document", "Typed “fresh draft”"]))
        let clearedType = modalDriver.calls.first(where: { $0.tool == "type_text" })
        #expect(clearedType?.arguments["window_id"] == .number(Double(newDoc.id)))

        // If Cmd+N still can't create a new document and the open document has existing text, refuse to overwrite it.
        let stuckDriver = FakePlanDriver(
            currentWindow: { oldDoc },
            textValue: { "existing notes" },
            onHotkey: {})
        let stuckOutcome = try await LocalComputerAction.runTask(
            steps: [
                .openApp(id: "com.apple.TextEdit", name: "TextEdit"),
                .hotkey(key: "n", modifiers: ["cmd"], label: "New document"),
                .typeText(target: nil, text: "should not overwrite", submit: false),
            ],
            initialWindow: nil,
            settings: settings,
            hideFromSharing: true,
            driver: stuckDriver,
            openApp: { _ in oldDoc },
            pick: { _, _ in .none },
            windows: { _ in [oldDoc] },
            approve: { _ in true })
        #expect(stuckOutcome == .partial(window: oldDoc, completedSteps: ["Opened TextEdit"]))
        #expect(stuckDriver.calls.filter { $0.tool == "type_text" }.isEmpty)
    }

    private func sha256Hex(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    private func makeFakeLlamaArchive(in root: URL) throws -> Data {
        let staging = root.appending(path: "tar-src")
        let inner = staging.appending(path: "llama-b13373")
        try FileManager.default.createDirectory(at: inner, withIntermediateDirectories: true)
        let bin = inner.appending(path: "llama-server")
        try Data("#!/bin/sh\nexit 0\n".utf8).write(to: bin)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: bin.path)
        let out = root.appending(path: "llama.tar.gz")
        let tar = Process()
        tar.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
        tar.arguments = ["-czf", out.path, "-C", staging.path, "llama-b13373"]
        try tar.run()
        tar.waitUntilExit()
        #expect(tar.terminationStatus == 0)
        return try Data(contentsOf: out)
    }
}

private final class LockedBox<Value>: @unchecked Sendable {
    private let lock = NSLock()
    private var value: Value
    init(_ value: Value) { self.value = value }
    func withLock<T>(_ body: (inout Value) -> T) -> T { lock.withLock { body(&value) } }
}

/// Minimal loopback HTTP/1.1 fixture for testing `URLSession` downloads without network access.
private final class LocalHTTPFixture: @unchecked Sendable {
    let port: UInt16
    private let listenFD: Int32
    private let routes: [String: Data]
    private var thread: Thread?

    init(routes: [String: Data]) throws {
        self.routes = routes
        let fd = Darwin.socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { throw POSIXError(.EIO) }
        var reuse: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, socklen_t(MemoryLayout<Int32>.size))
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = 0
        addr.sin_addr = in_addr(s_addr: inet_addr("127.0.0.1"))
        let bound = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) }
        }
        guard bound == 0, Darwin.listen(fd, 8) == 0 else {
            Darwin.close(fd)
            throw POSIXError(.EADDRINUSE)
        }
        var actual = sockaddr_in()
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        _ = withUnsafeMutablePointer(to: &actual) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { getsockname(fd, $0, &len) }
        }
        self.listenFD = fd
        self.port = UInt16(bigEndian: actual.sin_port)
        let worker = Thread { [weak self] in self?.serve() }
        self.thread = worker
        worker.start()
    }

    func stop() {
        Darwin.shutdown(listenFD, SHUT_RDWR)
        Darwin.close(listenFD)
    }

    private func serve() {
        while true {
            let client = Darwin.accept(listenFD, nil, nil)
            if client < 0 { break }
            var buf = [UInt8](repeating: 0, count: 4096)
            let count = Darwin.read(client, &buf, buf.count)
            if count > 0, let req = String(bytes: buf[..<count], encoding: .utf8),
                let firstLine = req.split(separator: "\r\n").first
            {
                let parts = firstLine.split(separator: " ")
                let path = parts.count >= 2 ? String(parts[1]) : ""
                if let body = routes[path] {
                    let header = "HTTP/1.1 200 OK\r\nContent-Length: \(body.count)\r\nConnection: close\r\n\r\n"
                    var response = Data(header.utf8)
                    response.append(body)
                    response.withUnsafeBytes { raw in
                        guard let base = raw.baseAddress else { return }
                        var sent = 0
                        while sent < response.count {
                            let n = Darwin.write(client, base.advanced(by: sent), response.count - sent)
                            if n <= 0 { break }
                            sent += n
                        }
                    }
                } else {
                    let notFound = Data("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n".utf8)
                    _ = notFound.withUnsafeBytes { Darwin.write(client, $0.baseAddress, notFound.count) }
                }
            }
            Darwin.close(client)
        }
    }
}

@MainActor private final class FakeLocalDriver: WindowDriver {
    struct Call { let tool: String; let arguments: [String: JSONValue] }
    let window: ComputerWindow
    private(set) var isRunning = false
    private(set) var calls: [Call] = []
    private var revision = 0

    init(window: ComputerWindow) { self.window = window }

    func start(window: ComputerWindow, inputs: [String], showCursor: Bool) async throws {
        isRunning = true
    }

    func call(_ tool: String, arguments: [String: JSONValue]) async throws -> JSONValue {
        calls.append(Call(tool: tool, arguments: arguments))
        if tool == "get_window_state" {
            revision += 1
            let query = arguments["query"]?.stringValue
            let elements: [JSONValue]
            if query == "on block" {
                elements = []
            } else {
                elements = [
                    [
                        "element_index": .number(1), "role": "AXWebArea", "label": "T3 Code (Nightly)",
                        "enabled": true, "element_token": .string("web-\(revision)"),
                    ],
                    [
                        "element_index": .number(21), "role": "AXButton", "description": "Unblock, Working, ade",
                        "label": "Unblock, Working, ade", "enabled": true, "element_token": .string("tok-\(revision)"),
                    ],
                    [
                        "element_index": .number(22), "role": "AXSecureTextField", "label": "Password",
                        "enabled": true, "secure": true, "element_token": .string("sec-\(revision)"),
                    ],
                ]
            }
            return [
                "structuredContent": [
                    "pid": .number(Double(window.pid)),
                    "window_id": .number(Double(window.id)),
                    "tree_markdown": "button Unblock, Working, ade",
                    "ui_tree_revision": .number(Double(revision)),
                    "elements": .array(elements),
                ]
            ]
        }
        return ["structuredContent": ["effect": "ok"]]
    }

    func stop() { isRunning = false }
}

@MainActor private final class FakePlanDriver: WindowDriver {
    struct Call { let tool: String; let arguments: [String: JSONValue] }
    let currentWindow: () -> ComputerWindow
    let textValue: () -> String
    let onHotkey: () -> Void
    private(set) var isRunning = false
    private(set) var calls: [Call] = []
    private var revision = 0

    init(
        currentWindow: @escaping () -> ComputerWindow,
        textValue: @escaping () -> String = { "" },
        onHotkey: @escaping () -> Void
    ) {
        self.currentWindow = currentWindow
        self.textValue = textValue
        self.onHotkey = onHotkey
    }

    func start(window: ComputerWindow, inputs: [String], showCursor: Bool) async throws {
        isRunning = true
    }

    func call(_ tool: String, arguments: [String: JSONValue]) async throws -> JSONValue {
        calls.append(Call(tool: tool, arguments: arguments))
        if tool == "hotkey" {
            onHotkey()
            return ["structuredContent": ["effect": "ok"]]
        }
        if tool == "get_window_state" {
            revision += 1
            let win = currentWindow()
            return [
                "structuredContent": [
                    "pid": .number(Double(win.pid)),
                    "window_id": .number(Double(win.id)),
                    "tree_markdown": "textarea Document",
                    "ui_tree_revision": .number(Double(revision)),
                    "elements": .array([
                        [
                            "element_index": .number(1), "role": "AXTextArea", "label": "Document",
                            "value": .string(textValue()),
                            "enabled": true, "element_token": .string("doc-\(win.id)-\(revision)"),
                        ],
                    ]),
                ]
            ]
        }
        return ["structuredContent": ["effect": "ok"]]
    }

    func stop() { isRunning = false }
}
