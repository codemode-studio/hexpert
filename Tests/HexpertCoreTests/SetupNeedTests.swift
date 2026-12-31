import Testing

@testable import HexpertCore

struct SetupNeedTests {
    @Test func `only what a feature that's on is missing counts as unfinished setup`() {
        var config = OverlayConfig.defaults(name: "Demo")
        var granted = SetupNeed.Granted()
        #expect(SetupNeed.missing(in: config, granted: granted) == [.microphone, .speechModel])

        granted.microphone = true
        granted.speechModel = true
        config.computerUse.enabled = true
        config.meetingReminders = true
        #expect(SetupNeed.missing(in: config, granted: granted) == [.accessibility, .screenRecording, .calendar])

        granted.accessibility = true
        config.meetingsEnabled = false
        #expect(SetupNeed.missing(in: config, granted: granted) == [.screenRecording])

        granted.accessibility = false
        config.computerUse.enabled = false
        #expect(SetupNeed.missing(in: config, granted: granted).isEmpty)
        config.annotations = true
        #expect(SetupNeed.missing(in: config, granted: granted) == [.accessibility, .screenRecording])
        config.annotations = false
        config.repliesAvoidContent = true
        #expect(SetupNeed.missing(in: config, granted: granted) == [.screenRecording])
    }

    @Test func `running without a provider is fine once the local model can answer`() {
        var config = OverlayConfig.defaults(name: "Demo")
        var granted = SetupNeed.Granted()
        granted.microphone = true
        granted.speechModel = true
        for index in config.agents.indices { config.agents[index].enabled = false }
        #expect(SetupNeed.missing(in: config, granted: granted) == [.provider])
        granted.localModel = true
        #expect(SetupNeed.missing(in: config, granted: granted).isEmpty)
        config.localRouting = false
        #expect(SetupNeed.missing(in: config, granted: granted) == [.provider])
    }
}
