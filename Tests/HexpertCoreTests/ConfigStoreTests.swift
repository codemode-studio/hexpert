import Foundation
import Testing

@testable import HexpertCore

final class ConfigStoreTests {
    let root = FileManager.default.temporaryDirectory.appending(path: "config-store-\(UUID())")

    deinit {
        try? FileManager.default.removeItem(at: root)
    }

    @Test func `legacy and hand-edited configs keep unspecified Mac integrations enabled`() throws {
        let store = ConfigStore(url: root.appending(path: "config.json"))
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        try Data("{}".utf8).write(to: store.url)
        let legacy = try store.load()
        #expect(MacIntegration.allCases.allSatisfy { legacy.macIntegrations[$0] == true })
        #expect(legacy.meetingsEnabled && !legacy.meetingReminders && !legacy.followHexMeetings)
        #expect(!legacy.computerUse.enabled && legacy.computerUse.allowedApps.isEmpty)
        #expect(legacy.talkKey == .standard && legacy.dictationKey == .dictation)
        try Data(#"{"computerUse":{"enabled":true,"allowedApps":["*","com.apple.mail","dev.donnes.hexpert","com.apple.TextEdit"]}}"#.utf8)
            .write(to: store.url)
        let access = try store.load().computerUse
        #expect(access.enabled && access.showCursor && access.allowInteraction)
        #expect(access.allowedApps == ["com.apple.TextEdit"])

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
}
