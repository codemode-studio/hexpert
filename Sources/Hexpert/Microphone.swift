import AVFoundation
import CoreAudio
import HexpertCore
import Synchronization

nonisolated struct AudioInput: Identifiable, Hashable {
    /// Core Audio's unique id, which stays the same across restarts.
    let id: String
    let name: String

    static func all() -> [AudioInput] {
        devices().compactMap(input)
    }

    static func device(withID id: String) -> AudioDeviceID? {
        devices().first { input($0)?.id == id }
    }

    private static func input(_ device: AudioDeviceID) -> AudioInput? {
        guard hasInput(device), !isHidden(device), let id = string(device, kAudioDevicePropertyDeviceUID),
            !id.hasPrefix(SystemAudioTap.uidPrefix), let name = string(device, kAudioObjectPropertyName)
        else { return nil }
        let temporaryPrefix = "CADefaultDeviceAggregate-"
        guard !id.hasPrefix(temporaryPrefix), !name.hasPrefix(temporaryPrefix) else { return nil }
        return AudioInput(id: id, name: name)
    }

    static func observeChanges(_ onChange: @escaping @Sendable () -> Void) -> AudioDeviceObserver {
        AudioDeviceObserver(onChange: onChange)
    }

    static func defaultDevice(_ selector: AudioObjectPropertySelector = kAudioHardwarePropertyDefaultInputDevice) -> AudioDeviceID? {
        var address = AudioObjectPropertyAddress(
            mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
        var device = AudioDeviceID(0)
        var size = UInt32(MemoryLayout<AudioDeviceID>.size)
        let status = AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &size, &device)
        return status == noErr && device != 0 ? device : nil
    }

    private static func devices() -> [AudioDeviceID] {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &size) == noErr else { return [] }
        var devices = [AudioDeviceID](repeating: 0, count: Int(size) / MemoryLayout<AudioDeviceID>.size)
        guard AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &size, &devices) == noErr else { return [] }
        return devices
    }

    private static func isHidden(_ device: AudioDeviceID) -> Bool {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyIsHidden, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
        guard AudioObjectHasProperty(device, &address) else { return false }
        var hidden: UInt32 = 0
        var size = UInt32(MemoryLayout<UInt32>.size)
        return AudioObjectGetPropertyData(device, &address, 0, nil, &size, &hidden) == noErr && hidden != 0
    }

    private static func hasInput(_ device: AudioDeviceID) -> Bool {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyStreams, mScope: kAudioObjectPropertyScopeInput, mElement: kAudioObjectPropertyElementMain)
        var size: UInt32 = 0
        return AudioObjectGetPropertyDataSize(device, &address, 0, nil, &size) == noErr && size > 0
    }

    private static func string(_ device: AudioDeviceID, _ selector: AudioObjectPropertySelector) -> String? {
        var address = AudioObjectPropertyAddress(mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
        var value: Unmanaged<CFString>?
        var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
        guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &value) == noErr else { return nil }
        return value?.takeRetainedValue() as String?
    }
}

/// Watches Core Audio for microphones being connected or disconnected while Settings is open.
nonisolated final class AudioDeviceObserver {
    private let listener: AudioObjectPropertyListenerBlock
    private var address = AudioObjectPropertyAddress(
        mSelector: kAudioHardwarePropertyDevices, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)

    init(onChange: @escaping @Sendable () -> Void) {
        let block: AudioObjectPropertyListenerBlock = { _, _ in onChange() }
        listener = block
        AudioObjectAddPropertyListenerBlock(AudioObjectID(kAudioObjectSystemObject), &address, DispatchQueue.main, block)
    }

    deinit {
        AudioObjectRemovePropertyListenerBlock(AudioObjectID(kAudioObjectSystemObject), &address, DispatchQueue.main, listener)
    }
}

/// Records the microphone as 16 kHz mono samples, the format Hex's engine reads.
nonisolated final class Microphone {
    private var active: (engine: AVAudioEngine, recording: Recording)?

    var isRunning: Bool { active != nil }

    var samples: [Float] { active?.recording.samples.withLock { $0 } ?? [] }

    var meter: AudioMeter { active?.recording.meter.withLock { $0 } ?? .silent }

    func drain() throws -> [Float] {
        guard let recording = active?.recording else { return [] }
        if let message = recording.issue.withLock({ $0 }) { throw HexEngineError(message: message) }
        return recording.samples.withLock {
            let samples = $0
            $0 = []
            return samples
        }
    }

    /// Starts recording from the input with `deviceID`, or the system's default input when it's nil or gone.
    func start(deviceID: String?) throws {
        let engine = AVAudioEngine()
        let input = engine.inputNode
        if var device = deviceID.flatMap(AudioInput.device(withID:)), device != AudioInput.defaultDevice(), let unit = input.audioUnit {
            let status = AudioUnitSetProperty(
                unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0,
                &device, UInt32(MemoryLayout<AudioDeviceID>.size))
            guard status == noErr else { throw HexEngineError(message: "Couldn't select the microphone (\(status)).") }
        }
        let format = input.inputFormat(forBus: 0)
        guard format.sampleRate > 0, format.channelCount > 0 else {
            throw HexEngineError(message: "No microphone is available. Choose one in Speech.")
        }
        let recording = try Recording(from: format)
        input.installTap(onBus: 0, bufferSize: 1024, format: nil, block: recording.tap)
        engine.prepare()
        do {
            try engine.start()
        } catch {
            input.removeTap(onBus: 0)
            throw error
        }
        active = (engine, recording)
    }

    /// Stops recording and returns everything recorded since `start()`.
    func stop() -> [Float] {
        guard let active else { return [] }
        active.engine.inputNode.removeTap(onBus: 0)
        active.engine.stop()
        self.active = nil
        return active.recording.samples.withLock { $0 }
    }
}

/// Converts each buffer the input tap delivers on its audio thread and keeps the samples.
nonisolated private final class Recording: @unchecked Sendable {
    let samples = Mutex<[Float]>([])
    let meter = Mutex<AudioMeter>(.silent)
    let issue = Mutex<String?>(nil)
    // Only the tap's audio thread uses the converter.
    private let resampler: AudioResampler

    init(from format: AVAudioFormat) throws {
        resampler = try AudioResampler(from: format)
    }

    var tap: AVAudioNodeTapBlock {
        { [self] buffer, _ in
            do {
                let converted = try resampler.convert(buffer)
                samples.withLock { $0.append(contentsOf: converted) }
                meter.withLock { $0.ingest(converted) }
            } catch {
                issue.withLock { $0 = error.localizedDescription }
            }
        }
    }
}
