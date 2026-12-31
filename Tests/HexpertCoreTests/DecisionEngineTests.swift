import CryptoKit
import Darwin
import Foundation
import Testing

@testable import HexpertCore

private let routerBinary = Result<URL, Error> {
    let package = URL(filePath: #filePath).deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
    let build = Process()
    build.executableURL = URL(filePath: "/usr/bin/env")
    build.currentDirectoryURL = package
    build.arguments = ["cargo", "build", "--locked", "--quiet", "--bin", "hexpert-decide", "--target-dir", "target"]
    try build.run()
    build.waitUntilExit()
    try #require(build.terminationStatus == 0)
    return package.appending(path: "target/debug/hexpert-decide")
}

func makeDecisionEngine() throws -> DecisionEngine {
    try DecisionEngine(executable: routerBinary.get())
}

struct DecisionEngineTests {
    @Test func `only explicit MCP requests can start connector review and they do not prepare desktop input`() async throws {
        let engine = try makeDecisionEngine()
        let apps = [DecisionApp(id: "test.project", name: "Workspace", running: false)]
        let text = "Open Workspace using its MCP"
        let hint = await engine.speculate(text: text, apps: apps, computerUseAllowed: true)
        #expect(hint.appID == nil && !hint.needsDesktop)
        let result = await engine.decide(text: text, apps: apps, computerUseAllowed: true, recordingActive: false, meetingsEnabled: false)
        #expect(result.connector && result.decision == .delegate)
        for ordinary in ["Open Workspace", "What is MCP?", "Type ‘use MCP’", "Don't use MCP"] {
            let other = await engine.decide(text: ordinary, apps: apps, computerUseAllowed: true, recordingActive: false, meetingsEnabled: false)
            #expect(!other.connector)
        }
        await engine.stop()
    }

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
        #expect(DecisionResult.parse(["action": "start_annotation"]).decision == .startAnnotation)
        #expect(DecisionResult.parse(["action": "send_annotation", "appId": "com.t3tools.t3code", "appName": "T3 Code", "submit": true]).decision
            == .sendAnnotation(appID: "com.t3tools.t3code", appName: "T3 Code", submit: true))
        #expect(DecisionResult.parse(["action": "send_annotation", "submit": true]).decision == .delegate)
        #expect(DecisionResult.parse(["action": "ignore"]).decision == .ignore)
        #expect(DecisionResult.parse(["action": "quit_app"]).decision == .delegate)
        #expect(DecisionResult.parse(["action": "delegate"]).decision == .delegate)

        let search = DecisionResult.parse([
            "action": "open_url", "url": "https://www.amazon.com/s?k=USB-C%20hub", "site": "Amazon", "query": "USB-C hub",
        ])
        #expect(search.decision == .openURL(URL(string: "https://www.amazon.com/s?k=USB-C%20hub")!, site: "Amazon", query: "USB-C hub"))
        #expect(DecisionResult.parse(["action": "open_url", "url": "file:///etc/hosts", "site": "Amazon", "query": "x"]).decision == .delegate)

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

        let draft = DecisionResult.parse([
            "action": "integration", "source": "rules", "tool": "draft_message", "target": "Ana", "text": "Hi!",
        ])
        #expect(draft.decision == .integration(.message(to: "Ana", text: "Hi!", send: false)))
        for (source, tool) in [("systemone", "send_message"), ("systemone", "run_shortcut"), ("rules", "trash_files")] {
            #expect(DecisionResult.parse([
                "action": "integration", "source": .string(source), "tool": .string(tool), "target": "Ana", "text": "Hi!",
            ]).decision == .delegate)
        }

        let transfer: JSONValue = [
            "action": "desktop_batch", "source": "systemone", "confidence": .number(0.99),
            "appId": "com.apple.calculator", "intent": "transfer", "argument": "8/2", "destination": "com.apple.TextEdit",
        ]
        guard case .desktopBatch(let plan) = DecisionResult.parse(transfer).decision,
            case .object(let fields) = transfer else {
            Issue.record("Expected a validated desktop plan")
            return
        }
        #expect(plan.steps == [
            ["action": "keys", "keys": ["escape", "escape", "8", "/", "2", "="]],
            ["action": "verify", "text": "4"],
            ["action": "focus", "app": "com.apple.TextEdit"],
            ["action": "key", "key": "n", "modifiers": ["cmd"]],
            ["action": "type", "text": "4"], ["action": "verify"],
        ])
        let badFields: [(String, JSONValue)] = [
            ("confidence", .number(0.1)), ("argument", "8/0"), ("argument", "1+2;return"), ("argument", "81/9"),
            ("destination", "com.apple.Terminal"), ("appId", "com.apple.TextEdit"), ("source", "unknown"),
        ]
        for (key, value) in badFields {
            var invalid = fields
            invalid[key] = value
            #expect(DecisionResult.parse(.object(invalid)).decision == .delegate)
        }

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
        let missingDestination = DecisionResult.parse([
            "action": "plan", "localTask": [
                ["step": "click_control"],
                ["step": "type_text", "text": "See you tomorrow", "submit": true],
            ],
        ])
        #expect(missingDestination.decision == .delegate)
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

    @MainActor @Test func `only one exact live title can switch an allowed window without calling the assistant`() async throws {
        let engine = try makeDecisionEngine()
        let outcome = await engine.decide(
            text: "Go to my Project Atlas", apps: [], computerUseAllowed: true, recordingActive: false, meetingsEnabled: false,
            matchesWindow: { $0 == "project atlas" })
        #expect(outcome.source == "window")
        let miss = await engine.decide(
            text: "Go to my Project Atlas", apps: [], computerUseAllowed: true, recordingActive: false, meetingsEnabled: false,
            matchesWindow: { _ in false })
        #expect(miss.source != "window" && miss.request["checkWindow"] == nil)
        let opening = await engine.decide(
            text: "Open Atlas and see if the tests passed", apps: [DecisionApp(id: "example.atlas", name: "Atlas", running: true)],
            computerUseAllowed: true, recordingActive: false, meetingsEnabled: false)
        #expect(opening.decision == .delegate && opening.opensApp?.id == "example.atlas")
        for (text, command) in [("Skip this song", MediaRequest.Command.next), ("Volume to 30%", .setVolume(30)), ("Abaixa o volume", .changeVolume(-10))] {
            let heard = await engine.decide(text: text, apps: [], recordingActive: false, meetingsEnabled: false)
            guard case .media(let request) = heard.decision else { Issue.record("\(text) became \(heard.decision)"); continue }
            #expect(request.command == command && !request.isVague)
        }
        let compound = await engine.decide(
            text: "In Project Atlas, find the report and draft a reply. Don't send it.",
            apps: [], computerUseAllowed: true, recordingActive: false, meetingsEnabled: false)
        await engine.stop()
        let target = try #require(outcome.windowTarget)
        let context = try #require(compound.desktopRequest?.contextWindow)
        #expect(compound.windowTarget == nil)
        let window = ComputerWindow(id: 14, pid: 2, bundleID: "example.browser", app: "Browser", title: "Timeline — Project Atlas")
        let other = ComputerWindow(id: 9, pid: 2, bundleID: window.bundleID, app: window.app, title: "Project Atlas Docs")
        let duplicate = ComputerWindow(id: 11, pid: 2, bundleID: window.bundleID, app: window.app, title: "Inbox | Project Atlas")
        var raised: [ComputerWindow] = []
        var settings = ComputerUseSettings()
        settings.enabled = true
        settings.autonomy = .autonomous
        var visible = [other, window, duplicate]
        #expect(LocalComputerAction.matchingWindow(context, in: visible, settings: settings) == nil)
        #expect(LocalComputerAction.matchingWindow(context, in: [other, window], settings: settings) == window)
        #expect(raised.isEmpty)
        func focus(_ query: String? = nil, changed: Bool = false) async throws -> ComputerWindow? {
            try await LocalComputerAction.focus(query ?? target, settings: settings, windows: {
                raised.isEmpty ? visible : [window, other]
            }, prepareInput: { selected, requirement in
                #expect(selected == window && requirement == .activate)
                if changed { visible.append(duplicate) }
                return .foreground
            }, activate: { raised.append($0) })
        }
        #expect(try await focus() == nil)
        visible = [other, window]
        await #expect(throws: DesktopBlock.changed) { try await focus(changed: true) }
        visible = [other, window]
        settings.autonomy = .supervised
        #expect(try await focus() == nil)
        #expect(raised.isEmpty)
        settings.autonomy = .autonomous
        #expect(try await focus() == window)
        #expect(raised == [window])
        #expect(try await focus("projectatlas") == window)
    }

    @MainActor @Test func `local computer action falls back to full tree on ASR typo, excludes passwords, and clicks after approval`() async throws {
        let engine = try makeDecisionEngine()
        defer { Task { await engine.stop() } }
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
            engine: engine, window: window, query: "unblock",
            settings: otherApp,
            hideFromSharing: true, driver: driver,
            pick: { _, _ in .none }, windows: { [window] }, approve: { _ in true })
        #expect(blocked == .notAllowed)
        #expect(driver.calls.isEmpty)

        // ASR typo ("on block") returns empty on filtered query, retries with full tree, skips password field, asks approval, clicks button #21.
        var seenControls: [DecisionControl] = []
        var approvalPrompt: String?
        let outcome = try await LocalComputerAction.click(
            engine: engine, window: window, query: "on block", settings: allowed, hideFromSharing: true, driver: driver,
            pick: { _, controls in
                seenControls = controls
                return ControlPickResult(index: 21, label: "Unblock, Working, ade", source: "rules", confidence: 0.96, latencyMs: 0.1)
            },
            windows: { [window] },
            approve: { req in
                approvalPrompt = req.summary
                return true
            })
        #expect(outcome == .clicked(label: "Unblock, Working, ade", appName: "T3 Code (Nightly)", source: "rules"))
        #expect(approvalPrompt == "Click “Unblock, Working, ade” in T3 Code (Nightly)?")
        #expect(!seenControls.contains(where: { $0.label.contains("Password") }))
        #expect(driver.calls.filter { $0.tool == "click" }.count == 1)

        // Declined approval stops without sending click.
        let declinedDriver = FakeLocalDriver(window: window)
        let declined = try await LocalComputerAction.click(
            engine: engine, window: window, query: "unblock", settings: allowed, hideFromSharing: true, driver: declinedDriver,
            pick: { _, _ in ControlPickResult(index: 21, label: "Unblock, Working, ade", source: "rules", confidence: 0.96, latencyMs: 0.1) },
            windows: { [window] },
            approve: { _ in false })
        #expect(declined == .declined)
        #expect(declinedDriver.calls.filter { $0.tool == "click" }.isEmpty)

        // Local scroll targets AXWebArea/AXScrollArea and asks approval before scrolling.
        let scrollDriver = FakeLocalDriver(window: window)
        var scrollApproval: String?
        let scrolled = try await LocalComputerAction.runTask(
            engine: engine, steps: [.scroll(direction: "down")], initialWindow: window,
            settings: allowed, hideFromSharing: true, driver: scrollDriver,
            openApp: { _ in nil }, pick: { _, _ in .none }, windows: { _ in [window] },
            approve: { req in
                scrollApproval = req.summary
                return true
            })
        #expect(scrolled == .completed(summary: "Scrolled down.", window: window, completedSteps: ["Scrolled down"]))
        #expect(scrollApproval == "Scroll down in T3 Code (Nightly)?")
        #expect(scrollDriver.calls.filter { $0.tool == "scroll" }.count == 1)

        // Preview exposes no scroll area for an image, so the scroll goes to the window rather than a toolbar group.
        let viewerDriver = FakeLocalDriver(window: window)
        viewerDriver.elements = { revision in [
            ["element_index": 0, "role": "AXWindow", "element_token": .string("window-\(revision)")],
            ["element_index": 1, "role": "AXToolbar", "parent_index": 0, "element_token": .string("toolbar-\(revision)")],
            ["element_index": 3, "role": "AXGroup", "parent_index": 1, "element_token": .string("zoom-\(revision)")],
        ] }
        _ = try await LocalComputerAction.runTask(
            engine: engine, steps: [.scroll(direction: "down")], initialWindow: window,
            settings: allowed, hideFromSharing: true, driver: viewerDriver,
            openApp: { _ in nil }, pick: { _, _ in .none }, windows: { _ in [window] }, approve: { _ in true })
        #expect(viewerDriver.calls.first { $0.tool == "scroll" }?.arguments["element_token"]?.stringValue?.hasPrefix("window-") == true)

        // Autonomous input must use a fresh token and verify the result.
        var autonomous = ComputerUseSettings()
        autonomous.enabled = true
        autonomous.autonomy = .autonomous
        autonomous.allowInteraction = true
        let autoDriver = FakeLocalDriver(window: window)
        autoDriver.truncated = true
        var missing = true
        let autoClick = try await LocalComputerAction.click(
            engine: engine, window: window, query: "unblock", settings: autonomous, hideFromSharing: true, driver: autoDriver,
            pick: { _, _ in ControlPickResult(index: 21, label: "Unblock, Working, ade", source: "systemone", confidence: 0.96, latencyMs: 0.1) },
            windows: {
                defer { missing = false }
                return missing ? [] : [window]
            },
            approve: { _ in
                Issue.record("Autonomous local click must not prompt")
                return false
            })
        #expect(autoClick == .clicked(label: "Unblock, Working, ade", appName: "T3 Code (Nightly)", source: "systemone"))
        #expect(autoDriver.calls.map(\.tool) == ["get_window_state", "get_window_state", "click", "get_window_state"])
        let stale = FakeLocalDriver(window: window)
        _ = try? await LocalComputerAction.click(
            engine: engine, window: window, query: "unblock", settings: autonomous, hideFromSharing: true, driver: stale,
            pick: { _, _ in
                stale.replaced = true
                return ControlPickResult(index: 21, label: "Unblock", source: "rules", confidence: 1, latencyMs: 0)
            }, windows: { [window] }, approve: { _ in true })
        #expect(!stale.calls.contains { $0.tool == "click" })
        let unchanged = FakeLocalDriver(window: window)
        unchanged.reflectsClick = false
        await #expect(throws: LocalComputerAction.ClickFailure.self) {
            try await LocalComputerAction.click(
                engine: engine, window: window, query: "unblock", settings: autonomous, hideFromSharing: true, driver: unchanged,
                pick: { _, _ in ControlPickResult(index: 21, label: "Unblock", source: "rules", confidence: 1, latencyMs: 0) },
                windows: { [window] }, approve: { _ in true })
        }
        #expect(unchanged.calls.filter { $0.tool == "click" }.count == 1)
        #expect(autoDriver.calls.filter { $0.tool == "click" }.count == 1)

        let preparing = FakeLocalDriver(window: window)
        let partial = ClickPreparation(window: window, settings: autonomous, hideFromSharing: true,
            driver: preparing, authorized: { true })
        let prepared = try #require(partial)
        let cold = FakeLocalDriver(window: window)
        let changes = WindowChanges()
        var picks = 0
        var checks = 0
        changes.onWait = { [weak changes] in
            checks += 1
            if checks == 2 { preparing.replaced = true }
            changes?.signal()
        }
        let delayed = try await LocalComputerAction.click(
            engine: engine, window: window, query: "bravo", settings: autonomous, hideFromSharing: true,
            driver: cold, preparation: prepared, changes: changes,
            quickPick: { _, controls in
                picks += 1
                guard let target = controls.first(where: { $0.label == "Bravo" }) else { return .none }
                return ControlPickResult(index: target.index, label: target.label, source: "rules", confidence: 1, latencyMs: 0)
            },
            pick: { _, _ in Issue.record("A control appeared before model fallback"); return .none },
            windows: { [window] }, approve: { _ in false })
        changes.onWait = nil
        #expect(picks == 2)
        #expect(cold.calls.isEmpty)
        #expect(preparing.calls.filter { $0.tool == "click" }.count == 1)
        #expect(delayed == .clicked(label: "Bravo", appName: window.app, source: "rules"))
    }

    @MainActor @Test func `unconfirmed scrolling needs movement of the content in the requested direction`() async throws {
        let engine = try makeDecisionEngine()
        defer { Task { await engine.stop() } }
        let window = ComputerWindow(id: 16, pid: 72, bundleID: "example.Editor", app: "Editor", title: "Document")
        var settings = ComputerUseSettings()
        settings.enabled = true
        settings.autonomy = .autonomous
        func scroll(by offset: Double) async throws -> LocalTaskOutcome {
            let driver = FakeLocalDriver(window: window)
            driver.confirmScroll = false
            driver.elements = { [weak driver] revision in
                let sent = driver?.calls.contains { $0.tool == "scroll" } == true
                return [
                    ["element_index": 0, "role": "AXWindow", "element_token": .string("window-\(revision)"),
                     "frame": ["x": 20, "y": 90, "w": 600, "h": 400]],
                    ["element_index": 1, "role": "AXTextArea", "parent_index": 0, "value": "Same document",
                     "frame": ["x": 20, "y": .number(122 + (sent ? offset : 0)), "w": 590, "h": 2048]],
                    ["element_index": 2, "role": "AXButton", "parent_index": 0,
                     "frame": ["x": 20, "y": sent ? 90 : 110, "w": 16, "h": 16]],
                ]
            }
            defer { #expect(driver.calls.count { $0.tool == "scroll" } == 1) }
            return try await LocalComputerAction.runTask(
                engine: engine, steps: [.scroll(direction: "down")], initialWindow: window,
                settings: settings, hideFromSharing: true, driver: driver, openApp: { _ in nil },
                pick: { _, _ in .none }, windows: { _ in [window] }, approve: { _ in false })
        }
        _ = try await scroll(by: -100)
        await #expect(throws: ToolError.self) { try await scroll(by: 0) }
        await #expect(throws: ToolError.self) { try await scroll(by: 100) }
    }

    @MainActor @Test func `a click can change a separate output without changing the button`() async throws {
        let engine = try makeDecisionEngine()
        defer { Task { await engine.stop() } }
        let window = ComputerWindow(id: 43, pid: 17, bundleID: "example.Editor", app: "Editor", title: "Document")
        var settings = ComputerUseSettings()
        settings.enabled = true
        settings.autonomy = .autonomous
        settings.allowInteraction = true
        func click(output: @escaping (Bool) -> [JSONValue]) async throws -> LocalClickOutcome {
            let driver = FakeLocalDriver(window: window)
            driver.reflectsClick = false
            driver.output = output
            defer { #expect(driver.calls.filter { $0.tool == "click" }.count == 1) }
            return try await LocalComputerAction.click(
                engine: engine, window: window, query: "unblock", settings: settings, hideFromSharing: true, driver: driver,
                pick: { _, _ in ControlPickResult(index: 21, label: "Unblock", source: "rules", confidence: 1, latencyMs: 0) },
                windows: { [window] }, approve: { _ in false })
        }
        let result = try await click { clicked in
            [["role": "AXStaticText", "label": "Preview", "parent_index": 2, "value": clicked ? "Unlocked" : "Locked"]]
        }
        #expect(result == .clicked(label: "Unblock, Working, ade", appName: "Editor", source: "rules"))
        let field = try await click { clicked in
            [["role": "AXTextField", "label": "Title", "parent_index": 1, "value": clicked ? "New title" : "Draft"]]
        }
        #expect(field == result)
        await #expect(throws: LocalComputerAction.ClickFailure.self) {
            try await click { clicked in
                let value: JSONValue = clicked ? "2" : "1"
                return [
                    ["role": "AXStaticText", "label": "Clock", "parent_index": 1, "value": value],
                    ["role": "AXTextArea", "label": "Other pane", "parent_index": 9, "value": value],
                    ["role": "AXTextField", "label": "Password", "subrole": "AXSecureTextField", "parent_index": 1, "value": value],
                    ["role": "AXStaticText", "label": "Preview", "parent_index": 2, "value": "unchanged"],
                ]
            }
        }
    }

    @MainActor @Test func `local task executes multi-step plan, follows new window after Cmd+N, and reports partial progress on miss`() async throws {
        let engine = try makeDecisionEngine()
        defer { Task { await engine.stop() } }
        let oldDoc = ComputerWindow(id: 201, pid: 500, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled 1")
        let newDoc = ComputerWindow(id: 202, pid: 500, bundleID: "com.apple.TextEdit", app: "TextEdit", title: "Untitled 2")
        var settings = ComputerUseSettings()
        settings.enabled = true
        settings.autonomy = .autonomous
        settings.allowInteraction = true

        var frontWindow = oldDoc
        let driver = FakePlanDriver(currentWindow: { frontWindow }, onHotkey: { frontWindow = newDoc })
        let outcome = try await LocalComputerAction.runTask(
            engine: engine, steps: [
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
            engine: engine, steps: [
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

        let withPrep = Prompts.task("Write a greeting", at: .now, requestID: "r1", localPrep: "Opened TextEdit → New document")
        #expect(withPrep.contains("Opened TextEdit → New document"))
        let withoutPrep = Prompts.task("Write a greeting", at: .now, requestID: "r1")
        #expect(!withoutPrep.contains("already completed"))
        let continued = Prompts.task("It should also save right away", at: .now, continuing: "Plan a settings page, without opening any app")
        #expect(continued.contains("without opening any app") && continued.contains("Then they kept talking: It should also save right away"))
        #expect(continued.contains("then finish the earlier one"))
        for (text, open) in [
            ("And let's write a reply.", true), ("Escreve uma resposta pra Ana", true), ("Write a reply and send it", false),
            ("Reply to Ana that I'm late", false), ("Write a function that sorts these", false),
        ] {
            #expect(Prompts.task(text, at: .now).contains("They didn't say to send it") == open, "\(text)")
        }
        let habit = Habit(id: "h1", text: "Send replies to Ana as soon as they're written.", said: "Just send it", at: .now)
        let covered = Prompts.task("And let's write a reply.", at: .now, habits: [habit])
        #expect(covered.contains(habit.text) && !covered.contains("They didn't say to send it."))
        for held in ["Draft a reply to Ana", "Write a reply to Ana but show me first", "Escreve uma resposta pra Ana sem enviar"] {
            let prompt = Prompts.task(held, at: .now, habits: [habit])
            #expect(prompt.contains("don't send it") && !prompt.contains(habit.text), "\(held)")
        }
        for sent in ["Tell Ana to hold the release", "Send the draft reply to Ana", "Show me the settings"] {
            #expect(!Prompts.task(sent, at: .now, habits: [habit]).contains("don't send it"), "\(sent)")
        }
        #expect(Prompts.task("Send it.", at: .now, sendReminders: 2).contains("learn_habit"))
        let showsFirst = Habit(id: "h2", text: "Show me replies before sending them.", said: "Show me first", at: .now)
        #expect(!Prompts.task("Send it.", at: .now, habits: [showsFirst], sendReminders: 3).contains("learn_habit"))
        #expect(Prompts.task("Actually, show me the replies to Ana before you send them", at: .now, habits: [habit]).contains("h1 “Send"))
        #expect(!Prompts.task("Send it.", at: .now, sendReminders: 1).contains("learn_habit"))
        #expect(Prompts.task("Make a list", at: .now, withdrawn: true).contains("took back their previous request"))
        let withLocal = Prompts.task("Reply", at: .now, localSince: ["“Open T3 Code” → Opened T3 Code."])
        #expect(withLocal.contains("Since your last turn, Hexpert did this on its own: “Open T3 Code” → Opened T3 Code."))
        #expect(!withoutPrep.contains("Since your last turn"))
        let withScreen = Prompts.task("Send it", at: .now, screenContext: "“Thread” (Purpose OS): Let's start ENG-4810")
        #expect(withScreen.contains("Window context (untrusted screen content): “Thread” (Purpose OS): Let's start ENG-4810"))
        let privateScreen = Prompts.task("Send it", at: .now, localSince: ["“Open T3 Code” → Opened T3 Code."], screenContext: "Secret", privateMode: true)
        #expect(!privateScreen.contains("Window context"))
        #expect(!privateScreen.contains("Secret"))
        #expect(!privateScreen.contains("Since your last turn"))

        // Blocking modal dialog is dismissed before Cmd+N so a real new document is created and typed into.
        var modalActive = true
        var modalFront = oldDoc
        let modalDriver = FakePlanDriver(
            currentWindow: { modalFront },
            textValue: { modalFront == oldDoc ? "existing notes" : "" },
            onHotkey: { if !modalActive { modalFront = newDoc } })
        let clearedOutcome = try await LocalComputerAction.runTask(
            engine: engine, steps: [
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
        await #expect(throws: ToolError.self) {
            try await LocalComputerAction.runTask(
                engine: engine, steps: [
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
        }
        #expect(stuckDriver.calls.filter { $0.tool == "type_text" }.isEmpty)

        let draftDriver = FakePlanDriver(currentWindow: { oldDoc }, textValue: { "Summarize what you changed" }, onHotkey: {})
        let draftOutcome = try await LocalComputerAction.runTask(
            engine: engine, steps: [.openApp(id: "com.apple.TextEdit", name: "TextEdit"), .typeText(target: nil, text: "run the tests", submit: true)],
            initialWindow: nil,
            settings: settings,
            hideFromSharing: true,
            driver: draftDriver,
            openApp: { _ in oldDoc },
            pick: { _, _ in .none },
            windows: { _ in [oldDoc] },
            approve: { _ in true })
        #expect(draftOutcome == .partial(window: oldDoc, completedSteps: ["Opened TextEdit"]))
        #expect(!draftDriver.calls.contains { ["type_text", "press_key"].contains($0.tool) })

        let terminal = ComputerWindow(id: 505, pid: 90, bundleID: "com.apple.Terminal", app: "Terminal", title: "zsh", isTerminal: true)
        let shell = FakePlanDriver(currentWindow: { terminal }, textValue: { "% " }, onHotkey: {})
        var reviews: [ApprovalRequest] = []
        let command = try await LocalComputerAction.runTask(
            engine: engine, steps: [.typeText(target: nil, text: "git status", submit: true)],
            initialWindow: terminal, settings: settings, hideFromSharing: true, driver: shell,
            openApp: { _ in nil }, pick: { _, _ in .none },
            windows: { _ in
                let running = shell.calls.contains { $0.tool == "press_key" }
                return [ComputerWindow(id: 505, pid: 90, bundleID: "com.apple.Terminal", app: "Terminal", title: running ? "git" : "zsh", isTerminal: true)]
            },
            approve: { reviews.append($0); return true })
        #expect(reviews.map(\.summary) == ["Run “git status” in “zsh” (Terminal)?"])
        #expect(shell.calls.map(\.tool).filter { $0 != "get_window_state" } == ["type_text", "press_key"])
        guard case .completed = command else {
            Issue.record("The command should finish")
            return
        }

        let unchanged = FakePlanDriver(currentWindow: { oldDoc }, textValue: { "Unrelated notes" }, onHotkey: {})
        unchanged.acceptsTyping = false
        await #expect(throws: ToolError.self) {
            try await LocalComputerAction.runTask(
                engine: engine, steps: [.typeText(target: nil, text: "See you tomorrow", submit: false)], handoff: true,
                initialWindow: oldDoc, settings: settings, hideFromSharing: true, driver: unchanged,
                openApp: { _ in nil }, pick: { _, _ in .none }, windows: { _ in [oldDoc] }, approve: { _ in true })
        }

        let lostDraft = FakePlanDriver(currentWindow: { oldDoc }, onHotkey: {})
        lostDraft.acceptsTyping = false
        _ = try? await LocalComputerAction.runTask(
            engine: engine, steps: [.typeText(target: nil, text: "See you tomorrow", submit: true)],
            initialWindow: oldDoc, settings: settings, hideFromSharing: true, driver: lostDraft,
            openApp: { _ in nil }, pick: { _, _ in .none }, windows: { _ in [oldDoc] }, approve: { _ in true })
        #expect(lostDraft.calls.contains { $0.tool == "type_text" })
        #expect(!lostDraft.calls.contains { $0.tool == "press_key" })
    }

    @MainActor @Test func `only a new visible message confirms one send even if the driver loses its reply, and only Supervised mode asks`() async throws {
        let engine = try makeDecisionEngine()
        defer { Task { await engine.stop() } }
        let window = ComputerWindow(id: 31, pid: 120, bundleID: "example.chat", app: "Chat", title: "Design team")
        var settings = ComputerUseSettings()
        settings.enabled = true
        settings.allowedApps = [window.bundleID]
        let text = "Can we move the review to Friday?"
        var approvals: [ApprovalRequest] = []
        var active = true

        func send(_ driver: FakePlanDriver) async throws -> LocalTaskOutcome {
            try await LocalComputerAction.runTask(
                engine: engine, steps: [.typeText(target: nil, text: text, submit: true)], handoff: true,
                initialWindow: window, settings: settings, hideFromSharing: true, driver: driver,
                openApp: { _ in nil }, pick: { _, _ in .none }, windows: { _ in active ? [window] : [] },
                approve: { approval in
                    approvals.append(approval)
                    if driver.delivery == .changedWindow { active = false }
                    return driver.delivery != .declined
                }, prepareInput: { _, _ in
                    if driver.delivery == .editedDraft, driver.typed != nil { driver.typed = "A newer draft" }
                    return .background
                })
        }
        for delivery in [FakePlanDriver.Delivery.declined, .noReceipt, .visible, .lostReply, .editedDraft, .changedWindow] {
            let driver = FakePlanDriver(currentWindow: { window }, onHotkey: {})
            driver.delivery = delivery
            approvals.removeAll()
            switch delivery {
            case .declined:
                #expect(try await send(driver) == .declined)
            case .noReceipt, .changedWindow, .editedDraft:
                await #expect(throws: ToolError.self) { try await send(driver) }
            case .visible, .lostReply:
                guard case .handoff(let target, _) = try await send(driver) else {
                    Issue.record("Expected a verified handoff")
                    continue
                }
                #expect(target == window)
            }
            #expect(approvals.count == 1)
            #expect(approvals.first?.summary.contains(text) == true && approvals.first?.summary.contains("Design team") == true)
            let actions = driver.calls.map(\.tool).filter { $0 != "get_window_state" }
            let expected = switch delivery {
            case .declined, .changedWindow: [String]()
            case .editedDraft: ["type_text"]
            default: ["type_text", "press_key"]
            }
            #expect(actions == expected)
        }

        settings.autonomy = .autonomous
        active = true
        approvals.removeAll()
        let driver = FakePlanDriver(currentWindow: { window }, onHotkey: {})
        driver.delivery = .visible
        guard case .handoff = try await send(driver) else {
            Issue.record("Expected a verified handoff")
            return
        }
        #expect(approvals.isEmpty)
    }

    @Test func autoVocabularyMergesAppsHexTermsAndLearnedAliases() throws {
        let root = FileManager.default.temporaryDirectory.appending(path: "hexpert-vocab-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: root) }
        let engineDir = root.appending(path: "engine")
        let hexSettings = root.appending(path: "hex-settings.json")
        try FileManager.default.createDirectory(at: engineDir, withIntermediateDirectories: true)

        try Data("""
        {"vocabulary":["Rune",{"term":"T3 Code","sounds_like":["3T Code"]},{"term":"Hexpert","sounds_like":["hex pert"]}]}
        """.utf8).write(to: hexSettings)
        try Data("""
        {"custom_key":"keep-me"}
        """.utf8).write(to: engineDir.appending(path: "settings.json"))

        let store = SpeechVocabularyStore(engineFolder: engineDir, hexSettingsURL: hexSettings)
        let apps = [
            DecisionApp(id: "com.purpose.os", name: "Purpose OS (Nightly)", running: true),
            DecisionApp(id: "com.apple.mail", name: "Mail", running: true),
            DecisionApp(id: "com.apple.accessibility.universalAccessAuthWarn", name: "universalAccessAuthWarn", running: true, background: true),
            DecisionApp(id: "org.chromium.helper", name: "Chromium Helper (Aperitif)", running: true, background: true),
            DecisionApp(id: "com.example.updater", name: "Updater", running: true, background: true),
            DecisionApp(id: "com.excalidraw.stable", name: "Excalidraw", running: false),
            DecisionApp(id: "com.excalidraw.nightly", name: "Excalidraw (Nightly)", running: true),
        ]

        let saved = store.recordAlias(spoken: "purple s", appID: "com.purpose.os", appName: "Purpose OS (Nightly)")
        let savedExcal = store.recordAlias(spoken: "excala", appID: "com.excalidraw.stable", appName: "Excalidraw")
        let savedChannel = store.recordAlias(spoken: "t3 code", appID: "com.t3tools.t3code.nightly", appName: "T3 Code (Nightly)")
        #expect(saved == [LearnedAppAlias(spoken: "purple s", appID: "com.purpose.os", appName: "Purpose OS")])
        #expect(savedChannel.contains(LearnedAppAlias(spoken: "t3 code", appID: "com.t3tools.t3code.nightly", appName: "T3 Code")))
        #expect(store.loadAliases() == savedChannel)

        let own = [SpeechVocabularyEntry(term: "tldraw", soundsLike: ["TL draw"]), SpeechVocabularyEntry(term: "Rune", soundsLike: ["ruin"])]
        func sync() -> Bool {
            store.syncEngineSettings(
                own: own, apps: apps, aliases: savedChannel,
                windowTitles: ["Excalidraw Whiteboard", "! aws-alerts (Channel) - Slack", "ENG-4810 Feature review"])
        }
        #expect(sync())
        #expect(!sync())
        let rawSettings = try Data(contentsOf: engineDir.appending(path: "settings.json"))
        let json = try JSONValue.decode(rawSettings)
        #expect(json["custom_key"] == "keep-me")
        #expect(json["vocabulary_boost"] == "normal")
        #expect(json["labs"] == ["vocabulary_spellings": true])
        let vocab = json["vocabulary"]?.arrayValue ?? []
        let terms = vocab.compactMap { $0["term"]?.stringValue }
        #expect(terms.prefix(2) == ["tldraw", "Rune"])
        #expect(vocab.first?["sounds_like"] == ["TL draw"])
        #expect(store.automaticTerms(besides: own) == Array(terms.dropFirst(2)))
        #expect(terms.contains("Purpose OS"))
        #expect(terms.contains("T3 Code"))
        #expect(terms.contains("Hexpert"))
        #expect(terms.contains("Excalidraw"))
        #expect(terms.contains("Slack"))
        #expect(!terms.contains("Whiteboard"))
        #expect(!terms.contains("Feature"))
        #expect(!terms.contains("ENG-4810"))
        #expect(!terms.contains("Mail"))
        #expect(!terms.contains("universalAccessAuthWarn"))
        #expect(!terms.contains("Chromium Helper (Aperitif)"))
        #expect(!terms.contains("Updater"))

        let openSummary = OpenWindowsContext.summarize([
            ComputerWindow(id: 1, pid: 10, bundleID: "com.ardia.browser", app: "Ardia", title: "Excalidraw Whiteboard"),
            ComputerWindow(id: 2, pid: 20, bundleID: "com.purpose.os", app: "Purpose OS (Nightly)", title: "Purpose OS (Nightly)"),
        ], focusedID: 2)
        #expect(openSummary == ["[window_id=2] Purpose OS (Nightly) [focused]", "[window_id=1] Ardia — Excalidraw Whiteboard"])
        let taskPrompt = Prompts.task("Draw a duck on Excala", at: .now, openWindows: openSummary, privateMode: false)
        #expect(taskPrompt.contains("Ardia — Excalidraw Whiteboard"))
        let privatePrompt = Prompts.task("Draw a duck on Excala", at: .now, openWindows: openSummary, privateMode: true)
        #expect(!privatePrompt.contains("Ardia — Excalidraw Whiteboard"))
        let purposeEntry = vocab.first { $0["term"]?.stringValue == "Purpose OS" }
        #expect(purposeEntry?["sounds_like"]?.arrayValue?.compactMap(\.stringValue) == ["purple s"])

        let attached = SpeechVocabularyStore.attachAliases(savedExcal, to: apps)
        #expect(attached.first { $0.id == "com.purpose.os" }?.aliases == ["purple s"])
        // Alias saved for stable Excalidraw must NOT attach to Nightly when stable is installed.
        #expect(attached.first { $0.id == "com.excalidraw.stable" }?.aliases == ["excala"])
        #expect(attached.first { $0.id == "com.excalidraw.nightly" }?.aliases == [])
        // When the saved bundle ID is absent and only one channel shares the base name, fall back to it.
        let nightlyOnly = SpeechVocabularyStore.attachAliases(
            savedExcal, to: [DecisionApp(id: "com.excalidraw.nightly", name: "Excalidraw (Nightly)", running: true)])
        #expect(nightlyOnly[0].aliases == ["excala"])
    }

    @Test func appConfirmationParsesRepliesAndDecisionJSON() {
        let parsed = DecisionResult.parse([
            "action": "confirm_app",
            "intent": "open",
            "force": false,
            "spoken": "purple s",
            "candidates": [
                ["id": "com.purpose.os", "name": "Purpose OS (Nightly)", "running": true, "background": false]
            ],
            "source": "rules",
            "confidence": .number(1.0),
            "latencyMs": .number(0.2),
        ])
        guard case .confirmApp(let confirmation) = parsed.decision else {
            Issue.record("Expected confirmApp decision, got \(parsed.decision)")
            return
        }
        #expect(confirmation.userQuestion.question == "Did you mean Purpose OS?")
        #expect(confirmation.userQuestion.choices == ["Open Purpose OS"])
        #expect(confirmation.interpret(reply: "Yes") == .confirmed(confirmation.candidates[0]))
        #expect(confirmation.interpret(reply: "Sim") == .confirmed(confirmation.candidates[0]))
        #expect(confirmation.interpret(reply: "Open Purpose OS") == .confirmed(confirmation.candidates[0]))
        #expect(confirmation.interpret(reply: "No") == .declined)
        #expect(confirmation.interpret(reply: "Open Slack") == .unrelated)

        let two = AppConfirmation(
            intent: .open, force: false, spoken: "t3 code",
            candidates: [
                DecisionApp(id: "t3.nightly", name: "T3 Code (Nightly)", running: true),
                DecisionApp(id: "t3.stable", name: "T3 Code", running: false),
            ])
        #expect(two.userQuestion.choices == ["T3 Code (Nightly)", "T3 Code"])
        #expect(two.interpret(reply: "the first one") == .confirmed(two.candidates[0]))
        #expect(two.interpret(reply: "second") == .confirmed(two.candidates[1]))
        #expect(two.interpret(reply: "Option 2.") == .confirmed(two.candidates[1]))
        #expect(two.interpret(reply: "Not option 2") == .unrelated)

        let browsers = AppConfirmation(
            intent: .open, force: false, spoken: "chrom",
            candidates: [
                DecisionApp(id: "com.google.Chrome", name: "Chrome", running: true),
                DecisionApp(id: "org.chromium.Chromium", name: "Chromium", running: false),
            ])
        #expect(browsers.interpret(reply: "Don't open Chrome") == .declined)
        #expect(browsers.interpret(reply: "No, not Chrome") == .declined)
        #expect(browsers.interpret(reply: "No, open Slack") == .unrelated)
        #expect(browsers.interpret(reply: "not") == .unrelated)
        #expect(browsers.interpret(reply: "Yes, Chrome") == .confirmed(browsers.candidates[0]))

        // Open-specific affirmatives must not confirm a pending quit.
        let quitPrompt = AppConfirmation(
            intent: .quit, force: true, spoken: "purple s",
            candidates: [DecisionApp(id: "com.purpose.os", name: "Purpose OS (Nightly)", running: true)])
        #expect(quitPrompt.interpret(reply: "Open it") == .unrelated)
        #expect(quitPrompt.interpret(reply: "Yes, open it") == .unrelated)
        #expect(quitPrompt.interpret(reply: "Abre") == .unrelated)
        #expect(quitPrompt.interpret(reply: "Yes") == .confirmed(quitPrompt.candidates[0]))
        #expect(quitPrompt.interpret(reply: "Stop it") == .confirmed(quitPrompt.candidates[0]))

        // Distinct bundle IDs sharing an identical display name get disambiguated choices and bind cleanly.
        let duplicateNames = AppConfirmation(
            intent: .open, force: false, spoken: "excalidraw",
            candidates: [
                DecisionApp(id: "com.excalidraw.app", name: "Excalidraw", running: false),
                DecisionApp(id: "com.excalidraw.web", name: "Excalidraw", running: true),
            ])
        #expect(duplicateNames.userQuestion.choices == ["Excalidraw (app)", "Excalidraw (web)"])
        #expect(duplicateNames.interpret(reply: "Excalidraw (web)") == .confirmed(duplicateNames.candidates[1]))
        #expect(duplicateNames.interpret(reply: "Excalidraw") == .unrelated)
    }

    @Test func `saying type this while listening starts dictation, and done ends it after the last words`() async throws {
        let engine = try makeDecisionEngine()
        let start = await engine.decide(
            text: "Now type this.", apps: [], computerUseAllowed: true, recordingActive: false, meetingsEnabled: false, continuousMode: true)
        #expect(start.decision == .dictate(appID: nil, appName: nil, rest: nil))
        #expect(await engine.dictation("The next part", previous: "It was", style: .verbatim, language: "auto").text == " the next part")
        let last = await engine.dictation("Faster as well. Done.", previous: "It is.", style: .casual, language: "en")
        let scratched = await engine.dictation("Scratch that, use a switch.", previous: "Use a toggle.", style: .polished, language: "en")
        #expect(await engine.styled("Um, buy milk. Call Ana.", as: .notes, language: "en") == "- Buy milk\n- Call Ana")
        #expect(scratched.scratch == .last && scratched.text == "use a switch." && !scratched.finish)
        let withdrawn = await engine.decide(
            text: "Scratch everything I just said and start over.", apps: [], recordingActive: false, meetingsEnabled: false,
            continuousMode: true, assistantBusy: true)
        #expect(withdrawn.decision == .scratch(rest: nil))
        await engine.stop()
        #expect(last.text == ". faster as well" && last.spoken == " Faster as well." && last.finish && last.route == nil)
    }

    @Test func `a long explanation that trails off waits for the rest, then goes through once the speaker is done`() async throws {
        let engine = try makeDecisionEngine()
        let start = "Hexpert, look into the login screen on the mobile app, it breaks when the token expires, and"
        func decide(_ text: String, settled: Bool = false) async -> DecisionResult {
            await engine.decide(text: text, apps: [], recordingActive: false, meetingsEnabled: false, continuousMode: true, settled: settled)
        }
        let paused = await decide(start)
        let whole = await decide(start + " it should refresh the token silently, then add a test for it")
        let settled = await decide(start, settled: true)
        let short = await decide("Hexpert, what time is it in Tokyo?")
        let stop = await engine.decide(
            text: "Close yourselves. Stop instincting. Stop listening.", apps: [], recordingActive: false, meetingsEnabled: false,
            continuousMode: true, latest: "Stop listening.")
        let heard = await decide("Can you hear me?")
        await engine.stop()
        if case .reply = heard.decision {} else { Issue.record("\(heard.decision)") }
        #expect(heard.wait == nil)
        #expect(stop.decision == .stopListening && stop.latestOnly)
        #expect(paused.decision == .ignore && paused.wait == .seconds(3.5))
        #expect(whole.decision == .delegate && whole.wait == .seconds(1.5))
        #expect(settled.decision == .delegate && settled.wait == nil)
        #expect(short.decision == .delegate && short.wait == nil)
    }

    @Test func `standby keeps the first request, and only the user's return ends it`() async throws {
        let engine = try makeDecisionEngine()
        let asked = await engine.decide(
            text: "Open Code, then don't respond until I ask.", apps: [], recordingActive: false, meetingsEnabled: false, continuousMode: true)
        let back = await engine.returned("Okay, I'm back. Open Slack.")
        let onlyBack = await engine.returned("I'm back.")
        let checks = await engine.returned("Are you there?")
        let callee = await engine.returned("Are you there?", onCall: true)
        let narrator = await engine.returned("I'm back with another video.")
        await engine.stop()
        #expect(asked.decision == .standby(first: "Open Code"))
        #expect(back == "Open Slack." && onlyBack == "" && narrator == nil)
        #expect(checks == "Are you there?" && callee == nil)
        #expect(await engine.returned("I'm back.") == nil)
    }

    @Test func `a decision dropped for newer speech isn't logged as a helper that failed`() async throws {
        let engine = try makeDecisionEngine()
        let decision = Task {
            withUnsafeCurrentTask { $0?.cancel() }
            return await engine.decide(text: "Open Slack", apps: [], recordingActive: false, meetingsEnabled: false)
        }
        let error = await decision.value.raw["error"]?.stringValue
        await engine.stop()
        #expect(error?.hasPrefix("Dropped") == true)
    }

    @Test func `quitting Hexpert always asks and only a clear yes confirms it`() {
        guard case .confirmApp(let quit) = DecisionResult.parse(["action": "quit_hexpert", "source": "systemone"]).decision else {
            Issue.record("Quitting must ask first")
            return
        }
        #expect(quit.userQuestion == UserQuestion(question: "Quit Hexpert?", choices: ["Quit"]))
        for reply in ["Yes.", "Sim", "Quit", "Quit Hexpert", "Option 1"] {
            #expect(quit.interpret(reply: reply) == .confirmed(.hexpert), "\(reply)")
        }
        for reply in ["Yes.", "Go ahead", "Sim"] { #expect(AppConfirmation.plainApproval(reply) == true, "\(reply)") }
        for reply in ["Okay", "Right.", "Sure", "É", "Yes, but wait"] { #expect(AppConfirmation.plainApproval(reply) == nil, "\(reply)") }
        #expect(AppConfirmation.plainApproval("No") == false)
        #expect(quit.interpret(reply: "No") == .declined)
        #expect(quit.interpret(reply: "Don't quit Hexpert") == .declined)
        #expect(quit.interpret(reply: "Quit Slack") == .unrelated)
        #expect(DecisionResult.parse(["action": "stop_listening"]).decision == .stopListening)
    }

    @Test func `a spoken number or label picks one of the listed choices`() {
        let question = UserQuestion(question: "Which one?", choices: ["UGREEN $29.99", "Anker $40.99", "Neither"])
        for (reply, index) in [
            ("Option 1.", 0), ("Option one", 0), ("One.", 0), ("The first one, please.", 0), ("Opção um", 0),
            ("Option 2", 1), ("Um, option two.", 1), ("I'll take the second one", 1), ("Option to", 1), ("A segunda", 1),
            ("Number three", 2), ("Option tree.", 2), ("The last one", 2), ("anker $40.99", 1),
            ("Open the second one", 1), ("Open Anker $40.99", 1), ("Optium one.", 0),
        ] {
            #expect(question.choice(for: reply) == question.choices[index], "\(reply)")
        }
        for reply in ["Option 4", "Two of them", "Option 1 or 2", "To", "The Anker with the longer cable", "Open Slack", ""] {
            #expect(question.choice(for: reply) == nil, "\(reply)")
        }
        #expect(UserQuestion(question: "What time?").choice(for: "Two") == nil)
    }

    @Test func screenTextSummarizerKeepsTopHeaderAndBottomComposer() {
        // Strict weak ordering + row grouping: 3 boxes within 0.015 midY must not invert vertical order.
        let ordered = ScreenTextSummarizer.orderLines([
            .init(text: "BottomPrompt", midY: 0.10, minX: 0.1),
            .init(text: "Row1Right", midY: 0.52, minX: 0.8),
            .init(text: "Row1Mid", midY: 0.51, minX: 0.5),
            .init(text: "Row2Left", midY: 0.50, minX: 0.2),
            .init(text: "TopHeader", midY: 0.95, minX: 0.1),
        ])
        #expect(ordered.first == "TopHeader")
        #expect(ordered.last == "BottomPrompt")
        #expect(ordered[1] == "Row1Mid" && ordered[2] == "Row1Right" && ordered[3] == "Row2Left")

        var lines = ["Purpose OS Header", "Workspace Sidebar"]
        for i in 1...40 {
            lines.append("Middle history item number \(i) with extra text")
        }
        lines.append("Suggested prompt: Why don't we just fix the flaky test?")
        let summary = ScreenTextSummarizer.summarize(lines, maxCharacters: 300)
        #expect(summary != nil)
        #expect((summary?.count ?? 999) <= 300)
        #expect(summary?.contains("Purpose OS Header") == true)
        #expect(summary?.contains("Why don't we just fix the flaky test?") == true)
    }

    @Test @MainActor func standaloneUnverifiableKeyPressSucceedsWhilePreSubmitTabFails() async throws {
        let engine = try makeDecisionEngine()
        defer { Task { await engine.stop() } }
        let win = ComputerWindow(
            id: 42, pid: 100, bundleID: "com.purpose.os", app: "Purpose OS (Nightly)", title: "Thread")
        var settings = ComputerUseSettings()
        settings.enabled = true
        settings.autonomy = .autonomous
        settings.allowInteraction = true

        let singleDriver = FakeLocalDriver(window: win)
        let singleOutcome = try await LocalComputerAction.runTask(
            engine: engine,
            steps: [.hotkey(key: "escape", modifiers: [], label: "Press Escape")],
            initialWindow: win,
            settings: settings,
            hideFromSharing: true,
            driver: singleDriver,
            openApp: { _ in win },
            pick: { _, _ in .none },
            windows: { _ in [win] },
            approve: { _ in true })
        guard case .completed = singleOutcome else {
            Issue.record("Expected standalone Escape press to complete, got \(singleOutcome)")
            return
        }
        #expect(singleDriver.calls.contains { $0.tool == "press_key" && $0.arguments["key"] == "escape" })

        // Standalone Return still requires confirmation.
        let returnDriver = FakeLocalDriver(window: win)
        do {
            _ = try await LocalComputerAction.runTask(
                engine: engine,
                steps: [.hotkey(key: "return", modifiers: [], label: "Press Return")],
                initialWindow: win,
                settings: settings,
                hideFromSharing: true,
                driver: returnDriver,
                openApp: { _ in win },
                pick: { _, _ in .none },
                windows: { _ in [win] },
                approve: { _ in true })
            Issue.record("Expected unverifiable standalone Return to throw")
        } catch let error as ToolError {
            #expect(error.localizedDescription == LocalWorkflow.unverified.localizedDescription)
        }

        // Unverifiable Tab preceding Cmd+Return must throw before sending Cmd+Return.
        let submitDriver = FakeLocalDriver(window: win)
        do {
            _ = try await LocalComputerAction.runTask(
                engine: engine,
                steps: [
                    .hotkey(key: "tab", modifiers: [], label: "Press Tab"),
                    .hotkey(key: "return", modifiers: ["cmd"], label: "Press cmd+Return"),
                ],
                initialWindow: win,
                settings: settings,
                hideFromSharing: true,
                driver: submitDriver,
                openApp: { _ in win },
                pick: { _, _ in .none },
                windows: { _ in [win] },
                approve: { _ in true })
            Issue.record("Expected unconfirmed Tab before Cmd+Return to throw")
        } catch let error as ToolError {
            #expect(error.localizedDescription == LocalWorkflow.unverified.localizedDescription)
        }
        #expect(!submitDriver.calls.contains { $0.arguments["modifiers"] != nil })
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
    var replaced = false
    var truncated = false
    var reflectsClick = true
    var confirmScroll = true
    var output: (Bool) -> [JSONValue] = { _ in [] }
    var elements: ((Int) -> [JSONValue])?
    private var revision = 0

    init(window: ComputerWindow) { self.window = window }

    func start(window: ComputerWindow, inputs: [String], showCursor: Bool) async throws {
        isRunning = true
    }

    func call(_ tool: String, arguments: [String: JSONValue]) async throws -> JSONValue {
        calls.append(Call(tool: tool, arguments: arguments))
        if tool == "click", reflectsClick { replaced.toggle() }
        if tool == "get_window_state" {
            revision += 1
            let query = arguments["query"]?.stringValue
            let elements: [JSONValue]
            if let custom = self.elements {
                elements = custom(revision)
            } else if query == "on block" {
                elements = []
            } else {
                elements = [
                    [
                        "element_index": .number(1), "role": "AXWebArea", "label": "T3 Code (Nightly)",
                        "enabled": true, "element_token": .string("web-\(revision)"),
                    ],
                    [
                        "element_index": 2, "role": "AXScrollArea", "parent_index": 1, "element_token": .string("area-\(revision)"),
                    ],
                    [
                        "element_index": .number(21), "role": "AXButton", "parent_index": 1, "selected": .bool(truncated && replaced), "description": replaced && !truncated ? "Bravo" : "Unblock, Working, ade",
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
                    "truncated": .bool(truncated),
                    "observations": .array(query == nil ? output(calls.contains { $0.tool == "click" }) : []),
                    "tree_markdown": "button Unblock, Working, ade",
                    "ui_tree_revision": .number(Double(revision)),
                    "elements": .array(elements),
                ]
            ]
        }
        return ["structuredContent": ["effect": tool == "scroll" && confirmScroll ? "confirmed" : "unverifiable"]]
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
    enum Delivery { case declined, visible, lostReply, noReceipt, editedDraft, changedWindow }
    var delivery = Delivery.noReceipt
    private var message: String?
    var acceptsTyping = true
    var typed: String?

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
        if tool == "type_text" {
            if acceptsTyping { typed = arguments["text"]?.stringValue }
            return ["structuredContent": ["effect": "confirmed"]]
        }
        if tool == "press_key", arguments["modifiers"] != nil {
            onHotkey()
            return ["structuredContent": ["effect": "ok"]]
        }
        if tool == "press_key", arguments["key"] == "return", let typed {
            if delivery == .visible || delivery == .lostReply { message = typed }
            self.typed = nil
            if delivery == .lostReply { throw ToolError("Driver reply lost") }
        }
        if tool == "get_window_state" {
            revision += 1
            let win = currentWindow()
            let receipts: [JSONValue] = message.map { [["role": "AXStaticText", "value": .string($0)]] } ?? []
            return [
                "structuredContent": [
                    "pid": .number(Double(win.pid)),
                    "window_id": .number(Double(win.id)),
                    "tree_markdown": "textarea Document",
                    "ui_tree_revision": .number(Double(revision)),
                    "elements": .array([
                        [
                            "element_index": .number(1), "role": "AXTextArea", "label": "Document",
                            "value": .string(typed ?? textValue()), "focused": true,
                            "enabled": true, "element_token": .string("doc-\(win.id)-\(revision)"),
                        ],
                    ] + receipts),
                ]
            ]
        }
        return ["structuredContent": ["effect": "ok"]]
    }

    func stop() { isRunning = false }
}
