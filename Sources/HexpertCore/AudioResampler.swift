import AVFAudio
import os
import Synchronization

package final class AudioResampler {
    private var converter: AVAudioConverter
    private let target: AVAudioFormat

    package init(from format: AVAudioFormat) throws {
        guard let target = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: Double(WAV.sampleRate), channels: 1, interleaved: false),
            let converter = AVAudioConverter(from: format, to: target)
        else { throw HexEngineError(message: "Hexpert can't read this audio format.") }
        self.converter = converter
        self.target = target
    }

    package func convert(_ buffer: AVAudioPCMBuffer) throws -> [Float] {
        if converter.inputFormat != buffer.format {
            guard let changed = AVAudioConverter(from: buffer.format, to: target) else {
                throw HexEngineError(message: "Hexpert can't read the new audio format.")
            }
            converter = changed
        }
        let capacity = AVAudioFrameCount(Double(buffer.frameLength) * target.sampleRate / buffer.format.sampleRate) + 32
        guard let output = AVAudioPCMBuffer(pcmFormat: target, frameCapacity: capacity) else {
            throw HexEngineError(message: "Couldn't allocate an audio buffer.")
        }
        let input = OSAllocatedUnfairLock(uncheckedState: (buffer: buffer, consumed: AVAudioFrameCount(0)))
        var error: NSError?
        let result = converter.convert(to: output, error: &error) { @Sendable requested, status in
            let packet = input.withLockUnchecked { state -> AVAudioPCMBuffer? in
                let count = min(requested, state.buffer.frameLength - state.consumed)
                guard count > 0 else { return nil }
                let packet = count == state.buffer.frameLength
                    ? state.buffer
                    : Self.slice(state.buffer, offset: state.consumed, count: count)
                if packet != nil { state.consumed += count }
                return packet
            }
            status.pointee = packet == nil ? .noDataNow : .haveData
            return packet
        }
        let consumed = input.withLock { $0.consumed }
        guard result != .error, consumed == buffer.frameLength, let channel = output.floatChannelData?[0] else {
            throw HexEngineError(message: error?.localizedDescription ?? "Audio conversion failed.")
        }
        return Array(UnsafeBufferPointer(start: channel, count: Int(output.frameLength)))
    }

    // AVAudioConverter can request fewer frames than the tap delivered and discard any excess.
    private static func slice(_ input: AVAudioPCMBuffer, offset: AVAudioFrameCount, count: AVAudioFrameCount) -> AVAudioPCMBuffer? {
        guard let part = AVAudioPCMBuffer(pcmFormat: input.format, frameCapacity: count) else { return nil }
        part.frameLength = count
        let stride = Int(input.format.streamDescription.pointee.mBytesPerFrame)
        for (source, destination) in zip(UnsafeMutableAudioBufferListPointer(input.mutableAudioBufferList),
                                         UnsafeMutableAudioBufferListPointer(part.mutableAudioBufferList)) {
            guard let from = source.mData, let to = destination.mData else { return nil }
            to.copyMemory(from: from + Int(offset) * stride, byteCount: Int(count) * stride)
        }
        return part
    }
}

/// Live microphone amplitude and downsampled waveform for the island's voice visualizer.
public struct AudioMeter: Sendable, Equatable {
    public static let pointCount = 9
    public static let silent = AudioMeter(level: 0, wave: [Float](repeating: 0, count: pointCount))

    public var level: Float
    public var wave: [Float]

    public init(level: Float, wave: [Float]) {
        self.level = level
        self.wave = wave
    }

    public mutating func ingest(_ samples: [Float]) {
        guard !samples.isEmpty else { return }
        let windowCount = min(samples.count, 512)
        let window = samples[(samples.count - windowCount)...]
        var power: Float = 0
        for sample in window { power += sample * sample }
        let rms = (power / Float(windowCount)).squareRoot()
        let db = 20 * log10f(rms + 1e-6)
        let target = min(1, max(0, (db + 58) / 36))
        level += (target - level) * (target > level ? 0.65 : 0.24)

        let stride = max(1, windowCount / Self.pointCount)
        let norm = max(0.008, rms)
        var next = [Float](repeating: 0, count: Self.pointCount)
        for index in 0..<Self.pointCount {
            let start = window.startIndex + min(windowCount - 1, index * stride)
            let end = min(window.endIndex, start + stride)
            var sum: Float = 0
            for pos in start..<end { sum += samples[pos] }
            let average = sum / Float(max(1, end - start))
            let shaped = tanhf(average / norm) * level
            next[index] = (index < wave.count ? wave[index] : 0) * 0.35 + shaped * 0.65
        }
        wave = next
    }
}

// Core Audio's real-time callback is the only writer. The capture actor is the only reader.
// Publishing the indices after each copy keeps the callback allocation-free and lock-free.
package final class OutputBuffer: @unchecked Sendable {
    private let capacity: Int
    private let storage: UnsafeMutablePointer<Float>
    private let produced = Atomic(0)
    private let consumed = Atomic(0)
    private let failed = Atomic(false)
    private let format: AVAudioFormat
    private let resampler: AudioResampler

    package init(sampleRate: Double) throws {
        guard let format = AVAudioFormat(standardFormatWithSampleRate: sampleRate, channels: 1) else {
            throw HexEngineError(message: "Unsupported system audio sample rate.")
        }
        self.format = format
        resampler = try AudioResampler(from: format)
        capacity = Int(sampleRate) * 4
        storage = .allocate(capacity: capacity)
        storage.initialize(repeating: 0, count: capacity)
    }

    deinit {
        storage.deinitialize(count: capacity)
        storage.deallocate()
    }

    package func push(_ buffer: AudioBuffer) {
        let count = Int(buffer.mDataByteSize) / MemoryLayout<Float>.size
        guard count > 0 else { return }
        let end = produced.load(ordering: .relaxed)
        guard let samples = buffer.mData?.assumingMemoryBound(to: Float.self), buffer.mNumberChannels == 1,
            end + count - consumed.load(ordering: .acquiring) <= capacity
        else {
            failed.store(true, ordering: .releasing)
            return
        }
        let offset = end % capacity
        let first = min(count, capacity - offset)
        (storage + offset).update(from: samples, count: first)
        if first < count { storage.update(from: samples + first, count: count - first) }
        produced.store(end + count, ordering: .releasing)
    }

    package func drain() throws -> [Float] {
        guard !failed.load(ordering: .acquiring) else { throw HexEngineError(message: "System audio was interrupted.") }
        let start = consumed.load(ordering: .relaxed)
        let count = produced.load(ordering: .acquiring) - start
        guard count > 0 else { return [] }
        guard let input = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(count)),
            let target = input.floatChannelData?[0] else { throw HexEngineError(message: "Couldn't read system audio.") }
        let offset = start % capacity
        let first = min(count, capacity - offset)
        target.update(from: storage + offset, count: first)
        if first < count { (target + first).update(from: storage, count: count - first) }
        consumed.store(start + count, ordering: .releasing)
        input.frameLength = AVAudioFrameCount(count)
        return try resampler.convert(input)
    }
}
