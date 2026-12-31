import Foundation
import Testing

@testable import HexpertCore

final class SettingsMCPTests {
    let folder = FileManager.default.temporaryDirectory.appending(path: "settings-mcp-\(UUID())")
    var store: ConfigStore { ConfigStore(url: folder.appending(path: "config.json")) }
    var server: SettingsMCP { SettingsMCP(store: store, version: "1.0.0", workingDirectory: folder) }

    init() throws {
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    }

    deinit {
        try? FileManager.default.removeItem(at: folder)
    }

    func call(_ tool: String, _ arguments: JSONValue = [:]) async throws -> JSONValue {
        let request: JSONValue = [
            "jsonrpc": "2.0", "id": 7, "method": "tools/call", "params": ["name": .string(tool), "arguments": arguments],
        ]
        let reply = try #require(await server.reply(to: request.encoded()))
        return try #require(reply["result"])
    }

    @Test func `setup plans are read-only and share only the settings relevant to the requested goals`() async throws {
        var config = OverlayConfig.defaults(name: "Private name")
        config.facts = "Private facts"
        config.agents = []
        config.macIntegrations[.mail] = false
        config.talkMode = .toggle
        config.dictationKey = try #require(TalkKey(key: "B", modifiers: [.control, .option]))
        try store.save(config)
        let before = try Data(contentsOf: store.url)
        let actions = ActionsMCP(approver: nil, store: store)
        let input: JSONValue = ["goals": ["software", "creative", "office"]]
        let planned = try await call("plan_setup", input)
        let text = try #require(planned["content"]?.arrayValue?.first?["text"]?.stringValue)
        let result = try JSONValue.decode(Data(text.utf8))
        #expect(result == (try await actions.call("plan_setup", arguments: input)))
        #expect(result["enabledProviders"] == [])
        #expect(result["computerUse"] == "off")
        #expect(result["interactionEnabled"] == false)
        #expect(result["enabledIntegrations"]?.arrayValue?.contains("Mail") == false)
        #expect(result["checks"]?["software"] != nil && result["checks"]?["creative"] != nil && result["checks"]?["office"] != nil)
        #expect(result["checks"]?["dictation"] == nil)
        #expect(!text.contains("Private name") && !text.contains("Private facts"))
        let writing = try await actions.call("plan_setup", arguments: ["goals": ["dictation"]])
        #expect(writing?["dictationShortcut"] == "⌃⌥B" && writing?["talkMode"] == "toggle")
        #expect(writing?["enabledProviders"] == nil && writing?["computerUse"] == nil)
        for goals: JSONValue in [[], ["unknown"], ["software", "software"]] {
            let error = try await call("plan_setup", ["goals": goals])
            #expect(error["isError"] == true)
        }
        #expect(try Data(contentsOf: store.url) == before)
    }

    @Test func `update_settings changes only the settings it's given`() async throws {
        var original = OverlayConfig.defaults(name: "Donald")
        #expect(!original.privateMode)
        original.about = "iOS engineer"
        original.agents[1].enabled = false
        original.macIntegrations[.contacts] = false
        original.computerUse.showCursor = false
        try store.save(original)

        let result = try await call(
            "update_settings",
            [
                "privateMode": true, "facts": "Notice period: 30 days", "preset": "engineering-interview", "autoSuggest": false, "rememberWork": false, "openAtLogin": true, "assistant": "codex",
                "preferredAssistant": "claude",
                "macIntegrations": ["mail": false],
                "computerUse": ["enabled": true, "allowedApps": ["com.apple.Terminal", "com.apple.systempreferences"], "allowInteraction": false],
                "meetingsEnabled": false, "meetingReminders": true, "followHexMeetings": true,
                "talkKey": ["key": "f5", "modifiers": []], "dictationKey": ["key": "D", "modifiers": ["option", "control"]],
                "talkMode": "toggle", "dictationStyle": "notes", "speechModel": "parakeet_v3", "routingLog": true, "routingAudio": true,
            ])

        #expect(result["isError"] == nil)
        var expected = original
        expected.privateMode = true
        expected.facts = "Notice period: 30 days"
        expected.preset = "engineering-interview"
        expected.autoSuggest = false
        expected.rememberWork = false
        expected.openAtLogin = true
        expected.assistant = "codex"
        expected.preferredAssistant = "claude"
        expected.talkKey = try #require(TalkKey(key: "F5", modifiers: []))
        expected.dictationKey = .standard
        expected.talkMode = .toggle
        expected.dictationStyle = .notes
        expected.speechModel = "parakeet_v3"
        expected.macIntegrations[.mail] = false
        expected.computerUse.enabled = true
        expected.computerUse.allowedApps = ["com.apple.Terminal", "com.apple.systempreferences"]
        expected.computerUse.allowInteraction = false
        expected.meetingsEnabled = false
        expected.meetingReminders = true
        expected.followHexMeetings = true
        expected.routingLog = true
        expected.routingAudio = true
        let settings = try await call("get_settings")
        let saved = try JSONValue.decode(Data(#require(settings["content"]?.arrayValue?.first?["text"]?.stringValue).utf8))
        #expect(saved["agents"]?.arrayValue?.map { $0["id"]?.stringValue } == ["claude", "codex"])
        #expect(saved["agents"]?.arrayValue?.last?["enabled"] == false)
        #expect(saved["agents"]?.arrayValue?.first?["command"] == nil)
        #expect(saved["privateMode"] == true)
        #expect(saved["preferredAssistant"] == "claude")
        #expect(saved["macIntegrations"]?["mail"] == false)
        #expect(saved["macIntegrations"]?["contacts"] == false)
        #expect(saved["macIntegrations"]?["messages"] == true)
        #expect(saved["computerUse"] == [
            "enabled": true, "autonomy": "supervised", "allowedApps": ["com.apple.Terminal", "com.apple.systempreferences"], "allowInteraction": false, "showCursor": false,
            "model": .null, "effort": .null, "fastMode": true,
        ])
        #expect(saved["meetingReminders"] == true)
        #expect(saved["meetingsEnabled"] == false)
        #expect(saved["followHexMeetings"] == true)
        #expect(saved["routingLog"] == true)
        #expect(saved["routingAudio"] == true)
        #expect(saved["dictationKey"] == ["key": "D", "modifiers": ["control", "option"]])
        #expect(try store.load() == expected)

        let autoResult = try await call("update_settings", [
            "assistant": .null,
            "preferredAssistant": "codex",
            "computerUse": ["autonomy": "autonomous", "model": "gpt-6-luna", "effort": "low", "fastMode": true],
            "turnOffMicWhenIdle": true,
            "lowerOtherSound": false,
            "vocabulary": [["term": "tldraw", "soundsLike": ["TL draw"]], ["term": "Ardia"]],
            "autoSleepListening": true,
            "autoSleepSeconds": 120,
        ])
        #expect(autoResult["isError"] == nil)
        let autoConfig = try store.load()
        #expect(autoConfig.assistant == nil)
        #expect(autoConfig.preferredAssistant == "codex")
        let savedCU = autoConfig.computerUse
        #expect(savedCU.autonomy == .autonomous)
        #expect(savedCU.model == "gpt-6-luna")
        #expect(savedCU.effort == "low")
        #expect(savedCU.fastMode == true)
        #expect(autoConfig.turnOffMicWhenIdle == true)
        #expect(autoConfig.lowerOtherSound == false)
        #expect(autoConfig.vocabulary == [.init(term: "tldraw", soundsLike: ["TL draw"]), .init(term: "Ardia")])
        #expect(try await call("update_settings", ["vocabulary": [["term": " "]]])["isError"] == true)
        #expect(autoConfig.autoSleepListening == true)
        #expect(autoConfig.autoSleepSeconds == 120)

        let functionKey = try await call("update_settings", ["talkKey": ["key": "F6"]])
        #expect(functionKey["isError"] == nil)
        #expect(try store.load().talkKey.symbols == ["F6"])

        let chord = try await call("update_settings", [
            "dictationKey": ["key": "Modifiers", "modifiers": ["command", "control"]],
            "overlayKey": ["key": "H", "modifiers": ["control", "option"]],
            "suggestKey": ["key": "S", "modifiers": ["control", "option"]],
            "recordKey": ["key": "K", "modifiers": ["control", "option"]],
            "annotationKey": ["key": "N", "modifiers": ["control", "option"]],
            "annotations": true,
            "repliesAvoidContent": true,
            "localRouting": false,
            "decisionModelPath": "/tmp/d1-2B.gguf",
            "llamaServerPath": "/tmp/llama-server",
        ])
        #expect(chord["isError"] == nil)
        let updated = try store.load()
        #expect(updated.dictationKey.symbols == ["⌃", "⌘"])
        #expect(updated.overlayKey.symbols == ["⌃", "⌥", "H"])
        #expect(updated.suggestKey.symbols == ["⌃", "⌥", "S"])
        #expect(updated.recordKey.symbols == ["⌃", "⌥", "K"])
        #expect(updated.annotationKey.symbols == ["⌃", "⌥", "N"] && updated.annotations && updated.repliesAvoidContent)
        #expect(!updated.localRouting)
        #expect(updated.decisionModelPath == "/tmp/d1-2B.gguf")
        #expect(updated.llamaServerPath == "/tmp/llama-server")
    }

    @Test func `a bad setting fails the call and saves nothing`() async throws {
        try store.save(.defaults(name: "Donald"))

        let bad: [JSONValue] = [
            ["facts": "Rate: $120/h", "preset": "no-such-preset"], ["facts": "Rate: $120/h", "assistant": "siri"],
            ["facts": "Rate: $120/h", "talkKey": ["key": "Space", "modifiers": ["control", "option"]]],
            ["facts": "Rate: $120/h", "dictationKey": ["key": "D", "modifiers": ["control", "option"]]],
            ["facts": "Rate: $120/h", "talkKey": ["key": "V", "modifiers": ["option", "control"]]],
            ["facts": "Rate: $120/h", "dictationKey": ["key": "O", "modifiers": ["control", "option"]]],
            ["facts": "Rate: $120/h", "annotationKey": ["key": "R", "modifiers": ["control", "option"]]],
            ["facts": "Rate: $120/h", "dictationKey": ["key": "F6", "modifiers": ["unknown"]]],
            ["facts": "Rate: $120/h", "talkMode": "whisper"],
            ["facts": "Rate: $120/h", "dictationStyle": "song"],
            ["facts": "Rate: $120/h", "macIntegrations": ["mail": false, "unknown": false]],
            ["facts": "Rate: $120/h", "macIntegrations": ["contacts": "off"]],
            ["computerUse": ["enabled": true, "allowedApps": ["com.apple.keychainaccess"]]],
            ["computerUse": ["allowedApps": ["com.apple.*"]]],
            ["computerUse": ["allowInteraction": "yes"]],
            ["computerUse": ["autonomy": "yolo"]],
            ["computerUse": ["unrestricted": true]],
            ["facts": "Rate: $120/h", "meetingReminders": "yes"],
            ["facts": "Rate: $120/h", "autoSleepListening": "yes"],
            ["facts": "Rate: $120/h", "autoSleepSeconds": 5],
            ["facts": "Rate: $120/h", "autoSleepSeconds": 7200],
            ["facts": "Rate: $120/h", "autoSleepSeconds": .number(30.5)],
        ]
        for bad in bad {
            let result = try await call("update_settings", bad)
            #expect(result["isError"] == true)
        }
        #expect(try store.load().facts == "")
    }

    @Test func `knowledge sources are added once and removed by path`() async throws {
        try store.save(.defaults(name: "Donald"))
        try "Ten years of Swift".write(to: folder.appending(path: "resume.md"), atomically: true, encoding: .utf8)
        let resume = folder.appending(path: "resume.md").standardizedFileURL.path

        _ = try await call("add_knowledge", ["paths": ["resume.md"]])
        let added = try await call("add_knowledge", ["paths": [.string(resume)]])
        #expect(try store.load().knowledge.map(\.path) == [resume])
        #expect(added["isError"] == nil)

        let missing = try await call("add_knowledge", ["paths": ["notes.md"]])
        #expect(missing["isError"] == true)
        let blank = try await call("add_knowledge", ["paths": [""]])
        #expect(blank["isError"] == true)
        #expect(try store.load().knowledge.count == 1)

        try store.save(store.load().with { $0.knowledge[0].enabled = false })
        _ = try await call("add_knowledge", ["paths": [.string(resume)]])
        #expect(try store.load().knowledge.map(\.enabled) == [true])

        _ = try await call("remove_knowledge", ["paths": [.string(resume)]])
        #expect(try store.load().knowledge.isEmpty)
    }

    @Test func `notes are saved as files in one knowledge source`() async throws {
        try store.save(.defaults(name: "Donald"))
        let notes = store.notesFolder.standardizedFileURL.path

        _ = try await call("write_note", ["title": "Acme / Team", "text": "Ships a payments SDK"])
        try store.save(store.load().with { $0.knowledge[0].enabled = false })
        let result = try await call("write_note", ["title": "Interviewer", "text": "Staff engineer, ex-Stripe"])

        #expect(try store.load().knowledge.map(\.path) == [notes])
        #expect(try store.load().knowledge[0].enabled)
        let settings = try JSONValue.decode(Data(#require(result["content"]?.arrayValue?.first?["text"]?.stringValue).utf8))
        #expect(settings["notes"] == ["Acme - Team", "Interviewer"])
        #expect(settings["knowledge"]?.arrayValue?.first?["files"] == 2)
        let saved = try String(contentsOf: store.notesFolder.appending(path: "Acme - Team.md"), encoding: .utf8)
        #expect(saved == "Ships a payments SDK")
    }

    @Test func `requests get replies and notifications don't`() async throws {
        let initialize: JSONValue = [
            "jsonrpc": "2.0", "id": "a", "method": "initialize", "params": ["protocolVersion": "2025-06-18"],
        ]
        let reply = try #require(await server.reply(to: initialize.encoded()))
        #expect(reply["id"] == "a")
        #expect(reply["result"]?["protocolVersion"] == "2025-06-18")

        let initialized: JSONValue = ["jsonrpc": "2.0", "method": "notifications/initialized"]
        #expect(try await server.reply(to: initialized.encoded()) == nil)

        let unknown: JSONValue = ["jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": ["name": "delete_everything"]]
        #expect(try await server.reply(to: unknown.encoded())?["error"]?["code"] == -32602)
    }
}

extension OverlayConfig {
    fileprivate func with(_ change: (inout OverlayConfig) -> Void) -> OverlayConfig {
        var config = self
        change(&config)
        return config
    }
}
