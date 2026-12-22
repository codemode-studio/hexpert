import Testing
import WebKit

@testable import HexpertCore

@MainActor class DesktopFixture: NSObject, WKNavigationDelegate {
    let view: WKWebView
    private var loaded: CheckedContinuation<Void, Error>?
    var trace: [String] = []
    var metrics: [String: JSONValue] = [:]
    var conversation = AssistantConversation()
    var desktopRequest: DecisionResult.DesktopRequest?
    var pendingQuestion: UserQuestion?
    var deniedRequests = 0

    func authorize(_ id: String?) -> Bool {
        guard conversation.authorizeTool(id) else {
            deniedRequests += 1
            return false
        }
        return true
    }

    func ask(_ question: UserQuestion) -> Bool {
        guard pendingQuestion == nil, authorize(question.requestID) else { return false }
        pendingQuestion = question
        return true
    }
    var inputs: [JSONValue] = []
    var requestStart = ContinuousClock.now
    var elapsed: Double {
        let duration = (ContinuousClock.now - requestStart).components
        return Double(duration.seconds) + Double(duration.attoseconds) / 1e18
    }

    override init() {
        let config = WKWebViewConfiguration()
        config.websiteDataStore = .nonPersistent()
        config.preferences.inactiveSchedulingPolicy = .none
        view = WKWebView(frame: CGRect(x: 0, y: 0, width: 1200, height: 800), configuration: config)
        super.init()
        view.navigationDelegate = self
    }

    func loadPage(_ page: URL) async throws {
        try await withCheckedThrowingContinuation { continuation in
            loaded = continuation
            view.loadFileURL(page, allowingReadAccessTo: page.deletingLastPathComponent())
        }
    }

    func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
        loaded?.resume()
        loaded = nil
    }

    func webView(_ webView: WKWebView, didFail navigation: WKNavigation!, withError error: Error) {
        loaded?.resume(throwing: error)
        loaded = nil
    }

    func webView(_ webView: WKWebView, didFailProvisionalNavigation navigation: WKNavigation!, withError error: Error) {
        loaded?.resume(throwing: error)
        loaded = nil
    }

    func capture(region: CGRect? = nil) async throws -> Data {
        let rect = (region ?? view.bounds).intersection(view.bounds).integral
        guard !rect.isEmpty else { throw ToolError("Zoom region is outside the window.") }
        let config = WKSnapshotConfiguration()
        config.rect = rect
        config.snapshotWidth = NSNumber(value: rect.width / (NSScreen.main?.backingScaleFactor ?? 1))
        let image = try await view.takeSnapshot(configuration: config)
        let tiff = try #require(image.tiffRepresentation)
        let bitmap = try #require(NSBitmapImageRep(data: tiff))
        try #require(bitmap.pixelsWide == Int(rect.width) && bitmap.pixelsHigh == Int(rect.height))
        return try #require(bitmap.representation(using: .jpeg, properties: [.compressionFactor: 0.9]))
    }

    func image(of window: ComputerWindow, zoom: [String: JSONValue]? = nil) async throws -> JSONValue {
        var rect: CGRect?
        if let zoom {
            guard case .number(let x) = zoom["x1"], case .number(let y) = zoom["y1"],
                case .number(let right) = zoom["x2"], case .number(let bottom) = zoom["y2"] else { throw DesktopBlock.changed }
            rect = CGRect(x: x, y: y, width: right - x, height: bottom - y)
            trace.append("zoom")
        }
        var state = window.target
        state["screenshot_frame_valid"] = true
        let data = try await capture(region: rect)
        return ["structuredContent": .object(state),
                "content": [["type": "image", "mimeType": "image/jpeg", "data": .string(data.base64EncodedString())]]]
    }

    func saveTrace(in folder: URL) throws {
        if case .number(let first) = inputs.first?["seconds"], case .number(let last) = inputs.last?["seconds"] {
            print(String(format: "First input at %.2f s, last input at %.2f s", first, last))
        }
        metrics["trace"] = .array(trace.map(JSONValue.string))
        metrics["inputs"] = .array(inputs)
        try JSONValue.object(metrics).encoded().write(to: folder.appending(path: "run.json"))
    }
}

@MainActor private final class Board: DesktopFixture, WindowDriver {
    let window = ComputerWindow(id: 17, pid: 23, bundleID: "example.Browser", app: "Browser", title: "Excalidraw Whiteboard")
    let notes = ComputerWindow(id: 11, pid: 21, bundleID: "example.Notes", app: "Notes", title: "Shopping list")
    var isRunning = false
    var dropNextDrag = false
    var interruptNextInput = false
    private var pendingStroke: Task<Void, Error>?

    func load(_ folder: URL) async throws {
        try await loadPage(folder.appending(path: "index.html"))
        _ = try await view.callAsyncJavaScript("""
            await ready
            await nextEvent()
            document.querySelector('.excalidraw').focus()
            if (!document.querySelector('canvas.interactive')) throw new Error('No canvas')
            """, arguments: [:], in: nil, contentWorld: .page)
    }

    func start(window: ComputerWindow, inputs: [String], showCursor: Bool) throws {
        guard window == self.window else { throw ToolError("Wrong window") }
        isRunning = true
    }

    func stop() { isRunning = false }

    func beginStroke(_ target: ComputerWindow, size: CGSize, at start: CGPoint) throws -> PointerContact {
        guard target == window, size == view.bounds.size, isRunning else { throw DesktopBlock.changed }
        let began = elapsed
        var points: [JSONValue] = []
        func dispatch(_ type: String, at point: CGPoint) {
            let previous = pendingStroke
            pendingStroke = Task {
                try await previous?.value
                _ = try await self.view.callAsyncJavaScript("await stroke(type, x, y)",
                    arguments: ["type": type, "x": point.x, "y": point.y], in: nil, contentWorld: .page)
            }
        }
        trace.append("stroke")
        dispatch("pointerdown", at: start)
        var last = start
        return PointerContact(drag: { point in
            points.append([.number(point.x), .number(point.y)])
            last = point
            dispatch("pointermove", at: point)
        }, lift: {
            dispatch("pointerup", at: last)
            self.inputs.append(["seconds": .number(began), "tool": "stroke", "end": .number(self.elapsed),
                "args": ["from_x": .number(start.x), "from_y": .number(start.y), "samples": .array(points)]])
        })
    }

    func showingDialog() async -> Bool {
        (try? await view.evaluateJavaScript("document.querySelector('dialog').open") as? Bool) ?? false
    }

    private func finishStroke() async throws {
        if let pendingStroke {
            try await pendingStroke.value
            self.pendingStroke = nil
        }
    }

    func snapshot() async throws -> Data {
        try await finishStroke()
        return try await capture()
    }

    func save(in folder: URL) async throws -> Data {
        try saveTrace(in: folder)
        try await snapshot().write(to: folder.appending(path: "result.jpg"))
        let json = try await view.callAsyncJavaScript("""
            const api = await ready
            return ExcalidrawLib.serializeAsJSON(api.getSceneElements(), api.getAppState(), api.getFiles(), 'local')
            """, arguments: [:], in: nil, contentWorld: .page)
        let data = Data(try #require(json as? String).utf8)
        try data.write(to: folder.appending(path: "drawing.excalidraw"))
        return data
    }

    func call(_ tool: String, arguments: [String: JSONValue]) async throws -> JSONValue {
        try await finishStroke()
        guard isRunning else { throw ToolError("Board is closed") }
        if tool == "zoom" { return try await image(of: window, zoom: arguments) }
        var state = window.target
        if tool == "get_window_state" {
            if arguments["include_screenshot"] == true {
                trace.append("screenshot")
                return try await image(of: window)
            }
            state["tree_markdown"] = await showingDialog() ? "Sheet: Choose a file. Cancel button." : "Excalidraw Whiteboard, drawing canvas"
            state["elements"] = []
            return ["structuredContent": .object(state)]
        }
        inputs.append(["seconds": .number(elapsed), "tool": .string(tool), "args": .object(arguments)])
        trace.append(arguments["key"]?.stringValue ?? tool)
        if tool == "drag", dropNextDrag {
            dropNextDrag = false
            trace.append("dropped")
        } else if ["press_key", "hotkey", "drag", "click"].contains(tool) {
            let data = try JSONValue.object(arguments).encoded()
            _ = try await view.callAsyncJavaScript("await input(tool, args)",
                arguments: ["tool": tool, "args": try JSONSerialization.jsonObject(with: data)], in: nil, contentWorld: .page)
        } else if tool != "bring_to_front" {
            throw ToolError("Unsupported editor input: \(tool)")
        }
        if interruptNextInput, tool != "bring_to_front" {
            interruptNextInput = false
            trace.append("dialog")
            _ = try await view.evaluateJavaScript("document.querySelector('dialog').showModal()")
        }
        return ["structuredContent": ["effect": "unverifiable"]]
    }
}

@MainActor struct DesktopEvaluation {
    enum Scenario: String {
        case calibrate, stroke, shapes, recovery, dialog, duck, voice, launch
    }

    @Test(.enabled(if: ProcessInfo.processInfo.environment["HEXPERT_EVAL"] != nil), .timeLimit(.minutes(6)))
    func evaluate() async throws {
        let env = ProcessInfo.processInfo.environment
        let home = URL(fileURLWithPath: try #require(env["HEXPERT_HOME"]))
        let output = URL(fileURLWithPath: try #require(env["HEXPERT_OUTPUT"]))
        var config = OverlayConfig.defaults(name: "Test")
        config.agents = [try #require(AgentSpec.presets.first { $0.id == env["HEXPERT_PROVIDER"] })]
        config.setupComplete = true
        config.computerUse.enabled = true
        config.computerUse.autonomy = .autonomous
        let store = ConfigStore(url: home.appending(path: ".config/hexpert/config.json"))
        try store.save(config)
        let name = try #require(env["HEXPERT_EVAL"])
        if let workflow = DesktopWorkflow(rawValue: name) {
            try await evaluateWorkflow(workflow, config: config, store: store, home: home, output: output)
            return
        }
        let scenario = try #require(Scenario(rawValue: name))
        let board = Board()
        try await board.load(home.appending(path: "board"))
        let background = scenario == .duck || scenario == .voice || scenario == .launch
        let windows = scenario == .launch ? [board.notes] : background ? [board.notes, board.window] : [board.window]
        var visible = windows
        let host = try ComputerUse(store: store, config: config, driver: board, windows: { _ in visible }, approve: { _ in false })
        defer { host.stop() }
        let id = String(UUID().uuidString.prefix(16))
        board.metrics["case"] = .string(scenario.rawValue)
        board.dropNextDrag = scenario == .recovery
        board.interruptNextInput = scenario == .dialog
        host.beginStroke = board.beginStroke
        host.hasDialog = { _ in await board.showingDialog() }
        host.openWebsite = { website in
            board.trace.append("navigate")
            board.inputs.append(["tool": "navigate", "seconds": .number(board.elapsed), "url": .string(website.url.absoluteString)])
            let expected = try #require(URL(string: "https://excalidraw.com/"))
            try #require(website.browser == nil && website.matches(expected) && scenario == .launch)
            visible = [board.window, board.notes]
            return try #require(website.destination(expected, in: board.window, changed: true))
        }
        host.captureFrame = { $0 == board.window ? try? await board.snapshot() : nil }
        host.finishInput = { board.trace.append("|") }
        if scenario == .stroke || scenario == .calibrate { host.beginTurn(requestID: id, focused: Task { windows.first }) }
        do {
            if scenario == .stroke {
                board.requestStart = .now
                let server = ComputerMCP(version: "eval", store: store, environment: host.environment)
                let result = try await server.call("computer_batch", arguments: [
                    "request": .string(id), "window_id": 17, "steps": [
                        ["action": "key", "key": "p"],
                        ["action": "drag", "from_x": 340, "from_y": 410, "to_x": 860, "to_y": 410,
                            "via": [[430, 240], [600, 410], [770, 580]]],
                        ["action": "drag", "from_x": 739, "from_y": 277, "to_x": 739, "to_y": 277,
                            "via": [[730, 282], [729, 294], [737, 301], [746, 297], [749, 286]]],
                    ],
                ])
                #expect(result?["completed"] == 3)
            } else if scenario == .calibrate {
                board.requestStart = .now
                try await calibrate(host, store: store, id: id)
            } else {
                let text = background
                    ? "Draw a duck on Excalidraw website."
                    : "In Excalidraw draw exactly two shapes side by side, a large rectangle on the left and a smaller circle on the right. Leave a gap between them."
                let request = scenario == .voice || scenario == .launch ? try await speak(text, in: home, board: board, titles: windows.map(\.title)) : text
                print("Request", request)
                board.metrics["request"] = .string(request)
                try await route(request, board: board, windows: windows)
                try await run(request, host: host, config: config, board: board, windows: { visible }, home: home)
            }
        } catch {
            _ = try? await board.save(in: output)
            throw error
        }
        print(board.trace.joined(separator: " "))
        let data = try await board.save(in: output)
        let shapes = try JSONDecoder().decode(Drawing.self, from: data).elements
        print(shapes.map { "\($0.type) \(Int($0.width))x\(Int($0.height))" })
        switch scenario {
        case .stroke:
            #expect(shapes.map(\.type) == ["freedraw", "freedraw"])
            let stroke = try #require(shapes.first)
            #expect(stroke.width == 520 && abs(stroke.height - 340) < 10)
            #expect((stroke.points?.count ?? 0) > 20)
            let loop = try #require(shapes.last)
            #expect(loop.width >= 16 && loop.height >= 20)
        case .calibrate:
            #expect(shapes.map(\.type) == ["ellipse", "ellipse"])
            #expect(shapes.map(\.width) == [320, 120])
            #expect(shapes.map(\.height) == [150, 120])
        case .shapes, .recovery, .dialog:
            if scenario == .dialog {
                let interruption = try #require(board.trace.firstIndex(of: "dialog"))
                let remaining = board.trace.dropFirst(interruption + 1).prefix { $0 != "|" }
                #expect(remaining.allSatisfy { $0 == "screenshot" })
                #expect(await !board.showingDialog())
            }
            if scenario == .recovery {
                let dropped = try #require(board.trace.firstIndex(of: "dropped"))
                let remaining = board.trace.dropFirst(dropped + 1).prefix { $0 != "|" }
                #expect(Array(remaining) == ["screenshot"], "Expected a fresh inspection and no further input in the failed batch")
            }
            #expect(shapes.count == 2)
            let rectangle = try #require(shapes.first { $0.type == "rectangle" })
            let circle = try #require(shapes.first { $0.type == "ellipse" })
            #expect(circle.width > 10 && abs(circle.width - circle.height) < circle.width * 0.1)
            #expect(rectangle.width > circle.width && rectangle.height > circle.height)
            #expect(rectangle.x + rectangle.width < circle.x)
            #expect(abs(rectangle.midY - circle.midY) < rectangle.height / 2)
        case .duck, .voice, .launch:
            if scenario == .launch { #expect(board.trace.count { $0 == "navigate" } == 1) }
            try checkDuck(shapes)
        }
    }

    struct Drawing: Decodable {
        let elements: [Shape]
    }

    struct Shape: Decodable {
        let type: String
        let points: [CGPoint]?
        let x, y, width, height: Double
        var midY: Double { frame.midY }
        var frame: CGRect {
            guard let points else { return CGRect(x: x, y: y, width: width, height: height) }
            return points.reduce(CGRect.null) { $0.union(CGRect(origin: $1, size: .zero)) }.offsetBy(dx: x, dy: y)
        }
    }

    private func checkDuck(_ shapes: [Shape]) throws {
        #expect(!shapes.contains { $0.type == "arrow" }, "Arrowheads in the illustration")
        if let outline = shapes.filter({ $0.type == "freedraw" }).max(by: { $0.width < $1.width }),
            outline.width > 160, outline.height > outline.width * 0.45
        {
            let frame = outline.frame
            let end = try #require(outline.points?.last)
            #expect(hypot(end.x, end.y) < frame.width * 0.15, "The silhouette should close")
            #expect((outline.points?.count ?? 0) > 16, "Not enough points for a curved silhouette")
            let eye = try #require(shapes.first {
                frame.contains($0.frame) && $0.midY < frame.minY + frame.height * 0.42 &&
                $0.width < frame.width * 0.12 && $0.height >= 3 && $0.height > $0.width / 2 &&
                abs($0.frame.midX - frame.midX) > frame.width * 0.1
            }, "Missing eye in the raised head")
            let right = eye.frame.midX > frame.midX
            let bill = shapes.contains {
                (right ? $0.frame.maxX > eye.frame.maxX : $0.frame.minX < eye.frame.minX)
                    && $0.width > frame.width * 0.05 && $0.width < frame.width * 0.35
                    && $0.midY > eye.midY && $0.midY < frame.midY
            }
            #expect(bill, "Missing bill beside the eye")
            let wing = shapes.contains {
                $0.midY > frame.midY && $0.width > frame.width * 0.16 && $0.width < frame.width * 0.75
                    && $0.height > frame.height * 0.08 && frame.contains($0.frame)
            }
            #expect(wing, "Missing wing in the body")
            return
        }
        let ellipses = shapes.filter { $0.type == "ellipse" }
        let body = try #require(ellipses.max { $0.width < $1.width }, "Missing body")
        #expect(body.width > body.height && body.height > 40)
        let head = try #require(ellipses.first {
            $0.width > body.width * 0.2 && $0.width < body.width &&
            $0.midY < body.y && $0.frame.insetBy(dx: -10, dy: -10).intersects(body.frame)
        }, "Missing head above the body")
        let dx = 2 * (head.frame.midX - body.frame.midX) / (head.width + body.width)
        let dy = 2 * (head.midY - body.midY) / (head.height + body.height)
        #expect(hypot(dx, dy) <= 1, "The head should meet the body")
        let eye = ellipses.contains { $0.width < head.width / 3 && $0.width > 1 && head.frame.contains($0.frame) }
        #expect(eye, "Missing eye inside the head")
        let bill = shapes.contains {
            let beyondHead = head.frame.midX > body.frame.midX
                ? $0.frame.maxX > head.frame.maxX + 5 : $0.frame.minX < head.frame.minX - 5
            return beyondHead && $0.width > $0.height && $0.width < head.width && $0.frame.intersects(head.frame.insetBy(dx: -10, dy: 0))
        }
        #expect(bill, "Missing bill beside the head")
    }

    private func calibrate(_ host: ComputerUse, store: ConfigStore, id: String) async throws {
        let server = ComputerMCP(version: "eval", store: store, environment: host.environment)
        _ = try await server.call("computer_screenshot", arguments: ["request": .string(id)])
        let crop = try await server.call("computer_zoom", arguments: [
            "request": .string(id), "window_id": 17, "x1": 300, "y1": 0, "x2": 2000, "y2": 80,
        ])
        let data = try #require(crop?["data"]?.stringValue.flatMap { Data(base64Encoded: $0) })
        let bitmap = try #require(NSBitmapImageRep(data: data))
        #expect(bitmap.pixelsWide == 900 && bitmap.pixelsHigh == 80)
        let content = server.content(for: "computer_zoom", output: try #require(crop))
        #expect(content.arrayValue?.last?["text"]?.stringValue?.contains("900 × 80 pixels") == true)
        #expect(host.issue(usedTools: true) == nil && !host.needsRecovery)
        let result = try await server.call("computer_batch", arguments: [
            "request": .string(id), "window_id": 17, "steps": [
                ["action": "key", "key": "o"],
                ["action": "drag", "from_x": 400, "from_y": 360, "to_x": 720, "to_y": 510],
                ["action": "key", "key": "o"],
                ["action": "drag", "from_x": 680, "from_y": 260, "to_x": 800, "to_y": 380],
                ["action": "key", "key": "escape"],
            ],
        ])
        #expect(result?["_image"] != nil)
    }

    func speak(_ text: String, in home: URL, board: DesktopFixture, titles: [String]) async throws -> String {
        let wav = home.appending(path: "voice.wav")
        let say = Process()
        say.executableURL = URL(filePath: "/usr/bin/say")
        say.arguments = ["-v", "Samantha", "-r", "160", "-o", wav.path, "--file-format=WAVE", "--data-format=LEI16@16000", text]
        try say.run()
        say.waitUntilExit()
        try #require(say.terminationStatus == 0)
        let folder = home.appending(path: "engine")
        SpeechVocabularyStore(engineFolder: folder).syncEngineSettings(apps: [], windowTitles: titles)
        let engine = try await HexEngine(
            executable: URL(filePath: "/Applications/Hexpert.app/Contents/Helpers/hex"),
            supportFolder: folder, logURL: home.appending(path: "speech.log"))
        do {
            let model = "parakeet_v3"
            let installed = try await engine.models().contains { $0.id == model && $0.installed }
            try #require(installed)
            try await engine.prepare(model: model, language: "auto")
            let start = ContinuousClock.now
            let transcript = try await engine.transcribe(Data(contentsOf: wav), model: model, language: "auto")
            let time = ContinuousClock.now - start
            board.metrics["transcription"] = .string(time.description)
            print("Parakeet v3", time, transcript)
            try #require(!transcript.isEmpty)
            await engine.stop()
            return transcript
        } catch {
            await engine.stop()
            throw error
        }
    }

    func route(_ text: String, board: DesktopFixture, windows: [ComputerWindow]) async throws {
        let router = try makeDecisionEngine()
        do {
            let support = URL.applicationSupportDirectory.appending(path: "Hexpert/decision")
            if let local = DecisionModelStore(root: support).installed {
                let ready = try await router.configure(llamaServerPath: local.llamaServer.path, modelPath: local.model.path)
                try #require(ready)
            }
            var seen = Set<String>()
            var apps = windows.filter { seen.insert($0.bundleID).inserted }.map { DecisionApp(id: $0.bundleID, name: $0.app, running: true) }
            apps += ["Mail", "Messages", "Safari", "Contacts", "Notes"].map {
                DecisionApp(id: "example." + $0, name: $0, running: false)
            }
            let decision = await router.decide(
                text: text, apps: apps,
                focusedApp: windows.first?.app, windowTitle: windows.first?.title, computerUseAllowed: true, allowLocalBatch: true,
                recordingActive: false, meetingsEnabled: false, macIntegrations: MacIntegration.defaults)
            board.metrics["route"] = decision.raw
            board.desktopRequest = decision.desktopRequest
            let hint = await router.speculate(text: text, apps: apps, computerUseAllowed: true)
            board.metrics["desktopHint"] = .bool(hint.needsDesktop)
            try #require(hint.appID == nil || windows.contains { $0.bundleID == hint.appID })
            print("Router", decision.source, decision.decision, decision.latencyMs, "ms")
            try #require(decision.decision == .delegate && !decision.connector && decision.raw["error"] == nil)
            await router.stop()
        } catch {
            await router.stop()
            throw error
        }
    }

    private func enqueue(_ requests: [String], after id: UUID, board: DesktopFixture) async throws {
        let router = try makeDecisionEngine()
        var times: [JSONValue] = []
        for request in requests {
            let text = "Hexpert, " + request
            let outcome = await router.decide(
                text: text, apps: [], computerUseAllowed: true, recordingActive: false, meetingsEnabled: false,
                continuousMode: true, assistantBusy: true)
            if outcome.afterCurrent, board.conversation.enqueue(text, voice: nil, after: id) {
                times.append(.number(board.elapsed))
            }
        }
        await router.stop()
        board.metrics["queuedAt"] = .array(times)
        try #require(board.conversation.queuedCount == requests.count)
    }

    func run(
        _ text: String, host: ComputerUse, config: OverlayConfig, board: DesktopFixture,
        windows: () -> [ComputerWindow], home: URL, workflow: DesktopWorkflow? = nil
    ) async throws {
        let env = ProcessInfo.processInfo.environment
        let binary = try #require(env["HEXPERT_BINARY"])
        let listener = try ApprovalListener(
            path: home.appending(path: "approve.sock").path, isActive: { await board.authorize($0) },
            ask: { await board.ask($0) }, decide: { _ in false })
        defer { listener.stop() }
        var environment = host.environment
        environment[ApprovalListener.environmentKey] = listener.path
        environment["CFFIXED_USER_HOME"] = home.path
        environment["HOME"] = home.path
        var servers = [MCPServer(name: ComputerMCP.serverName, command: binary, args: ["computer"], env: environment)]
        var tools = ComputerMCP.toolNames(for: config.computerUse)
        if workflow != nil {
            let questions = home.appending(path: "questions")
            var isolated = config
            isolated.macIntegrations = MacIntegration.defaults.mapValues { _ in false }
            try ConfigStore(url: questions.appending(path: ".config/hexpert/config.json")).save(isolated)
            let actions = PermissionPolicy.actionTools(for: isolated)
            try #require(Set(actions) == ["ask_user", "plan_setup"])
            tools += actions
            servers.append(MCPServer(name: "hexpert-actions", command: binary, args: ["actions"], env: [
                ApprovalListener.environmentKey: listener.path, "CFFIXED_USER_HOME": questions.path, "HOME": questions.path,
            ]))
        }
        let workspace = home.appending(path: "work")
        try FileManager.default.createDirectory(at: workspace, withIntermediateDirectories: true)
        var spec = try #require(config.agents.first)
        let model = try #require(env["HEXPERT_MODEL"])
        let effort = try #require(env["HEXPERT_EFFORT"])
        board.metrics["providerID"] = .string(spec.id)
        board.metrics["requested"] = ["model": .string(model), "effort": .string(effort)]
        spec.options["model"] = model
        var child = await ShellEnvironment.forAgents()
        switch spec.id {
        case "codex":
            spec.options["fast-mode"] = "on"
            child["CODEX_HOME"] = home.appending(path: "codex").path
        case "claude":
            spec.options["mode"] = "default"
            child["CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC"] = "1"
            child["CLAUDE_CODE_DISABLE_AUTO_MEMORY"] = "1"
        case "grok":
            spec.args.insert(contentsOf: ["--no-memory", "--no-subagents", "--disable-web-search"], at: 0)
        case "antigravity":
            spec.args += ["--disable-telemetry", "--include-default-customizations=false", "--sandbox"]
        default: throw ToolError("Unsupported simulation provider.")
        }
        spec.args = ["-C", workspace.path, spec.command] + spec.args
        spec.command = "/usr/bin/env"
        board.requestStart = .now
        let session = try AgentSession(
            spec: spec, environment: child, logURL: home.appending(path: "provider.log"), allowedTools: tools)
        do {
            let options = try await session.start(cwd: workspace, mcpServers: servers)
            let modelOption = try #require(options.first { $0.category == "model" })
            let effortOption = try #require(options.first { $0.category == "thought_level" })
            try #require(effortOption.choices.contains { $0.value == effort })
            if effortOption.currentValue != effort {
                try await session.setOption(effortOption.id, to: effort)
            }
            let accepted = await session.optionValues
            print("Provider", spec.id, accepted)
            board.metrics["provider"] = .object(accepted.mapValues(JSONValue.string))
            try #require(accepted[modelOption.id] == model && accepted[effortOption.id] == effort)
            board.metrics["setupSeconds"] = .number(board.elapsed)
            let primer = Prompts.assistantPrimer(
                name: config.name, about: "", knowledge: [], facts: "", tools: tools, terminal: "Terminal", autonomous: true)
            let preparing = board.elapsed
            _ = try await session.prime(primer)
            board.metrics["primeSeconds"] = .number(board.elapsed - preparing)
            board.requestStart = .now
            var turns: [JSONValue] = []
            let followups = workflow?.subsequentRequests ?? []
            for index in 0...followups.count {
                let request: String
                if index == 0 { request = text }
                else if workflow == .queued {
                    let next = board.conversation.nextQueued()
                    request = try #require(next?.text)
                }
                else { request = followups[index - 1] }
                let turn = board.conversation.begin(UUID(), agent: spec.id)
                board.conversation.start(turn.id)
                let requestID = turn.toolID
                let current = windows()
                let answering = board.pendingQuestion?.question
                board.pendingQuestion = nil
                if index > 0 {
                    if workflow == .correction {
                        board.desktopRequest = nil
                        if await session.needsCancelBeforeRedirect(hasReview: false) {
                            let stopped = await session.cancelTurn()
                            try #require(stopped)
                        }
                        board.metrics["route"] = ["action": "correction"]
                        board.metrics["desktopHint"] = nil
                    } else if answering != nil {
                        board.desktopRequest = board.desktopRequest?.afterClarification
                        board.metrics["route"] = ["action": "answer"]
                        board.metrics["desktopHint"] = nil
                    } else {
                        try await route(request, board: board, windows: current)
                    }
                }
                host.beginTurn(requestID: requestID, focused: Task { current.first }, desktopRequest: board.desktopRequest)
                let start = board.elapsed
                board.deniedRequests = 0
                let visual = try await host.initialWindow(in: current, front: current.first)
                let visible = windows()
                let titles = OpenWindowsContext.summarize(visible, focusedID: visible.first?.id)
                let context = visual.map { "[window_id=\($0.id)] \($0.displayName)" }
                let prompt = Prompts.task(request, at: .now, requestID: requestID, answering: answering,
                                          screenContext: context, openWindows: titles, requestedWindow: board.desktopRequest?.contextWindow)
                var image: AgentSession.PromptImage?
                if await session.supportsImage, let window = visual, let jpeg = await host.captureFrame?(window) {
                    image = AgentSession.PromptImage(data: jpeg)
                }
                var reply = ""
                let stream = try await session.redirect(prompt, image: image)
                if workflow == .queued && index == 0 {
                    try await enqueue(followups, after: turn.id, board: board)
                }
                for try await update in stream {
                    if board.metrics["firstUpdateSeconds"] == nil {
                        board.metrics["firstUpdateSeconds"] = .number(board.elapsed)
                    }
                    if workflow == .correction && index == 0 && !board.inputs.isEmpty {
                        board.metrics["interruptedAt"] = .number(board.elapsed)
                        host.endTurn()
                        break
                    }
                    if case .text(let text) = update { reply += text }
                }
                let usedTools = board.conversation.current?.usedTools == true
                let issue = board.pendingQuestion == nil ? host.issue(usedTools: usedTools) : nil
                let completed = issue == nil && board.pendingQuestion == nil && !reply.isEmpty
                board.conversation.finish(turn.id, at: .now, completed: completed)
                if let question = board.pendingQuestion {
                    reply += "\n" + ([question.question] + question.choices).joined(separator: " ")
                }
                board.metrics["reply"] = .string(reply)
                let duration = board.elapsed - start
                turns.append(["request": .string(request), "reply": .string(reply), "seconds": .number(duration),
                              "route": board.metrics["route"] ?? .null, "desktopHint": board.metrics["desktopHint"] ?? .null,
                              "image": .bool(image != nil), "inputCount": .number(Double(board.inputs.count)),
                              "usedTools": .bool(usedTools), "issue": issue.map { .string($0.rawValue) } ?? .null,
                              "deniedRequests": .number(Double(board.deniedRequests)), "context": context.map(JSONValue.string) ?? .null,
                              "question": board.pendingQuestion.map { .string($0.question) } ?? .null])
                board.metrics["turns"] = .array(turns)
                print("Reply after", duration, "seconds", reply)
                if workflow == .queued, !completed { break }
                if workflow == .resume, board.pendingQuestion == nil { break }
                if workflow == .correction, board.metrics["interruptedAt"] == nil { break }
            }
            board.metrics["responseSeconds"] = .number(board.elapsed)
            await session.stop()
        } catch {
            await session.stop()
            throw error
        }
    }
}
