import AVFAudio
import Foundation
import Testing

@testable import HexpertCore

struct MeetingRecorderTests {
    private let archive = MeetingArchive(folder: FileManager.default.temporaryDirectory.appending(path: UUID().uuidString))
    private let meeting = MeetingRecording(title: "Plan / Release", startedAt: Date(timeIntervalSince1970: 100))
    private let voice = [Float](repeating: 0.25, count: 8_000)
    private let quiet = [Float](repeating: 0, count: 8_000)

    @Test func `conversion follows the delivered microphone rate when the output runs at a different rate`() throws {
        let device = try #require(AVAudioFormat(standardFormatWithSampleRate: 48_000, channels: 1))
        let graph = try #require(AVAudioFormat(standardFormatWithSampleRate: 96_000, channels: 1))
        let resampler = try AudioResampler(from: graph)
        let buffer = try #require(AVAudioPCMBuffer(pcmFormat: device, frameCapacity: 4_800))
        buffer.frameLength = buffer.frameCapacity
        let samples = try #require(buffer.floatChannelData?[0])
        samples.update(repeating: 0.2, count: Int(buffer.frameLength))
        let result = try resampler.convert(buffer)
        #expect(abs(result.count - 1_600) < 32)
    }

    @Test(arguments: [44_100, 48_000, 96_000])
    func `irregular hardware buffers retain their duration after wrapping and conversion`(rate: Int) throws {
        let buffer = try OutputBuffer(sampleRate: Double(rate))
        var captured = 0
        var output = 0
        var block = [Float](repeating: 0.15, count: 1_253)
        for index in 0..<350 {
            block.withUnsafeMutableBytes { bytes in
                buffer.push(AudioBuffer(mNumberChannels: 1, mDataByteSize: UInt32(bytes.count), mData: bytes.baseAddress))
            }
            captured += block.count
            if index.isMultiple(of: 8) { output += try buffer.drain().count }
        }
        output += try buffer.drain().count
        let expected = captured * WAV.sampleRate / rate
        #expect(abs(output - expected) < 128)
    }

    @Test func `live lines retain their speaker and stopping flushes the last words and aligns both tracks`() async throws {
        defer { try? FileManager.default.removeItem(at: archive.folder) }
        let recorder = try MeetingRecorder(archive: archive, recording: meeting)
        let (audio, input) = MeetingRecorder.Input.makeStream()
        input.yield(MeetingAudio(source: .system, startSample: 0, samples: voice + quiet))
        let answer = voice.map { -$0 }
        input.yield(MeetingAudio(source: .microphone, startSample: 16_000, samples: answer))
        input.finish()
        let result = try await recorder.record(
            audio, transcribe: { $0.range(of: WAV.pcm([-0.25])) == nil ? "How would you do that?" : "I would start here." },
            onLine: { line in
                let saved = try? await archive.transcript(meeting.id)
                #expect(saved?.contains(line) == true)
            }, onWarning: { Issue.record("\($0)") }, onCaptureFailure: { Issue.record("\($0)") })
        #expect(try archive.recording(meeting.id) == result)
        #expect(result.endedAt == meeting.startedAt.addingTimeInterval(1.5))
        let lines = try await archive.transcript(meeting.id)
        let formatted = lines.map(\.formatted)
        #expect(formatted == ["[00:00] Them: How would you do that?", "[00:01] You: I would start here."])
        #expect(try Data(contentsOf: archive.audioURL(meeting.id, source: .microphone)) == WAV.encode(quiet + quiet + answer))
        #expect(try Data(contentsOf: archive.audioURL(meeting.id, source: .system)) == WAV.encode(voice + quiet + quiet))
    }

    @Test func `only the repeated words at a continuous speech boundary are removed`() async throws {
        defer { try? FileManager.default.removeItem(at: archive.folder) }
        let recorder = try MeetingRecorder(archive: archive, recording: meeting)
        let (audio, input) = MeetingRecorder.Input.makeStream()
        input.yield(MeetingAudio(source: .system, startSample: 0, samples: [Float](repeating: 0.3, count: 91_000)))
        input.finish()
        _ = try await recorder.record(
            audio, transcribe: { $0.count > 150_000 ? "I would use a token bucket." : "Token bucket per user." },
            onLine: { _ in }, onWarning: { Issue.record("\($0)") }, onCaptureFailure: { Issue.record("\($0)") })
        let lines = try await archive.transcript(meeting.id)
        #expect(lines.map(\.text) == ["I would use a token bucket.", "per user."])
    }

    @Test func `delayed speaker leakage stays in raw audio but is transcribed only once`() async throws {
        defer { try? FileManager.default.removeItem(at: archive.folder) }
        let recorder = try MeetingRecorder(archive: archive, recording: meeting)
        let (audio, input) = MeetingRecorder.Input.makeStream()
        let speech = (0..<8_000).map { Float(($0 / 320) % 4 + 1) * 0.1 }
        let leak = [Float](repeating: 0, count: 1_600) + speech.map { $0 * 0.2 } + quiet
        input.yield(MeetingAudio(source: .system, startSample: 0, samples: speech + quiet + quiet))
        input.yield(MeetingAudio(source: .microphone, startSample: 0, samples: leak))
        input.finish()
        _ = try await recorder.record(
            audio, transcribe: { _ in "Where do we start?" },
            onLine: { _ in }, onWarning: { Issue.record("\($0)") }, onCaptureFailure: { Issue.record("\($0)") })
        let lines = try await archive.transcript(meeting.id)
        #expect(lines.map(\.source) == [.system])
        let mic = try Data(contentsOf: archive.audioURL(meeting.id, source: .microphone))
        #expect(mic.dropFirst(44).starts(with: WAV.encode(leak).dropFirst(44)))
    }

    @Test func `a failed transcription leaves a playable recording and a visible warning`() async throws {
        defer { try? FileManager.default.removeItem(at: archive.folder) }
        let recorder = try MeetingRecorder(archive: archive, recording: meeting)
        let (audio, input) = MeetingRecorder.Input.makeStream()
        input.yield(MeetingAudio(source: .microphone, startSample: 0, samples: voice + quiet + voice))
        input.finish()
        let result = try await recorder.record(
            audio, transcribe: { _ in throw ToolError("Speech unavailable.") },
            onLine: { _ in Issue.record("Unexpected text") }, onWarning: { message in #expect(message.contains("Speech unavailable.")) },
            onCaptureFailure: { Issue.record("\($0)") })
        #expect(result.issue?.contains("Speech unavailable.") == true)
        #expect(try archive.recording(meeting.id).issue == result.issue)
        #expect(try Data(contentsOf: archive.audioURL(meeting.id, source: .microphone)) == WAV.encode(voice + quiet + voice))
    }

    @Test func `an input failure still aligns the tracks and flushes the last words`() async throws {
        defer { try? FileManager.default.removeItem(at: archive.folder) }
        let recorder = try MeetingRecorder(archive: archive, recording: meeting)
        let (audio, input) = MeetingRecorder.Input.makeStream()
        input.yield(MeetingAudio(source: .system, startSample: 0, samples: quiet + voice))
        input.yield(MeetingAudio(source: .microphone, startSample: 0, samples: quiet))
        input.finish(throwing: ToolError("Input disconnected."))
        let result = try await recorder.record(
            audio, transcribe: { _ in "See you soon." }, onLine: { _ in },
            onWarning: { Issue.record("\($0)") }, onCaptureFailure: { #expect($0 == "Input disconnected.") })
        #expect(result.issue == "Input disconnected.")
        #expect(result.endedAt == meeting.startedAt.addingTimeInterval(1))
        let lines = try await archive.transcript(meeting.id)
        #expect(lines.map(\.text) == ["See you soon."])
        let mic = try Data(contentsOf: archive.audioURL(meeting.id, source: .microphone))
        #expect(mic == WAV.encode(quiet + quiet))
    }

    @Test func `recovery skips active writers and repairs surviving tracks after an interruption`() async throws {
        defer { try? FileManager.default.removeItem(at: archive.folder) }
        var writer: MeetingRecorder? = try MeetingRecorder(archive: archive, recording: meeting)
        try await archive.recoverInterrupted()
        #expect(try archive.recording(meeting.id).endedAt == nil)
        let url = archive.audioURL(meeting.id, source: .system)
        #expect(writer?.recording == meeting)
        writer = nil
        try (WAV.encode([]) + WAV.encode(voice).dropFirst(44)).write(to: url)
        try FileManager.default.removeItem(at: archive.audioURL(meeting.id, source: .microphone))
        try await archive.recoverInterrupted()
        let result = try archive.recording(meeting.id)
        #expect(result.endedAt == meeting.startedAt.addingTimeInterval(0.5))
        #expect(result.issue?.contains("interrupted") == true)
        #expect(try Data(contentsOf: url) == WAV.encode(voice))
    }
}
