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
    private var active: (engine: AVAudioEngine, deviceID: String?, recording: Recording)?

    var isRunning: Bool {
        guard let active else { return false }
        return !active.recording.isStandby
    }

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

    /// Keeps the audio engine open with a 250 ms rolling pre-roll so dictation starts in 0 ms without clipping.
    func warmStandby(deviceID: String?) {
        if let active {
            if active.deviceID == deviceID { return }
            if !active.recording.isStandby { return }
            tearDown()
        }
        try? startEngine(deviceID: deviceID, standby: true)
    }

    func stopStandby() {
        guard let active, active.recording.isStandby else { return }
        tearDown()
    }

    /// Starts recording from the input with `deviceID`, or the system's default input when it's nil or gone.
    func start(deviceID: String?) throws {
        if let active, active.recording.isStandby, active.deviceID == deviceID, active.engine.isRunning {
            active.recording.setStandby(false)
            return
        }
        tearDown()
        try startEngine(deviceID: deviceID, standby: false)
    }

    private func startEngine(deviceID: String?, standby: Bool) throws {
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
        let recording = try Recording(from: format, standby: standby)
        input.installTap(onBus: 0, bufferSize: 1024, format: nil, block: recording.tap)
        engine.prepare()
        do {
            try engine.start()
        } catch {
            input.removeTap(onBus: 0)
            throw error
        }
        active = (engine, deviceID, recording)
    }

    /// Stops recording and returns everything recorded since `start()`.
    func stop(keepWarm: Bool = false) -> [Float] {
        guard let active else { return [] }
        let captured = active.recording.samples.withLock {
            let out = $0
            $0 = []
            return out
        }
        if keepWarm, active.engine.isRunning {
            active.recording.setStandby(true)
            active.recording.meter.withLock { $0 = .silent }
            return captured
        }
        tearDown()
        return captured
    }

    private func tearDown() {
        guard let active else { return }
        active.engine.inputNode.removeTap(onBus: 0)
        active.engine.stop()
        self.active = nil
    }
}

/// Converts each buffer the input tap delivers on its audio thread and keeps the samples.
nonisolated private final class Recording: @unchecked Sendable {
    private static let preRollSamples = WAV.sampleRate / 4 // 250 ms warm ring buffer
    let samples = Mutex<[Float]>([])
    let meter = Mutex<AudioMeter>(.silent)
    let issue = Mutex<String?>(nil)
    private let standby: Mutex<Bool>
    // Only the tap's audio thread uses the converter.
    private let resampler: AudioResampler

    var isStandby: Bool { standby.withLock { $0 } }

    func setStandby(_ value: Bool) {
        standby.withLock { $0 = value }
    }

    init(from format: AVAudioFormat, standby: Bool = false) throws {
        resampler = try AudioResampler(from: format)
        self.standby = Mutex(standby)
    }

    var tap: AVAudioNodeTapBlock {
        { [self] buffer, _ in
            do {
                let converted = try resampler.convert(buffer)
                if standby.withLock({ $0 }) {
                    samples.withLock { buf in
                        buf.append(contentsOf: converted)
                        if buf.count > Self.preRollSamples {
                            buf.removeFirst(buf.count - Self.preRollSamples)
                        }
                    }
                    return
                }
                samples.withLock { $0.append(contentsOf: converted) }
                meter.withLock { $0.ingest(converted) }
            } catch {
                issue.withLock { $0 = error.localizedDescription }
            }
        }
    }
}
