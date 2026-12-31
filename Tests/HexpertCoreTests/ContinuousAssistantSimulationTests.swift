import Foundation
@testable import HexpertCore
import Testing

@Suite struct ContinuousAssistantSimulationTests {
    private static let sampleApps: [DecisionApp] = [
        DecisionApp(id: "ai.opencode.desktop", name: "OpenCode", running: true, background: true),
        DecisionApp(id: "com.microsoft.VSCode", name: "Visual Studio Code", running: true, background: false),
        DecisionApp(id: "com.t3tools.t3code", name: "T3 Code (Nightly)", running: true, background: false),
        DecisionApp(id: "com.apple.TextEdit", name: "TextEdit", running: true, background: false),
        DecisionApp(id: "com.apple.Safari", name: "Safari", running: false, background: false),
        DecisionApp(id: "com.spotify.client", name: "Spotify", running: false, background: false),
    ]

    @Test func `continuous voice segmenter splits multiple utterances over noisy room floor and ignores breath blips`() {
        var segmenter = ContinuousVoiceSegmenter()
        let sr = WAV.sampleRate
        let room = { (seconds: Double) in [Float](repeating: 0.022, count: Int(Double(sr) * seconds)) }
        let speech = { (seconds: Double) in [Float](repeating: 0.14, count: Int(Double(sr) * seconds)) }
        let blip = [Float](repeating: 0.045, count: sr / 20) // 50 ms breath/click blip

        // Stream 4 separate utterances with ambient noise, a mid-pause breath blip, and pauses in 60ms mic drains.
        let stream =
            room(0.5)
            + speech(0.7) + room(0.35) + blip + room(0.55) // utterance 1 (survives breath blip)
            + speech(0.6) + room(0.9)                      // utterance 2
            + room(0.4) + blip + room(0.4)                 // pure noise + single blip -> must NOT emit
            + speech(0.9) + room(0.9)                      // utterance 3
            + speech(0.5) + room(0.9)                      // utterance 4

        var emitted: [[Float]] = []
        let chunkSize = Int(Double(sr) * 0.06) // 60 ms drains like Coordinator
        var offset = 0
        while offset < stream.count {
            let end = min(stream.count, offset + chunkSize)
            emitted.append(contentsOf: segmenter.ingest(Array(stream[offset..<end])))
            offset = end
        }

        #expect(emitted.count == 4)
        #expect(!segmenter.isSpeaking)
        // Each utterance includes pre-roll + speech + trailing silence.
        for seg in emitted {
            #expect(seg.count >= sr / 2)
        }

        // Also verify immediate speech at t=0 (no lead-in silence) on a quiet studio floor.
        var immediate = ContinuousVoiceSegmenter()
        let immediateStream =
            [Float](repeating: 0.12, count: sr)
            + [Float](repeating: 0.002, count: sr)
            + [Float](repeating: 0.11, count: sr / 2)
            + [Float](repeating: 0.002, count: sr)
        let emittedImmediate = immediate.ingest(immediateStream)
        #expect(emittedImmediate.count == 2)
        #expect(!immediate.isSpeaking)
    }

    @Test func `a pause ends the utterance once its words read as finished, and speaking again starts a new pause`() {
        #expect(SpeechEnding("Open Zen browser.") == .finished)
        #expect(SpeechEnding("stop") == .finished)
        #expect(SpeechEnding("Okay, open the settled threads") == .unclear)
        for held in ["go to the thread in the", "Um type the composer to", "make it more concise and.", "So my message on", "Uh.", "Hey Hexpert.", "Expert."] {
            #expect(SpeechEnding(held) == .unfinished, "\(held)")
        }
        #expect(SpeechEnding("Turn it on.") == .finished)

        var segmenter = ContinuousVoiceSegmenter(configuration: .init(silenceSeconds: 2))
        let sr = WAV.sampleRate
        let quiet = { (seconds: Double) in [Float](repeating: 0.002, count: Int(Double(sr) * seconds)) }
        let speech = [Float](repeating: 0.12, count: sr / 2)
        #expect(segmenter.ingest(quiet(0.5) + speech + quiet(0.5)).isEmpty)
        #expect(abs(segmenter.pausedSeconds - 0.5) < 0.06)
        let breath = segmenter.pause
        #expect(segmenter.ingest(speech + quiet(0.6)).isEmpty)
        #expect(segmenter.pause != breath)
        let whole = segmenter.finish()
        #expect(whole.map { $0.count >= sr * 2 } == true)
        #expect(!segmenter.isSpeaking && segmenter.pausedSeconds == 0)
    }

    @Test func `speech classifier gating rejects loud background noise, endpoints over noise, and tracks idle time`() {
        let sr = WAV.sampleRate
        let chunk = { (level: Float, seconds: Double) in [Float](repeating: level, count: Int(Double(sr) * seconds)) }

        var segmenter = ContinuousVoiceSegmenter(configuration: .init(usesSpeechClassifier: true))
        // 1. Loud non-speech noise (typing / music) must never trigger isSpeaking, emit, or reset idle time.
        var emitted = segmenter.ingest(chunk(0.004, 0.5), speechConfidence: 0.15)
        #expect(emitted.isEmpty && !segmenter.isSpeaking)
        emitted = segmenter.ingest(chunk(0.18, 1.5), speechConfidence: 0.18)
        #expect(emitted.isEmpty && !segmenter.isSpeaking)
        emitted = segmenter.ingest(chunk(0.004, 1.0), speechConfidence: 0.12)
        #expect(emitted.isEmpty && !segmenter.isSpeaking)
        #expect(segmenter.idleSeconds >= 2.9)

        // 2. Real speech with brief classifier lag at onset confirms speech, resets idle, and endpoints even if noise stays loud.
        emitted = segmenter.ingest(chunk(0.14, 0.25), speechConfidence: 0.25)
        #expect(emitted.isEmpty && !segmenter.isSpeaking)
        emitted = segmenter.ingest(chunk(0.14, 0.6), speechConfidence: 0.88)
        #expect(emitted.isEmpty && segmenter.isSpeaking && segmenter.idleSeconds == 0)
        // User stops speaking while room stays loud (RMS still 0.12) -> classifier drops to 0.15 -> finishes cleanly at 0.75s, leaving 0.15s idle.
        emitted = segmenter.ingest(chunk(0.12, 0.9), speechConfidence: 0.15)
        #expect(emitted.count == 1 && !segmenter.isSpeaking)
        #expect(abs(segmenter.idleSeconds - 0.15) < 0.001)

        // 3. Pure silence accumulates idleSeconds and resetIdle() clears it.
        _ = segmenter.ingest(chunk(0.004, 2.0), speechConfidence: 0.12)
        #expect(segmenter.idleSeconds >= 1.95)
        segmenter.resetIdle()
        #expect(segmenter.idleSeconds == 0)

        // 4. Graceful fallback when classifier never delivers a score (speechConfidence == nil).
        var fallback = ContinuousVoiceSegmenter(configuration: .init(usesSpeechClassifier: true))
        let fallbackEmitted = fallback.ingest(chunk(0.14, 0.7) + chunk(0.003, 0.9), speechConfidence: nil)
        #expect(fallbackEmitted.count == 1)
    }

    @Test func `continuous assistant multi-turn simulation handles work, mid-action interrupts, bystander chatter, and code-switching`() async throws {
        let binary = try builtDecisionHelper()
        let engine = try DecisionEngine(executable: binary)
        defer { Task { await engine.stop() } }

        enum ExpectedAction: Equatable {
            case localOpen(String)
            case integration(LocalIntegration)
            case localQuit(String)
            case localType(String, String)
            case localPlan([LocalStep])
            case stopAction
            case ignore
            case delegate
        }

        struct Turn {
            let spoken: String
            let expected: ExpectedAction
            /// Whether this turn starts a simulated long-running cloud turn (Codex/Claude).
            var startsCloudWork: Bool = false
            /// Whether an assistant answer was just shown before this turn.
            var recentReply: Bool = false
        }

        // One continuous session without d1 installed: only speech that names Hexpert reaches the assistant.
        let script: [Turn] = [
            // Scenario A: Kick off coding task -> talk to wife while Codex runs -> mumbled fragment -> interrupt + close app!
            Turn(spoken: "Hey Hexpert, open Visual Studio Code and work on the auth refactor", expected: .delegate, startsCloudWork: true),
            Turn(spoken: "Hey babe, what's for dinner tonight?", expected: .ignore),
            Turn(spoken: "Um yeah, I'll be the record and", expected: .ignore),
            Turn(spoken: "Oh stop, close VS Code", expected: .localQuit("com.microsoft.VSCode")),
            Turn(spoken: "Honey did you grab the keys?", expected: .ignore),
            Turn(spoken: "Open Safari", expected: .localOpen("com.apple.Safari")),

            // Scenario B: Cloud compose -> voice interrupt "Stop, stop." -> idle "hold on" -> local instant type + tab/send keys
            Turn(spoken: "Hexpert, open T3 Code and write a polite reply asking for status", expected: .delegate, startsCloudWork: true),
            Turn(spoken: "Stop, stop.", expected: .stopAction),
            Turn(spoken: "Hold on", expected: .ignore),
            Turn(spoken: "Press tab and then send it", expected: .localPlan([
                .hotkey(key: "tab", modifiers: [], label: "Press Tab"),
                .hotkey(key: "return", modifiers: [], label: "Press Return"),
            ])),
            Turn(spoken: "Open TextEdit and type Hello from continuous Hexpert in the document", expected: .localType("com.apple.TextEdit", "Hello from continuous Hexpert")),

            // Scenario C: Extended side-conversation with people around the desk -> zero cloud calls -> wake-addressed question
            Turn(spoken: "Yeah bro I'm almost done give me a minute", expected: .ignore),
            Turn(spoken: "Tell her I'll be right there", expected: .ignore),
            Turn(spoken: "Did you see the game last night?", expected: .ignore),
            Turn(spoken: "This coffee is getting cold", expected: .ignore),
            Turn(spoken: "Haha no way", expected: .ignore),
            Turn(spoken: "Hey Hexpert, what's on my calendar today?", expected: .delegate, startsCloudWork: true),

            // Scenario D: Short follow-up right after an assistant reply vs bystander speech
            Turn(spoken: "Hexpert, make it shorter", expected: .delegate, recentReply: true),
            Turn(spoken: "Hey babe be right there", expected: .ignore, recentReply: true),

            // Scenario E: Portuguese + English code-switching mid-session
            Turn(spoken: "Amor o que tem pra jantar", expected: .ignore),
            Turn(spoken: "Can you summarize this document?", expected: .ignore),
            Turn(spoken: "Hexpert, can you summarize this document?", expected: .delegate, startsCloudWork: true),
            Turn(spoken: "Para com isso", expected: .stopAction),
            Turn(spoken: "Fecha o open code", expected: .localQuit("ai.opencode.desktop")),
            Turn(spoken: "Abre o Spotify", expected: .localOpen("com.spotify.client")),
            Turn(spoken: "Buscar contato João Silva", expected: .integration(.contact("João Silva"))),
            Turn(spoken: "Draft a message to Ana saying “Meet at 5!”", expected: .integration(.message(to: "Ana", text: "Meet at 5!", send: false))),
            Turn(spoken: "Find the file named Report.pdf", expected: .integration(.files("Report.pdf"))),
            Turn(spoken: "Run my Focus shortcut", expected: .integration(.runShortcut("Focus"))),
        ]

        var assistantBusy = false
        var listening = true
        var cloudDelegations = 0
        var ignoredCount = 0

        for turn in script {
            #expect(listening)
            let result = await engine.decide(
                text: turn.spoken,
                apps: Self.sampleApps,
                focusedApp: "T3 Code (Nightly)",
                computerUseAllowed: true,
                recordingActive: false,
                meetingsEnabled: false,
                continuousMode: true,
                assistantBusy: assistantBusy,
                recentAssistantReply: turn.recentReply,
                macIntegrations: MacIntegration.defaults
            )

            let actual: ExpectedAction =
                switch result.decision {
                case .integration(let action): .integration(action)
                case .openApp(let id, _): .localOpen(id)
                case .quitApp(let id, _, _): .localQuit(id)
                case .typeInApp(let id, _, _, let text, _): .localType(id ?? "", text)
                case .plan(let steps, nil): .localPlan(steps)
                case .stopAction: .stopAction
                case .ignore: .ignore
                case .delegate: .delegate
                default: .delegate
                }

            #expect(actual == turn.expected, "Turn failed for “\(turn.spoken)” (busy=\(assistantBusy)): got \(result.decision)")

            // Simulate Coordinator state transitions (mic NEVER closes on any action/interrupt/chatter!).
            switch result.decision {
            case .ignore, .stopListening, .standby:
                ignoredCount += 1
            case .desktopBatch, .integration, .stopAction, .openApp, .quitApp, .confirmApp, .typeInApp, .openInApp, .clickControl, .scrollWindow, .openURL:
                assistantBusy = false
            case .plan(_, let cloudTask):
                if cloudTask != nil {
                    cloudDelegations += 1
                    assistantBusy = turn.startsCloudWork
                } else {
                    assistantBusy = false
                }
            case .delegate:
                cloudDelegations += 1
                assistantBusy = turn.startsCloudWork
            case .startRecording, .stopRecording, .startAnnotation, .stopAnnotation, .sendAnnotation, .dictate, .scratch, .reply, .media:
                break
            }
        }

        // Only user stop button / shortcut ends listening.
        #expect(listening)
        #expect(cloudDelegations == 5)
        #expect(ignoredCount == 12)
        listening = false
        #expect(!listening)
    }

    @Test func `continuous utterance merger joins paused clauses by speech gap without dropping speech and keeps all urgent stops separate`() {
        var merger = ContinuousUtteranceMerger(maxGap: .seconds(3.5))
        let start = ContinuousClock.now
        // Even if clause 2 takes 5 seconds to speak + transcribe, the pause between clauses was 1 second -> merges!
        #expect(merger.hold("The recommended prompt is just a placeholder, you have to type it", startedAt: start, endedAt: start + .seconds(2)) == nil)
        #expect(merger.hasBuffered)
        #expect(merger.flushIfSettled(speaking: true, pendingTranscriptions: 0) == nil)
        #expect(merger.flushIfSettled(speaking: false, pendingTranscriptions: 1) == nil)
        let merged = merger.take(next: "or press tab and then send it", startedAt: start + .seconds(3))
        #expect(merged == ["The recommended prompt is just a placeholder, you have to type it or press tab and then send it"])
        #expect(!merger.hasBuffered)

        // All router-recognized stop/cancel phrases drop buffered speech instead of merging into it.
        for stopPhrase in [
            "Stop, stop.", "wait wait", "wait a second", "oh, wait a second", "Wait, cancel that",
            "stop doing that", "cancel that", "hold on", "never mind", "para com isso", "oh stop",
        ] {
            merger.hold("Open Safari", startedAt: start, endedAt: start + .seconds(1))
            let stop = merger.take(next: stopPhrase, startedAt: start + .seconds(2))
            #expect(stop == [stopPhrase], "expected urgent stop not to merge: \(stopPhrase)")
            #expect(!merger.hasBuffered)
        }

        // A held clause flushes once speaking settles with no follow-up audio.
        merger.hold("Check the thread", startedAt: start, endedAt: start + .seconds(1))
        #expect(merger.flushIfSettled(speaking: false, pendingTranscriptions: 0) == "Check the thread")
        #expect(!merger.hasBuffered)

        // Clauses past maxGap are preserved in order instead of silently dropping the first clause.
        merger.hold("Old thought", startedAt: start, endedAt: start + .seconds(1))
        #expect(merger.take(next: "Open Safari", startedAt: start + .seconds(6)) == ["Old thought", "Open Safari"])

        // The newest phrase stays known on its own, even when joined text is held again, so a command still counts.
        merger.hold("So I was going to the", startedAt: start, endedAt: start + .seconds(1))
        merger.hold("Stop listening.", startedAt: start + .seconds(2), endedAt: start + .seconds(3))
        #expect(merger.latest == "Stop listening.")
        merger.clear()
        merger.hold("So I was going to the Stop listening.", latest: "Stop listening.", startedAt: start, endedAt: start + .seconds(3))
        #expect(merger.latest == "Stop listening.")
        merger.clear()

        // A long explanation stays whole across many pauses, including the five seconds an unfinished phrase waits.
        var long = ContinuousUtteranceMerger()
        let clause = "and it should also refresh the token without asking anyone to sign in again"
        for index in 0..<30 {
            let at = start + .seconds(index * 10)
            #expect(long.hold(clause, startedAt: at, endedAt: at + .seconds(4)) == nil)
        }
        #expect(long.take(next: "Done.", startedAt: start + .seconds(300)) == [Array(repeating: clause, count: 30).joined(separator: " ") + " Done."])

        // Displaced clause from hold() overflow is returned rather than dropped.
        var tight = ContinuousUtteranceMerger(maxGap: .seconds(3.5), maxCharacters: 20)
        #expect(tight.hold("First clause here", startedAt: start, endedAt: start + .seconds(1)) == nil)
        #expect(tight.hold("Second clause here", startedAt: start + .seconds(2), endedAt: start + .seconds(3)) == "First clause here")

        // When a clause fails to transcribe, discard buffered half-sentences and leftover continuations,
        // while still allowing urgent stops and a fresh repeat after the grace window.
        var broken = ContinuousUtteranceMerger(maxGap: .seconds(8), missedGrace: .seconds(1.5))
        broken.hold("Hexpert, do this in T3 Code", startedAt: start, endedAt: start + .seconds(2))
        broken.noteMissed(endedAt: start + .seconds(5), reportedAt: start + .seconds(10))
        #expect(!broken.hasBuffered)
        #expect(broken.flushIfSettled(speaking: false, pendingTranscriptions: 0) == nil)
        // Leftover second half spoken before the error was reported is dropped instead of acting alone.
        #expect(broken.take(next: "make the download button match", startedAt: start + .seconds(6), endedAt: start + .seconds(8)) == [])
        // Another fragment spoken right after the error (within missedGrace) is also dropped in hold().
        #expect(broken.hold("and ship it", startedAt: start + .seconds(11), endedAt: start + .seconds(11.5)) == nil)
        #expect(!broken.hasBuffered)
        // A fresh repeated command after missedGrace runs normally.
        #expect(broken.take(next: "Hexpert, do this in T3 Code", startedAt: start + .seconds(13), endedAt: start + .seconds(15)) == ["Hexpert, do this in T3 Code"])
        // Urgent stops are never suppressed even immediately after a missed clause.
        broken.noteMissed(endedAt: start + .seconds(20), reportedAt: start + .seconds(21))
        #expect(broken.take(next: "Stop", startedAt: start + .seconds(21.2), endedAt: start + .seconds(21.5)) == ["Stop"])
    }

    private func builtDecisionHelper() throws -> URL {
        let root = URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
        let debugBin = root.appending(path: "target/debug/hexpert-decide")
        if FileManager.default.isExecutableFile(atPath: debugBin.path) {
            return debugBin
        }
        let process = Process()
        process.currentDirectoryURL = root
        let cargo = [
            "\(NSHomeDirectory())/.cargo/bin/cargo",
            "/opt/homebrew/bin/cargo",
            "/usr/local/bin/cargo",
        ].first { FileManager.default.isExecutableFile(atPath: $0) }
        if let cargo {
            process.executableURL = URL(fileURLWithPath: cargo)
            process.arguments = ["build", "--bin", "hexpert-decide"]
            try process.run()
            process.waitUntilExit()
            if process.terminationStatus == 0, FileManager.default.isExecutableFile(atPath: debugBin.path) {
                return debugBin
            }
        }
        let bundleBin = root.appending(path: "build/Hexpert.app/Contents/Helpers/hexpert-decide")
        if FileManager.default.isExecutableFile(atPath: bundleBin.path) {
            return bundleBin
        }
        throw HexEngineError(message: "hexpert-decide helper not built yet")
    }
}
