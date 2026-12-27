import Foundation
import Testing

@testable import HexpertCore

struct HexEngineTests {
    @Test func `speech written in an alphabet the user doesn't read is spelled in theirs`() {
        #expect(HexEngine.latinized("Стоп, стоп.", languages: ["en-BR", "pt-BR", "auto"]) == "Stop, stop.")
        #expect(HexEngine.latinized("Стоп, стоп.", languages: ["en-US", "ru-RU", "auto"]) == "Стоп, стоп.")
        #expect(HexEngine.latinized("Стоп, стоп.", languages: ["en-US", "ru"]) == "Стоп, стоп.")
        #expect(HexEngine.latinized("Não, amanhã às 10!", languages: ["pt-BR", "auto"]) == "Não, amanhã às 10!")
    }

    @Test func `The handshake gives the engine's address, token and process`() throws {
        let endpoint = try HexEngine.endpoint(
            fromHandshake: #"{"type":"ready","url":"http://127.0.0.1:51813","token":"hex_abc","apiVersion":"2","pid":82899}"#)
        #expect(endpoint == HexEngine.Endpoint(url: URL(string: "http://127.0.0.1:51813")!, token: "hex_abc", pid: 82899))
        #expect(throws: HexEngineError.self) { try HexEngine.endpoint(fromHandshake: "Starting Hex…") }
    }

    @Test(.timeLimit(.minutes(1))) func `a second engine starts beside the first, which exits once nothing uses it`() async throws {
        let root = FileManager.default.temporaryDirectory.appending(path: "hexpert-engines-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: root) }
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        let executable = root.appending(path: "hex")
        try Data("""
        #!/bin/sh
        echo '{"type":"ready","url":"http://127.0.0.1:1","token":"test","pid":'$$'}'
        cat > /dev/null
        echo closed > "$HEX_APPLICATION_SUPPORT_DIR/exit"
        """.utf8).write(to: executable)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: executable.path)
        func start(_ name: String) async throws -> HexEngine {
            let folder = root.appending(path: name)
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
            #expect(mkfifo(folder.appending(path: "exit").path, 0o600) == 0)
            return try await HexEngine(executable: executable, supportFolder: folder, logURL: folder.appending(path: "log"))
        }
        func waitForExit(_ name: String) throws -> Data? {
            try FileHandle(forReadingFrom: root.appending(path: "\(name)/exit")).readToEnd()
        }
        let second: HexEngine
        do {
            let first = try await start("first")
            second = try await start("second")
            withExtendedLifetime(first) {}
        }
        #expect(try waitForExit("first") == Data("closed\n".utf8))
        await second.stop()
        #expect(try waitForExit("second") == Data("closed\n".utf8))
    }

    @Test func `Model loading reports its steps, finishes on ok and passes the engine's error through`() throws {
        #expect(try HexEngine.prepareEvent(from: #"{"type":"downloading","downloadedBytes":250,"totalBytes":1000}"#)
            == .progress(.downloading(fraction: 0.25)))
        #expect(try HexEngine.prepareEvent(from: #"{"type":"loading"}"#) == .progress(.loading))
        #expect(try HexEngine.prepareEvent(from: #" {"type":"ok"}"#) == .ready)
        #expect(throws: HexEngineError(message: "No space left on device")) {
            try HexEngine.prepareEvent(from: #"{"type":"error","error":{"code":"io","message":"No space left on device"}}"#)
        }
    }

    @Test func `The model list gives each model's languages and whether it's downloaded`() throws {
        let models = try HexEngine.models(from: Data(#"""
            [{"id":"parakeet_unified_en","name":"Parakeet Unified English","installed":true,"verified":true,"managed":true,"downloadBytes":731000000,"languages":["en"],"supportsLanguageDetection":false,"source":"download"},
             {"id":"parakeet_v3","name":"Parakeet v3","installed":false,"verified":false,"managed":true,"downloadBytes":null,"languages":["pt","en","auto"],"supportsLanguageDetection":true,"source":"download"},
             {"id":"whisper_large_v3_turbo","name":"Whisper large-v3-turbo","installed":true,"downloadBytes":886381824,"languages":["*","auto"],"supportsLanguageDetection":true}]
            """#.utf8))
        #expect(models.map(\.id) == ["parakeet_unified_en", "parakeet_v3", "whisper_large_v3_turbo"])
        #expect(HexEngine.Model.preferred(for: "auto", current: models[0], models: models) == models[2])
        #expect(HexEngine.Model.preferred(for: "pt", current: models[0], models: models) == models[2])
        #expect(HexEngine.Model.preferred(for: "en", current: models[0], models: models) == models[0])
        #expect(HexEngine.Model.preferred(for: "auto", current: models[0], models: Array(models.prefix(2))) == models[1])
        #expect(HexEngine.Model.preferred(for: "auto", current: models[0], models: [models[0]]) == nil)
        #expect(models[2].languages.contains("pt") && !models[2].languages.contains("*"))
        #expect(models[0].installed && models[0].downloadBytes == 731_000_000)
        #expect(models[1].languages == ["pt", "en"] && models[1].detectsLanguage && models[1].downloadBytes == nil)
    }

    @Test func `A transcription's text is trimmed`() throws {
        #expect(try HexEngine.transcript(from: Data(#"{"transcript":" Why Rust? ","durationMs":919}"#.utf8)) == "Why Rust?")
    }

    @Test func `only trailing quiet audio may reuse a local preview, tolerating ambient mic floor`() async throws {
        let voice = [Float](repeating: 0.08, count: WAV.sampleRate)
        let ambient = [Float](repeating: 0.002, count: WAV.sampleRate / 4)
        let transcribe: @Sendable ([Float]) async throws -> String = { _ in "Open the brief" }
        #expect(SpeechPreview(samples: voice, transcribe: transcribe) == nil)
        #expect(SpeechPreview(samples: ambient + ambient + ambient, transcribe: transcribe) == nil)
        let initial = voice + ambient
        let preview = try #require(SpeechPreview(samples: initial, transcribe: transcribe))
        #expect(await preview.result(for: initial + ambient) == "Open the brief")
        #expect(await preview.result(for: initial + ambient + voice + ambient) == nil)
        #expect(await preview.result(for: initial + [Float](repeating: 0.03, count: 800)) == nil)
        #expect(await preview.result(for: voice) == nil)
    }

    @Test func `WAV holds 16 kHz mono 16-bit samples, clamped`() {
        let wav = WAV.encode([0, 1, -2, .nan])
        #expect(wav.count == 44 + 8)
        #expect(String(decoding: wav[0..<4], as: UTF8.self) == "RIFF")
        let int32 = { (at: Int) in wav[at..<at + 4].withUnsafeBytes { $0.loadUnaligned(as: UInt32.self).littleEndian } }
        let int16 = { (at: Int) in wav[at..<at + 2].withUnsafeBytes { $0.loadUnaligned(as: Int16.self).littleEndian } }
        #expect(int32(4) == 36 + 8)
        #expect(int32(24) == 16_000)
        #expect(int32(40) == 8)
        #expect([int16(44), int16(46), int16(48), int16(50)] == [0, .max, -.max, 0])
    }

    @Test func `audio meter rests in a quiet room, moves a bar per part of the voice, and falls between syllables`() {
        func tone(_ hertz: Double, _ level: Double, seconds: Double) -> [Float] {
            (0..<Int(48_000 * seconds)).map { Float(sin(2 * .pi * hertz * Double($0) / 48_000) * level) }
        }
        func hear(_ samples: [Float], with meter: inout AudioMeter) {
            for start in stride(from: 0, to: samples.count, by: 512) {
                meter.ingest(samples[start..<min(start + 512, samples.count)], sampleRate: 48_000)
            }
        }
        var meter = AudioMeter.silent
        hear(tone(180, 0.0005, seconds: 1), with: &meter)
        #expect(meter.bands.max() < 0.1)

        hear(tone(180, 0.1, seconds: 0.15), with: &meter)
        #expect(meter.bands[0] > 0.8 && meter.bands[2] < 0.5)
        hear([Float](repeating: 0, count: 9_600), with: &meter)
        #expect(meter.bands.max() < 0.2)

        // A hiss lifts the high bar, and a softer voice still fills its bar once the loud one is forgotten.
        hear(tone(6_000, 0.05, seconds: 0.15), with: &meter)
        #expect(meter.bands[2] > 0.8 && meter.bands[0] < 0.5)
    }

    @Test func `voice endpoint detector ignores ambient noise and clicks, ends after trailing silence, and times out when silent`() {
        let quiet = [Float](repeating: 0.002, count: WAV.sampleRate) // 1.0s
        let click = [Float](repeating: 0.2, count: WAV.sampleRate / 20) // 50ms transient click
        let speech = [Float](repeating: 0.12, count: WAV.sampleRate / 2) // 0.5s speech

        #expect(VoiceEndpointDetector.evaluate(samples: quiet) == .waiting)
        #expect(VoiceEndpointDetector.evaluate(samples: quiet + click + quiet + quiet) == .waiting)
        #expect(VoiceEndpointDetector.evaluate(samples: quiet + speech + [Float](repeating: 0.002, count: WAV.sampleRate / 2)) == .speaking)
        #expect(VoiceEndpointDetector.evaluate(samples: quiet + speech + quiet) == .ended)
        #expect(VoiceEndpointDetector.evaluate(samples: [Float](repeating: 0.002, count: WAV.sampleRate * 9)) == .timedOut)

        // Room/fan ambient noise above 0.014 and a single 50ms breath blip must still end cleanly.
        let roomFloor = [Float](repeating: 0.024, count: WAV.sampleRate / 2) // 0.5s
        let loudSpeech = [Float](repeating: 0.14, count: WAV.sampleRate / 2)
        let breathBlip = [Float](repeating: 0.05, count: WAV.sampleRate / 20) // 50ms single-frame blip
        #expect(VoiceEndpointDetector.evaluate(samples: roomFloor + loudSpeech + roomFloor + breathBlip + roomFloor) == .ended)
    }

    @Test func `engine keeps retrying queue-full for real speech, skips optional retries, and never overlaps a cancelled request`() async throws {
        let wav = WAV.encode([0, 0.2, -0.2, 0])
        let url = URL(string: "http://127.0.0.1:1/transcriptions")!
        let reply: @Sendable (Int, String) -> (Data, URLResponse) = { status, json in
            (Data(json.utf8), HTTPURLResponse(url: url, statusCode: status, httpVersion: nil, headerFields: nil)!)
        }

        // 1. Retries queue-full past the old 2-attempt cap until the engine frees up, and throws when exhausted.
        actor RetryCounter {
            var calls = 0
            var sleeps = 0
            let reply: @Sendable (Int, String) -> (Data, URLResponse)
            init(reply: @escaping @Sendable (Int, String) -> (Data, URLResponse)) { self.reply = reply }
            func next(failCount: Int) -> (Data, URLResponse) {
                calls += 1
                if calls <= failCount { return reply(503, #"{"code":"queue-full"}"#) }
                return reply(200, #"{"transcript":"Open T3 Code"}"#)
            }
            func recordSleep() { sleeps += 1 }
        }
        let counter = RetryCounter(reply: reply)
        let retrying = HexEngine(
            queueRetryTimeout: .seconds(5), queueRetryBaseDelay: .milliseconds(10), maxQueueRetries: 6,
            sleep: { _ in await counter.recordSleep() },
            transport: { _, _ in await counter.next(failCount: 5) }
        )
        #expect(try await retrying.transcribe(wav) == "Open T3 Code")
        #expect(await counter.calls == 6)
        #expect(await counter.sleeps == 5)

        let exhausted = HexEngine(
            queueRetryTimeout: .seconds(5), queueRetryBaseDelay: .zero, maxQueueRetries: 3,
            sleep: { _ in },
            transport: { _, _ in reply(503, #"{"code":"queue-full"}"#) }
        )
        #expect(try await exhausted.transcribe(wav, optional: true) == "")
        await #expect(throws: HexEngineError(message: "Hex's engine refused the request: queue-full.")) {
            _ = try await exhausted.transcribe(wav)
        }

        // 2. Cancelling a speculative call mid-flight exits the caller immediately without sending a second
        //    request to the backend before the first finishes.
        actor OverlapGuard {
            var active = 0
            var maxConcurrent = 0
            var startedCount = 0
            private var released = false
            private var firstStarted: CheckedContinuation<Void, Never>?
            private var releaseFirst: CheckedContinuation<Void, Never>?
            let reply: @Sendable (Int, String) -> (Data, URLResponse)
            init(reply: @escaping @Sendable (Int, String) -> (Data, URLResponse)) { self.reply = reply }

            func waitForFirstStart() async {
                if startedCount > 0 { return }
                await withCheckedContinuation { firstStarted = $0 }
            }

            func finishFirst() {
                released = true
                releaseFirst?.resume()
                releaseFirst = nil
            }

            func handle() async -> (Data, URLResponse) {
                startedCount += 1
                let index = startedCount
                active += 1
                maxConcurrent = max(maxConcurrent, active)
                if index == 1 {
                    firstStarted?.resume()
                    firstStarted = nil
                    if !released {
                        await withCheckedContinuation { releaseFirst = $0 }
                    }
                }
                active -= 1
                return reply(200, index == 1 ? #"{"transcript":"partial"}"# : #"{"transcript":"full sentence"}"#)
            }
        }
        let guardServer = OverlapGuard(reply: reply)
        let serialized = HexEngine(queueRetryBaseDelay: .zero, sleep: { _ in }) { _, _ in
            await guardServer.handle()
        }
        let speculative = Task { try await serialized.transcribe(wav, optional: true) }
        await guardServer.waitForFirstStart()
        speculative.cancel()
        await #expect(throws: CancellationError.self) { _ = try await speculative.value }
        // Optional calls still see the engine as busy while the cancelled upload finishes on the backend.
        #expect(try await serialized.transcribe(wav, optional: true) == "")
        let real = Task { try await serialized.transcribe(wav, optional: false) }
        await guardServer.finishFirst()
        #expect(try await real.value == "full sentence")
        #expect(await guardServer.maxConcurrent == 1)

        // 3. Cancelling a queued waiter must not stall another waiter queued behind it.
        actor Gate {
            var count = 0
            private var unlocked = false
            private var firstEntered: CheckedContinuation<Void, Never>?
            private var releaseFirst: CheckedContinuation<Void, Never>?
            let reply: @Sendable (Int, String) -> (Data, URLResponse)
            init(reply: @escaping @Sendable (Int, String) -> (Data, URLResponse)) { self.reply = reply }

            func waitFirst() async {
                if count > 0 { return }
                await withCheckedContinuation { firstEntered = $0 }
            }
            func unlockFirst() {
                unlocked = true
                releaseFirst?.resume()
                releaseFirst = nil
            }
            func call() async -> (Data, URLResponse) {
                count += 1
                let n = count
                if n == 1 {
                    firstEntered?.resume()
                    firstEntered = nil
                    if !unlocked {
                        await withCheckedContinuation { releaseFirst = $0 }
                    }
                }
                return reply(200, #"{"transcript":"ok \#(n)"}"#)
            }
        }
        let gate = Gate(reply: reply)
        let queued = HexEngine(queueRetryBaseDelay: .zero, sleep: { _ in }) { _, _ in await gate.call() }
        let first = Task { try await queued.transcribe(wav) }
        await gate.waitFirst()
        let cancelledWaiter = Task { try await queued.transcribe(wav) }
        let secondWaiter = Task { try await queued.transcribe(wav) }
        cancelledWaiter.cancel()
        await #expect(throws: CancellationError.self) { _ = try await cancelledWaiter.value }
        await gate.unlockFirst()
        #expect(try await first.value == "ok 1")
        #expect(try await secondWaiter.value == "ok 2")
    }
}
