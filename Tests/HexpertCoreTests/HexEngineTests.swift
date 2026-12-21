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

    @Test func `audio meter stays quiet on silence, rises on speech, and decays smoothly`() {
        var meter = AudioMeter.silent
        meter.ingest([Float](repeating: 0, count: 512))
        #expect(meter.level == 0)

        let speech = (0..<512).map { Float(sin(Double($0) * 0.25)) * 0.15 }
        meter.ingest(speech)
        let peak = meter.level
        #expect(peak > 0.5)

        meter.ingest([Float](repeating: 0, count: 512))
        #expect(meter.level < peak && meter.level > 0)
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
}
