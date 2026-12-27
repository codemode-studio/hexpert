import Testing

@testable import HexpertCore

struct CallActivityTests {
    @Test func `a call listens and plays, or keeps a muted browser connected`() {
        let player = CallActivity.AudioApp(pid: 10, listens: false, plays: true)
        let dictation = CallActivity.AudioApp(pid: 11, listens: true, plays: false)
        let call = CallActivity.AudioApp(pid: 12, listens: true, plays: true)
        #expect(!CallActivity.inCall(apps: [player, dictation], awake: ["Playing audio"], own: 1))
        #expect(CallActivity.inCall(apps: [player, call], awake: [], own: 1))
        #expect(!CallActivity.inCall(apps: [call], awake: [], own: 12))
        #expect(CallActivity.inCall(apps: [player], awake: ["WebRTC has active PeerConnections"], own: 1))
    }

    @Test func `the speakers leave the recording while something plays and stay in it on a call`() {
        var policy = SpeakerIsolationPolicy()
        let start = ContinuousClock.now
        let steps: [(second: Int, playing: Bool, inCall: Bool, isolated: Bool)] = [
            (0, false, false, false), (1, true, false, true), (4, false, false, true), (12, false, false, false),
            (13, true, false, true), (14, true, true, false), (15, false, false, false),
        ]
        for step in steps {
            let isolated = policy.shouldIsolate(playing: step.playing, inCall: step.inCall, at: start + .seconds(step.second))
            #expect(isolated == step.isolated, "after \(step.second) s")
        }
    }

    @Test func `without the model, only speech that names Hexpert gets through a call`() async throws {
        let engine = try makeDecisionEngine()
        defer { Task { await engine.stop() } }
        #expect(await engine.addressed("Who owns this one?", continues: false) == nil)
        #expect(await engine.addressed("Yes.", continues: false) == nil)
        let request = await engine.addressed("Revenue is up. Hexpert, open my notes.", continues: false)
        #expect(request?.text == "Hexpert, open my notes.")
        #expect(request?.open == false)
        #expect(await engine.addressed("Hey Hexpert.", continues: false)?.open == true)
    }
}
