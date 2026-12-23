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

public struct AudioMeter: Sendable, Equatable {
    public static let silent = AudioMeter()
    /// The low, middle and high parts of the voice, each from 0 to 1 against how loud it has lately been.
    public private(set) var bands = SIMD3<Float>.zero
    private var low = LowPass()
    private var middleFloor = [LowPass(), LowPass()]
    private var middleCeiling = LowPass()
    private var highFloor = [LowPass(), LowPass()]
    private var loudest = softest

    /// Decibels. A voice softer than this doesn't fill its bar, so a quiet room stays still.
    private static let softest = SIMD3<Float>(-36, -42, -48)
    /// How far below the loudest a sound can fall before its bar rests.
    private static let range: Float = 24

    private struct LowPass: Equatable {
        private var value: Float = 0

        mutating func pass(_ sample: Float, share: Float) -> Float {
            value += (sample - value) * share
            return value
        }

        mutating func reject(_ sample: Float, share: Float) -> Float { sample - pass(sample, share: share) }
    }

    public mutating func ingest(_ samples: some Collection<Float>, sampleRate: Double) {
        guard !samples.isEmpty else { return }
        func share(after seconds: Double, of time: Double) -> Float { Float(1 - exp(-seconds / time)) }
        let perSample = 1 / sampleRate
        let (lowEnd, highStart) = (share(after: perSample, of: 1 / (2 * .pi * 400)), share(after: perSample, of: 1 / (2 * .pi * 1_800)))
        var power = SIMD3<Float>.zero
        for sample in samples {
            var (middle, high) = (sample, sample)
            for stage in 0..<2 {
                middle = middleFloor[stage].reject(middle, share: lowEnd)
                high = highFloor[stage].reject(high, share: highStart)
            }
            let parts = SIMD3(low.pass(sample, share: lowEnd), middleCeiling.pass(middle, share: highStart), high)
            power += parts * parts
        }
        let seconds = Double(samples.count) * perSample
        for band in 0..<3 {
            let decibels = 10 * log10f(power[band] / Float(samples.count) + 1e-12)
            loudest[band] = max(decibels, loudest[band] + (Self.softest[band] - loudest[band]) * share(after: seconds, of: 6))
            let target = max(0, 1 + (decibels - loudest[band]) / Self.range)
            bands[band] += (target - bands[band]) * share(after: seconds, of: target > bands[band] ? 0.015 : 0.09)
        }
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
