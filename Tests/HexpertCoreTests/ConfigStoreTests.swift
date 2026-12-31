import Foundation
import Testing

@testable import HexpertCore

final class ConfigStoreTests {
    let root = FileManager.default.temporaryDirectory.appending(path: "config-store-\(UUID())")

    deinit {
        try? FileManager.default.removeItem(at: root)
    }

    @Test func `only a fresh app launch proposes autonomous Computer Use and remembers opting out`() throws {
        let store = ConfigStore(url: root.appending(path: "config.json"))
        #expect(try !store.load().computerUse.enabled)
        var setup = try store.loadForLaunch()
        #expect(!setup.setupComplete && setup.openAtLogin && setup.computerUse.enabled && setup.computerUse.autonomy == .autonomous)
        #expect(!setup.computerUse.allows("com.apple.passwords"))
        #expect(try store.load() == setup)
        setup.computerUse.enabled = false
        setup.computerUse.autonomy = .supervised
        try store.save(setup)
        #expect(try store.loadForLaunch() == setup)
    }

    @Test func `legacy and hand-edited configs keep unspecified Mac integrations enabled`() throws {
        let store = ConfigStore(url: root.appending(path: "config.json"))
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        try Data("{}".utf8).write(to: store.url)
        let legacy = try store.loadForLaunch()
        #expect(MacIntegration.allCases.allSatisfy { legacy.macIntegrations[$0] == true })
        #expect(legacy.meetingsEnabled && !legacy.meetingReminders && !legacy.followHexMeetings)
        #expect(!legacy.openAtLogin && !legacy.computerUse.enabled && legacy.computerUse.allowedApps.isEmpty)
        #expect(legacy.talkKey == .standard && legacy.dictationKey == .dictation)
        #expect(!legacy.routingLog && !legacy.routingAudio)
        #expect(!legacy.autoSleepListening && legacy.autoSleepSeconds == OverlayConfig.defaultAutoSleepSeconds)
        try Data(#"{"autoSleepListening":true,"autoSleepSeconds":3}"#.utf8).write(to: store.url)
        let clampedLow = try store.load()
        #expect(clampedLow.autoSleepListening && clampedLow.autoSleepSeconds == OverlayConfig.autoSleepRange.lowerBound)
        try Data(#"{"autoSleepSeconds":99999}"#.utf8).write(to: store.url)
        #expect(try store.load().autoSleepSeconds == OverlayConfig.autoSleepRange.upperBound)
        try Data(#"{"computerUse":{"enabled":true,"allowedApps":["*","com.apple.passwords","com.apple.mail","dev.donnes.hexpert","com.apple.TextEdit"]}}"#.utf8)
            .write(to: store.url)
        let access = try store.load().computerUse
        #expect(access.enabled && access.showCursor && access.allowInteraction)
        #expect(access.allowedApps == ["com.apple.mail", "com.apple.TextEdit"])

        try Data(#"{"hexPath":"/Applications/Hex.app/Contents/MacOS/hex","meetingsEnabled":false}"#.utf8).write(to: store.url)
        let withHex = try store.load()
        #expect(withHex.followHexMeetings && !withHex.meetingsEnabled && !withHex.meetingReminders)

        try Data(#"{"macIntegrations":{"messages":false}}"#.utf8).write(to: store.url)
        var expected = legacy
        expected.macIntegrations[.messages] = false
        #expect(try store.load() == expected)
    }

    @Test func `the existing assistant shortcut wins when a dictation shortcut is missing or conflicts`() throws {
        let store = ConfigStore(url: root.appending(path: "config.json"))
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        let talk = #"{"key":"V","modifiers":["control","option"]}"#
        for extra in ["", #","dictationKey":\#(talk)"#, #","dictationKey":{"key":"Space","modifiers":["control","option"]}"#] {
            try Data(#"{"talkKey":\#(talk)\#(extra)}"#.utf8).write(to: store.url)
            let config = try store.load()
            #expect(config.talkKey == .dictation && config.dictationKey == .standard)
        }
    }

    @Test func `a shortcut someone already gave ⌃⌥A keeps it when annotations arrive`() throws {
        let store = ConfigStore(url: root.appending(path: "config.json"))
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        try Data(#"{"recordKey":{"key":"A","modifiers":["control","option"]}}"#.utf8).write(to: store.url)
        let config = try store.load()
        #expect(config.recordKey == .annotation && config.annotationKey == .record && !config.annotations)
    }

    @Test func `moving in a legacy folder keeps its settings and repoints knowledge inside it`() throws {
        let legacy = ConfigStore(url: root.appending(path: "hex-overlay/config.json"))
        var config = OverlayConfig.defaults(name: "Donald")
        config.knowledge = [
            KnowledgeSource(path: legacy.notesFolder.path),
            KnowledgeSource(path: "~/Documents/resume.pdf"),
        ]
        try legacy.save(config)
        try FileManager.default.createDirectory(at: legacy.notesFolder, withIntermediateDirectories: true)
        try Data("Acme".utf8).write(to: legacy.notesFolder.appending(path: "Acme.md"))

        let store = ConfigStore(url: root.appending(path: "hexpert/config.json"))
        try store.moveIn(from: legacy.url.deletingLastPathComponent())

        var expected = config
        expected.knowledge[0].path = store.notesFolder.path
        #expect(try store.load() == expected)
        #expect(FileManager.default.fileExists(atPath: store.notesFolder.appending(path: "Acme.md").path))
        #expect(!legacy.exists)
    }

    @Test func `agent disabledModels defaults empty for older configs and filters model pickers`() throws {
        let legacyJSON = #"{"id":"codex","name":"Codex","command":"npx","args":[],"enabled":true,"options":{"model":"gpt-6-luna"}}"#
        let decoded = try JSONDecoder().decode(AgentSpec.self, from: Data(legacyJSON.utf8))
        #expect(decoded.disabledModels.isEmpty)

        var agent = decoded
        agent.disabledModels = ["gpt-6.2-sol", "gpt-6-luna"]
        let option = SessionOption(
            id: "model", name: "Model", category: "model", currentValue: "gpt-6.3-astra",
            choices: [
                .init(value: "gpt-6.3-astra", name: "6.3 Astra"),
                .init(value: "gpt-6.2-sol", name: "6.2 Sol"),
                .init(value: "gpt-6-luna", name: "6 Luna"),
            ])
        // Hides disabled models except the currently selected one so pickers never lose their active tag.
        let visible = agent.visibleModelChoices(in: option, preserving: "gpt-6-luna").map(\.value)
        #expect(visible == ["gpt-6.3-astra", "gpt-6-luna"])
        let filtered = agent.visibleModelChoices(in: option, preserving: "gpt-6.3-astra").map(\.value)
        #expect(filtered == ["gpt-6.3-astra"])
    }
}
