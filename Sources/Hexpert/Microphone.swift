import AVFoundation
import CoreAudio
import HexpertCore
import Synchronization
import os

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

    /// The input with `id`, or the system's default input when it's nil or gone.
    static func device(preferring id: String?) -> AudioDeviceID? {
        id.flatMap(device(withID:)) ?? defaultDevice()
    }

    /// The rate `device` records at, or nil when it's gone or has no audio Hexpert can read.
    static func sampleRate(of device: AudioDeviceID) -> Double? {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyStreamFormat, mScope: kAudioObjectPropertyScopeInput, mElement: kAudioObjectPropertyElementMain)
        var format = AudioStreamBasicDescription()
        var size = UInt32(MemoryLayout.size(ofValue: format))
        guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &format) == noErr,
            format.mFormatID == kAudioFormatLinearPCM, format.mFormatFlags & kAudioFormatFlagIsFloat != 0,
            format.mBitsPerChannel == 32, format.mSampleRate > 0
        else { return nil }
        return format.mSampleRate
    }

    /// Whether sound from the current output reaches a microphone, which it doesn't from headphones.
    static var outputIsAudible: Bool {
        guard let output = defaultDevice(kAudioHardwarePropertyDefaultOutputDevice) else { return false }
        let transport = number(output, kAudioDevicePropertyTransportType, scope: kAudioObjectPropertyScopeGlobal)
        if transport == kAudioDeviceTransportTypeBluetooth || transport == kAudioDeviceTransportTypeBluetoothLE { return false }
        let headphones: UInt32 = 0x6864_706E // 'hdpn'
        return number(output, kAudioDevicePropertyDataSource, scope: kAudioObjectPropertyScopeOutput) != headphones
    }

    private static func number(_ device: AudioDeviceID, _ selector: AudioObjectPropertySelector, scope: AudioObjectPropertyScope) -> UInt32? {
        var address = AudioObjectPropertyAddress(mSelector: selector, mScope: scope, mElement: kAudioObjectPropertyElementMain)
        var value: UInt32 = 0
        var size = UInt32(MemoryLayout<UInt32>.size)
        return AudioObjectGetPropertyData(device, &address, 0, nil, &size, &value) == noErr ? value : nil
    }

    private static func input(_ device: AudioDeviceID) -> AudioInput? {
        guard hasInput(device), !isHidden(device), let id = string(device, kAudioDevicePropertyDeviceUID),
            !id.hasPrefix(SystemAudioTap.uidPrefix), !id.hasPrefix("VPAUAggregateAudioDevice"), let name = string(device, kAudioObjectPropertyName)
        else { return nil }
        let temporaryPrefix = "CADefaultDeviceAggregate-"
        guard !id.hasPrefix(temporaryPrefix), !name.hasPrefix(temporaryPrefix) else { return nil }
        return AudioInput(id: id, name: name)
    }

    static func observeChanges(_ onChange: @escaping @Sendable () -> Void) -> AudioDeviceObserver {
        AudioDeviceObserver(kAudioHardwarePropertyDevices, onChange: onChange)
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

/// Watches one Core Audio property, such as the list of connected devices, until it's released.
/// Uses a function pointer because Core Audio never removes a Swift block: each call wraps it in a new one.
nonisolated final class AudioDeviceObserver {
    private static let handlers = Mutex<[Int: @Sendable () -> Void]>([:])
    private static let ids = Atomic(1)
    private static let listener: AudioObjectPropertyListenerProc = { _, _, _, client in
        handlers.withLock { $0[Int(bitPattern: client)] }?()
        return noErr
    }
    private let id = ids.wrappingAdd(1, ordering: .relaxed).oldValue
    private let object: AudioObjectID
    private var address: AudioObjectPropertyAddress

    /// Calls `onChange` on one of Core Audio's threads.
    init(
        _ selector: AudioObjectPropertySelector, of object: AudioObjectID = AudioObjectID(kAudioObjectSystemObject),
        onChange: @escaping @Sendable () -> Void
    ) {
        self.object = object
        address = AudioObjectPropertyAddress(
            mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
        Self.handlers.withLock { $0[id] = onChange }
        AudioObjectAddPropertyListener(object, &address, Self.listener, UnsafeMutableRawPointer(bitPattern: id))
    }

    deinit {
        AudioObjectRemovePropertyListener(object, &address, Self.listener, UnsafeMutableRawPointer(bitPattern: id))
        Self.handlers.withLock { $0[id] = nil }
    }
}

/// Records the microphone as 16 kHz mono samples, the format Hex's engine reads.
nonisolated final class Microphone {
    private var active: (input: InputStream?, deviceID: String?, recording: Recording)?
    private var isolation: SpeakerIsolation?
    private let onDeviceChange: (@Sendable () -> Void)?

    /// Calls `onDeviceChange`, on any thread, when the open microphone may need `restartIfNeeded()`.
    init(onDeviceChange: (@Sendable () -> Void)? = nil) {
        self.onDeviceChange = onDeviceChange
    }

    var isRunning: Bool {
        guard let active else { return false }
        return !active.recording.isStandby
    }

    /// Whether the open microphone is gone, changed its sample rate or is no longer the one to use.
    var needsRestart: Bool {
        guard let active else { return false }
        guard let input = active.input else { return true }
        return input.device != AudioInput.device(preferring: active.deviceID) || input.sampleRate != AudioInput.sampleRate(of: input.device)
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

    /// Keeps the microphone open with a 250 ms rolling pre-roll so dictation starts in 0 ms without clipping.
    func warmStandby(deviceID: String?) {
        if let active {
            if active.deviceID == deviceID { return }
            if !active.recording.isStandby { return }
            tearDown()
        }
        try? open(deviceID: deviceID, standby: true)
    }

    func stopStandby() {
        guard let active, active.recording.isStandby else { return }
        tearDown()
    }

    /// Starts recording from the input with `deviceID`, or the system's default input when it's nil or gone.
    func start(deviceID: String?) throws {
        if let active, active.recording.isStandby, active.deviceID == deviceID, !needsRestart {
            active.recording.setStandby(false)
            return
        }
        tearDown()
        try open(deviceID: deviceID, standby: false)
    }

    /// Reopens the microphone after an audio device changed, keeping what it already heard.
    func restartIfNeeded() throws {
        guard let active, needsRestart else { return }
        isolation = nil
        active.input?.close()
        self.active?.input = nil
        self.active?.input = try openInput(deviceID: active.deviceID, recording: active.recording)
    }

    /// Whether the recording leaves out what the Mac plays.
    var isIsolated: Bool { isolation != nil }

    func setIsolated(_ isolated: Bool) {
        guard isolated != isIsolated else { return }
        guard isolated, let active, let device = active.input?.device else { return isolation = nil }
        isolation = SpeakerIsolation(device: device, recording: active.recording)
    }

    /// Turns other apps down so they don't cover a voice, which needs an isolated recording.
    func setOthersQuiet(_ quiet: Bool) {
        isolation?.setOthersQuiet(quiet)
    }

    private func open(deviceID: String?, standby: Bool) throws {
        let recording = Recording(standby: standby)
        active = (try openInput(deviceID: deviceID, recording: recording), deviceID, recording)
    }

    private func openInput(deviceID: String?, recording: Recording) throws -> InputStream {
        guard let device = AudioInput.device(preferring: deviceID), let sampleRate = AudioInput.sampleRate(of: device) else {
            throw HexEngineError(message: "No microphone is available. Choose one in Speech.")
        }
        return try InputStream(device: device, sampleRate: sampleRate, recording: recording, onChange: onDeviceChange)
    }

    /// Stops recording and returns everything recorded since `start()`.
    func stop(keepWarm: Bool = false) -> [Float] {
        isolation = nil
        guard let active else { return [] }
        let captured = active.recording.samples.withLock {
            let out = $0
            $0 = []
            return out
        }
        if keepWarm, !needsRestart {
            active.recording.setStandby(true)
            active.recording.meter.withLock { $0 = .silent }
            return captured
        }
        tearDown()
        return captured
    }

    private func tearDown() {
        isolation = nil
        active?.input?.close()
        active = nil
    }
}

/// One open microphone, read straight from Core Audio. AVAudioEngine ties the microphone to the speakers, so after a
/// device changes it can keep running silently or at the speakers' sample rate.
nonisolated private final class InputStream {
    let device: AudioDeviceID
    let sampleRate: Double
    private var callback: AudioDeviceIOProcID?
    private var observers: [AudioDeviceObserver] = []

    init(device: AudioDeviceID, sampleRate: Double, recording: Recording, onChange: (@Sendable () -> Void)?) throws {
        self.device = device
        self.sampleRate = sampleRate
        guard let format = AVAudioFormat(standardFormatWithSampleRate: sampleRate, channels: 1) else {
            throw HexEngineError(message: "Hexpert can't read this microphone's audio.")
        }
        var status = AudioDeviceCreateIOProcIDWithBlock(&callback, device, recording.queue) { _, input, _, _, _ in
            recording.receive(input.pointee.mBuffers, format: format)
        }
        if status == noErr { status = AudioDeviceStart(device, callback) }
        guard status == noErr else {
            close()
            throw HexEngineError(message: "Couldn't open the microphone (\(status)).")
        }
        if let onChange {
            observers = [
                AudioDeviceObserver(kAudioHardwarePropertyDefaultInputDevice, onChange: onChange),
                AudioDeviceObserver(kAudioHardwarePropertyDevices, onChange: onChange),
                AudioDeviceObserver(kAudioDevicePropertyNominalSampleRate, of: device, onChange: onChange),
            ]
        }
    }

    func close() {
        observers = []
        guard let callback else { return }
        AudioDeviceStop(device, callback)
        AudioDeviceDestroyIOProcID(device, callback)
        self.callback = nil
    }

    deinit { close() }
}

/// Records through Apple's voice processing, which takes what the Mac plays out of the microphone and can turn other apps
/// down. Until it delivers, and when it can't start, the plain microphone keeps recording.
nonisolated private final class SpeakerIsolation: Sendable {
    private let input = Mutex<IsolatedInput?>(nil)
    private let quiet = Mutex(false)
    private let recording: Recording
    // Starting takes over 100 ms, too long for the main thread.
    private let queue = DispatchQueue(label: "dev.donnes.hexpert.isolation", qos: .userInitiated)

    init(device: AudioDeviceID, recording: Recording) {
        self.recording = recording
        queue.async { [weak self] in
            do {
                let started = try IsolatedInput(device: device, recording: recording)
                guard let self else {
                    started.close()
                    return recording.endIsolation()
                }
                started.setOthersQuiet(quiet.withLock { $0 })
                input.withLock { $0 = started }
            } catch {
                Logger(subsystem: "dev.donnes.hexpert", category: "microphone")
                    .error("Couldn't isolate the voice: \(error.localizedDescription, privacy: .public)")
            }
        }
    }

    func setOthersQuiet(_ value: Bool) {
        let changed = quiet.withLock { current in
            defer { current = value }
            return current != value
        }
        guard changed else { return }
        queue.async { [weak self] in self?.input.withLock { $0?.setOthersQuiet(value) } }
    }

    deinit {
        let started = input.withLock { $0 }
        queue.async { [recording] in
            started?.close()
            recording.endIsolation()
        }
    }
}

nonisolated private final class IsolatedInput: @unchecked Sendable {
    private static let maxFrames = 8192
    private let recording: Recording
    private let unit: AudioUnit
    private let format: AVAudioFormat
    private let buffer = UnsafeMutablePointer<Float>.allocate(capacity: maxFrames)
    private let isOpen = Mutex(true)

    init(device: AudioDeviceID, recording: Recording) throws {
        var description = AudioComponentDescription(
            componentType: kAudioUnitType_Output, componentSubType: kAudioUnitSubType_VoiceProcessingIO,
            componentManufacturer: kAudioUnitManufacturer_Apple, componentFlags: 0, componentFlagsMask: 0)
        var instance: AudioUnit?
        guard let component = AudioComponentFindNext(nil, &description), AudioComponentInstanceNew(component, &instance) == noErr,
            let unit = instance
        else { throw HexEngineError(message: "Voice processing is unavailable.") }
        func set<Value>(_ property: AudioUnitPropertyID, _ scope: AudioUnitScope, _ bus: AudioUnitElement, _ value: Value) throws {
            let status = withUnsafePointer(to: value) {
                AudioUnitSetProperty(unit, property, scope, bus, $0, UInt32(MemoryLayout<Value>.size))
            }
            guard status == noErr else { throw HexEngineError(message: "Voice processing refused a setting (\(property), \(status)).") }
        }
        do {
            try set(kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, UInt32(1))
            if device != AudioInput.defaultDevice() {
                try set(kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 1, device)
            }
            var native = AudioStreamBasicDescription()
            var size = UInt32(MemoryLayout.size(ofValue: native))
            guard AudioUnitGetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, &native, &size) == noErr,
                native.mFormatFlags & kAudioFormatFlagIsFloat != 0, native.mBitsPerChannel == 32, native.mChannelsPerFrame == 1,
                let format = AVAudioFormat(standardFormatWithSampleRate: native.mSampleRate, channels: 1)
            else { throw HexEngineError(message: "Voice processing uses an unsupported format.") }
            self.format = format
        } catch {
            AudioComponentInstanceDispose(unit)
            throw error
        }
        self.unit = unit
        self.recording = recording
        do {
            let context = Unmanaged.passUnretained(self).toOpaque()
            try set(kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0, AURenderCallbackStruct(
                inputProc: { context, flags, time, _, frames, _ in
                    Unmanaged<IsolatedInput>.fromOpaque(context).takeUnretainedValue().render(flags, time, frames)
                }, inputProcRefCon: context))
            // It only runs with something to play, so it plays silence.
            try set(kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, AURenderCallbackStruct(
                inputProc: { _, flags, _, _, _, output in
                    flags.pointee.insert(.unitRenderAction_OutputIsSilence)
                    if let output {
                        for buffer in UnsafeMutableAudioBufferListPointer(output) { memset(buffer.mData, 0, Int(buffer.mDataByteSize)) }
                    }
                    return noErr
                }, inputProcRefCon: nil))
            setOthersQuiet(false)
            var status = AudioUnitInitialize(unit)
            if status == noErr { status = AudioOutputUnitStart(unit) }
            guard status == noErr else { throw HexEngineError(message: "Voice processing didn't start (\(status)).") }
        } catch {
            close()
            throw error
        }
    }

    func setOthersQuiet(_ quiet: Bool) {
        var ducking = AUVoiceIOOtherAudioDuckingConfiguration(mEnableAdvancedDucking: false, mDuckingLevel: quiet ? .max : .min)
        AudioUnitSetProperty(
            unit, kAUVoiceIOProperty_OtherAudioDuckingConfiguration, kAudioUnitScope_Global, 0, &ducking,
            UInt32(MemoryLayout.size(ofValue: ducking)))
    }

    func close() {
        let wasOpen = isOpen.withLock { open in
            defer { open = false }
            return open
        }
        guard wasOpen else { return }
        AudioOutputUnitStop(unit)
        AudioUnitUninitialize(unit)
        AudioComponentInstanceDispose(unit)
    }

    private func render(_ flags: UnsafeMutablePointer<AudioUnitRenderActionFlags>, _ time: UnsafePointer<AudioTimeStamp>, _ frames: UInt32) -> OSStatus {
        guard Int(frames) <= Self.maxFrames else { return kAudioUnitErr_TooManyFramesToProcess }
        var list = AudioBufferList(
            mNumberBuffers: 1, mBuffers: AudioBuffer(mNumberChannels: 1, mDataByteSize: frames * 4, mData: buffer))
        let status = AudioUnitRender(unit, flags, time, 1, frames, &list)
        if status == noErr {
            recording.receiveIsolated(Array(UnsafeBufferPointer(start: buffer, count: Int(frames))), format: format)
        }
        return status
    }

    deinit {
        close()
        buffer.deallocate()
    }
}

/// Converts the audio a microphone delivers and keeps the samples, even when the microphone changes.
nonisolated private final class Recording: @unchecked Sendable {
    private static let preRollSamples = WAV.sampleRate / 4 // 250 ms warm ring buffer
    let samples = Mutex<[Float]>([])
    let meter = Mutex<AudioMeter>(.silent)
    let issue = Mutex<String?>(nil)
    private let standby: Mutex<Bool>
    let queue = DispatchQueue(label: "dev.donnes.hexpert.microphone", qos: .userInteractive)
    // Core Audio delivers a few milliseconds at a time on `queue`, the only place that uses these.
    private var pending: [Float] = []
    private var isIsolated = false
    private var source: (format: AVAudioFormat, resampler: AudioResampler)?

    var isStandby: Bool { standby.withLock { $0 } }

    func setStandby(_ value: Bool) {
        standby.withLock { $0 = value }
    }

    init(standby: Bool) {
        self.standby = Mutex(standby)
    }

    func receive(_ audio: AudioBuffer, format: AVAudioFormat) {
        guard !isIsolated, let input = audio.mData?.assumingMemoryBound(to: Float.self), audio.mNumberChannels > 0 else { return }
        let channels = Int(audio.mNumberChannels)
        add(stride(from: 0, to: Int(audio.mDataByteSize) / MemoryLayout<Float>.size, by: channels).map {
            channels == 1 ? input[$0] : (input[$0] + input[$0 + 1]) / 2
        }, format: format)
    }

    /// Takes over from the plain microphone with the first audio it brings.
    func receiveIsolated(_ audio: [Float], format: AVAudioFormat) {
        queue.async {
            self.isIsolated = true
            self.add(audio, format: format)
        }
    }

    func endIsolation() {
        queue.async { self.isIsolated = false }
    }

    private func add(_ audio: [Float], format: AVAudioFormat) {
        do {
            if source?.format != format {
                // The other microphone's last words are still waiting.
                try convertPending()
                source = (format, try AudioResampler(from: format))
            }
            let start = pending.count
            pending += audio
            if !isStandby { meter.withLock { $0.ingest(pending[start...], sampleRate: format.sampleRate) } }
            if pending.count >= Int(format.sampleRate / 10) { try convertPending() }
        } catch {
            issue.withLock { $0 = error.localizedDescription }
        }
    }

    private func convertPending() throws {
        guard let source, !pending.isEmpty else { return }
        guard let buffer = AVAudioPCMBuffer(pcmFormat: source.format, frameCapacity: AVAudioFrameCount(pending.count)),
            let target = buffer.floatChannelData?[0]
        else { throw HexEngineError(message: "Couldn't allocate an audio buffer.") }
        target.update(from: pending, count: pending.count)
        buffer.frameLength = AVAudioFrameCount(pending.count)
        pending.removeAll(keepingCapacity: true)
        keep(try source.resampler.convert(buffer))
    }

    private func keep(_ converted: [Float]) {
        if isStandby {
            samples.withLock { buf in
                buf.append(contentsOf: converted)
                if buf.count > Self.preRollSamples {
                    buf.removeFirst(buf.count - Self.preRollSamples)
                }
            }
            return
        }
        samples.withLock { $0.append(contentsOf: converted) }
    }
}
