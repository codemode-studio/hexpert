import Foundation
@testable import HexpertCore
import Testing

struct VoiceGateTests {
    /// Speech-like sound: syllables with short dips between them.
    private func talk(_ seconds: Double, level: Float) -> [Float] {
        (0..<Int(seconds * Double(WAV.sampleRate))).map { index in
            let time = Double(index) / Double(WAV.sampleRate)
            let syllable = time.truncatingRemainder(dividingBy: 0.3) < 0.2 ? 1.0 : 0.2
            return level * Float(syllable * sin(2 * .pi * 180 * time) * 2.0.squareRoot())
        }
    }

    private func loudness(_ samples: ArraySlice<Float>) -> Float {
        (samples.reduce(0) { $0 + $1 * $1 } / Float(max(1, samples.count))).squareRoot()
    }

    @Test func `a voice is taken out of a video that keeps playing, without the video's own words`() throws {
        var gate = VoiceGate()
        #expect(gate.ingest(talk(20, level: 0.02)).count <= 1)
        _ = gate.takeHeardVoice()
        let heard = gate.ingest(talk(1.2, level: 0.1) + talk(0.8, level: 0.02) + talk(1.5, level: 0.1) + talk(5, level: 0.02))
        let phrase = try #require(heard.first)
        #expect(heard.count == 1 && gate.takeHeardVoice())
        #expect((3.4...4.6).contains(Double(phrase.count) / Double(WAV.sampleRate)))
        let voice = phrase.count / 2
        #expect(phrase.map(abs).max()! > 0.1)
        let middle = phrase[(voice - WAV.sampleRate / 10)..<(voice + WAV.sampleRate / 10)]
        #expect(loudness(middle) < 0.01, "The video is turned down in the pause between the user's words")
    }

    @Test func `the user's own voice doesn't raise the bar once they are back`() {
        var gate = VoiceGate()
        _ = gate.ingest(talk(20, level: 0.02))
        #expect(!gate.ingest(talk(3, level: 0.1) + talk(2, level: 0.02)).isEmpty)
        gate.userReturned(byVoice: true)
        for _ in 0..<8 {
            #expect(gate.ingest(talk(6, level: 0.1) + talk(2, level: 0.02)).count == 1)
        }
    }

    @Test func `coming back to a quiet room is heard once`() {
        var gate: VoiceGate? = VoiceGate()
        var segmenter = ContinuousVoiceSegmenter(configuration: .init(silenceSeconds: SpeechEnding.longestPause + 0.4))
        let audio = [Float](repeating: 0.002, count: WAV.sampleRate * 5) + talk(1.2, level: 0.1) + [Float](repeating: 0.002, count: WAV.sampleRate * 5)
        var phrases = 0
        for start in stride(from: 0, to: audio.count, by: WAV.sampleRate * 6 / 100) {
            let chunk = Array(audio[start..<min(audio.count, start + WAV.sampleRate * 6 / 100)])
            _ = segmenter.ingest(chunk)
            if let heard = gate?.ingest(chunk, alongside: &segmenter, away: phrases == 0) {
                phrases += heard.phrases.count
                if phrases > 0 { gate?.userReturned(byVoice: true) }
                if heard.settled { gate = nil }
            } else if segmenter.pausedSeconds >= 1.5, segmenter.finish() != nil {
                phrases += 1
            }
        }
        #expect(phrases == 1 && gate == nil)
    }

    @Test func `ordinary listening takes over only once the room is quiet`() {
        var gate = VoiceGate()
        _ = gate.ingest(talk(20, level: 0.02))
        #expect(!gate.roomIsQuiet)
        _ = gate.ingest([Float](repeating: 0.002, count: WAV.sampleRate * 2))
        #expect(!gate.roomIsQuiet)
        _ = gate.ingest([Float](repeating: 0.002, count: WAV.sampleRate * 2))
        #expect(gate.roomIsQuiet)
        _ = gate.ingest(talk(3, level: 0.01))
        #expect(!gate.roomIsQuiet, "Soft narration isn't quiet")
    }
}
