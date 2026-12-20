import AVFoundation
import CoreMedia
import HexpertCore
import SoundAnalysis
import Synchronization

/// On-device macOS speech classifier powered by SoundAnalysis.
/// Runs off the main actor and returns a 0...1 speech confidence for each 16 kHz mono PCM chunk.
actor SpeechActivityClassifier {
    private let format: AVAudioFormat
    private let analyzer: SNAudioStreamAnalyzer
    private let observer = Observer()
    private var position: AVAudioFramePosition = 0

    init() throws {
        guard let format = AVAudioFormat(
            commonFormat: .pcmFormatFloat32, sampleRate: Double(WAV.sampleRate), channels: 1, interleaved: false)
        else { throw HexEngineError(message: "Couldn't configure the speech classifier audio format.") }
        let analyzer = SNAudioStreamAnalyzer(format: format)
        let request = try SNClassifySoundRequest(classifierIdentifier: .version1)
        request.windowDuration = CMTime(seconds: 0.5, preferredTimescale: Int32(WAV.sampleRate))
        request.overlapFactor = 0.8
        try analyzer.add(request, withObserver: observer)
        self.format = format
        self.analyzer = analyzer
    }

    func ingest(_ samples: [Float]) -> Float? {
        guard !samples.isEmpty else { return observer.confidence }
        guard let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(samples.count)),
            let channel = buffer.floatChannelData?[0]
        else { return observer.confidence }
        buffer.frameLength = AVAudioFrameCount(samples.count)
        samples.withUnsafeBufferPointer { source in
            if let base = source.baseAddress {
                channel.update(from: base, count: samples.count)
            }
        }
        analyzer.analyze(buffer, atAudioFramePosition: position)
        position += AVAudioFramePosition(samples.count)
        return observer.confidence
    }

    func finish() {
        analyzer.completeAnalysis()
    }
}

nonisolated private final class Observer: NSObject, SNResultsObserving, @unchecked Sendable {
    private let latest = Mutex<Float?>(nil)

    var confidence: Float? { latest.withLock { $0 } }

    func request(_ request: SNRequest, didProduce result: SNResult) {
        guard let classification = result as? SNClassificationResult else { return }
        let speech = classification.classification(forIdentifier: "speech")?.confidence ?? 0
        let whispering = classification.classification(forIdentifier: "whispering")?.confidence ?? 0
        latest.withLock { $0 = Float(max(speech, whispering)) }
    }
}
