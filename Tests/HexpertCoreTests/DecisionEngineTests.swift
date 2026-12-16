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

        await engine.stop()
        let afterStop = await engine.decide(
            text: "Stop OpenCode", apps: apps, recordingActive: false, meetingsEnabled: true)
        #expect(afterStop == .delegateFallback)
    }
}
