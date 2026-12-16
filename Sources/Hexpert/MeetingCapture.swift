import CoreAudio
import Foundation
import HexpertCore

/// Owns both devices. Stopping closes the taps immediately, even if transcription is still draining.
actor MeetingCapture {
    private let mic = Microphone()
    private let output = SystemAudioTap()
    private var inputID: String?
    private var inputDevice: AudioDeviceID?
    private var outputDevice: AudioDeviceID?
    private var origin = DispatchTime.now()
    private var receivedMicrophoneFrames = false
    private var continuation: MeetingRecorder.Input.Continuation?
    private var worker: Task<Void, Never>?

    func start(microphone: String?) throws -> MeetingRecorder.Input {
        inputID = microphone
        inputDevice = selectedInput
        outputDevice = AudioInput.defaultDevice(kAudioHardwarePropertyDefaultOutputDevice)
        try output.start()
        do {
            try mic.start(deviceID: microphone)
        } catch {
            output.stop()
            throw error
        }
        origin = .now()
        receivedMicrophoneFrames = false
        let (audio, continuation) = MeetingRecorder.Input.makeStream(bufferingPolicy: .bufferingOldest(128))
        self.continuation = continuation
        worker = Task { await pump() }
        return audio
    }

    func stop(error: String? = nil) {
        guard let continuation else { return }
        worker?.cancel()
        worker = nil
        let voice = mic.stop()
        output.stop()
        do {
            try submit(.system, output.drain())
            try submit(.microphone, voice)
            if let error {
                continuation.finish(throwing: HexEngineError(message: error))
            } else if !receivedMicrophoneFrames && elapsed >= WAV.sampleRate {
                continuation.finish(throwing: HexEngineError(message: "No microphone audio arrived. Check the input in Settings › Speech."))
            } else {
                continuation.finish()
            }
        } catch {
            continuation.finish(throwing: error)
        }
        self.continuation = nil
    }

    private var selectedInput: AudioDeviceID? {
        inputID.flatMap(AudioInput.device(withID:)) ?? AudioInput.defaultDevice()
    }

    private var elapsed: Int {
        let nanos = DispatchTime.now().uptimeNanoseconds - origin.uptimeNanoseconds
        return Int(Double(nanos) * Double(WAV.sampleRate) / 1_000_000_000)
    }

    private func submit(_ source: TranscriptLine.Source, _ samples: [Float]) throws {
        guard let continuation else { return }
        if source == .microphone, !samples.isEmpty { receivedMicrophoneFrames = true }
        let end = elapsed
        let packet = MeetingAudio(
            source: source, startSample: max(0, end - samples.count),
            samples: samples.count > end ? Array(samples.suffix(end)) : samples)
        if case .dropped = continuation.yield(packet) {
            throw HexEngineError(message: "The disk couldn't keep up with recording.")
        }
    }

    private func pump() async {
        var nextCheck = WAV.sampleRate
        var lastMic = 0
        var micRestarts = 0
        var lastOutput = 0
        var outputRestarts = 0
        do {
            while !Task.isCancelled {
                try await Task.sleep(for: .milliseconds(60))
                try Task.checkCancellation()
                let now = elapsed
                let sound = try output.drain()
                if !sound.isEmpty {
                    lastOutput = now
                    outputRestarts = 0
                    try submit(.system, sound)
                } else if now - lastOutput > WAV.sampleRate / 3 {
                    try submit(.system, [])
                }
                let voice = try mic.drain()
                if !voice.isEmpty {
                    lastMic = now
                    micRestarts = 0
                    try submit(.microphone, voice)
                }
                guard now >= nextCheck else { continue }
                nextCheck = now + WAV.sampleRate
                let input = selectedInput
                if input != inputDevice || now - lastMic > 3 * WAV.sampleRate {
                    guard micRestarts < 2 else { throw HexEngineError(message: "The microphone stopped delivering audio.") }
                    try submit(.microphone, mic.stop())
                    try mic.start(deviceID: inputID)
                    inputDevice = input
                    lastMic = now
                    micRestarts += 1
                }
                let device = AudioInput.defaultDevice(kAudioHardwarePropertyDefaultOutputDevice)
                if device != outputDevice || (now - lastOutput > 3 * WAV.sampleRate && Self.playing(device)) {
                    guard outputRestarts < 2 else {
                        throw HexEngineError(message: "No system audio arrived. Check Screen & System Audio Recording in System Settings.")
                    }
                    output.stop()
                    try submit(.system, output.drain())
                    try output.start()
                    outputDevice = device
                    lastOutput = now
                    outputRestarts += 1
                }
            }
        } catch is CancellationError {
            return
        } catch {
            stop(error: error.localizedDescription)
        }
    }

    private static func playing(_ device: AudioDeviceID?) -> Bool {
        guard let device else { return false }
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyDeviceIsRunningSomewhere, mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain)
        var running: UInt32 = 0
        var size = UInt32(MemoryLayout.size(ofValue: running))
        return AudioObjectGetPropertyData(device, &address, 0, nil, &size, &running) == noErr && running != 0
    }
}
