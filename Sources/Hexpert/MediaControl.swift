import AppKit
import AudioToolbox
import HexpertCore

/// Skips, pauses and changes the volume directly, without the assistant.
enum MediaControl {
    enum Failure: LocalizedError {
        case nothingPlaying, fixedVolume

        var errorDescription: String? {
            switch self {
            case .nothingPlaying: "Nothing is playing."
            case .fixedVolume: "Your Mac can’t change the volume of these speakers."
            }
        }
    }

    /// What was done, or `nil` when the assistant should do it.
    static func run(_ request: MediaRequest) throws -> String? {
        switch request.command {
        case .changeVolume(let points): return try setVolume(unmutes: points > 0) { $0 + Float(points) / 100 }
        case .setVolume(let percent): return try setVolume(unmutes: percent > 0) { _ in Float(percent) / 100 }
        case .mute: return try setMuted(true)
        case .unmute: return try setMuted(false)
        case .next: return send(.next, for: request) ? "Skipped." : nil
        case .previous: return send(.previous, for: request) ? "Went back." : nil
        case .play: return send(.play, for: request) ? "Playing." : nil
        case .pause:
            if request.appID == nil, !CallActivity.othersArePlaying() { throw Failure.nothingPlaying }
            return send(.pause, for: request) ? "Paused." : nil
        }
    }

    private enum RemoteCommand: UInt32 {
        case play = 0, pause = 1, next = 4, previous = 5
    }

    private typealias SendCommand = @convention(c) (UInt32, CFDictionary?) -> Bool

    /// macOS has no public way to send these. The keyboard's play key only toggles, so "pause" could start music.
    private static let sendCommand: SendCommand? = {
        guard let framework = dlopen("/System/Library/PrivateFrameworks/MediaRemote.framework/MediaRemote", RTLD_LAZY),
            let symbol = dlsym(framework, "MRMediaRemoteSendCommand")
        else { return nil }
        return unsafeBitCast(symbol, to: SendCommand.self)
    }()

    /// Commands reach whichever app played last, so a named app that isn't the one playing is left to the assistant.
    private static func send(_ command: RemoteCommand, for request: MediaRequest) -> Bool {
        if let id = request.appID {
            guard !NSRunningApplication.runningApplications(withBundleIdentifier: id).isEmpty else { return false }
            let playing = CallActivity.playingProcesses().compactMap { NSRunningApplication(processIdentifier: $0)?.bundleIdentifier }
            guard playing.isEmpty || playing.contains(where: { $0 == id || $0.hasPrefix(id + ".") }) else { return false }
        }
        return sendCommand?(command.rawValue, nil) ?? false
    }

    private static func setVolume(unmutes: Bool, _ change: (Float) -> Float) throws -> String {
        guard let output = AudioInput.defaultDevice(kAudioHardwarePropertyDefaultOutputDevice) else { throw Failure.fixedVolume }
        var address = outputAddress(kAudioHardwareServiceDeviceProperty_VirtualMainVolume)
        var volume: Float32 = 0
        var size = UInt32(MemoryLayout<Float32>.size)
        guard AudioObjectGetPropertyData(output, &address, 0, nil, &size, &volume) == noErr else { throw Failure.fixedVolume }
        volume = min(max(change(volume), 0), 1)
        guard AudioObjectSetPropertyData(output, &address, 0, nil, size, &volume) == noErr else { throw Failure.fixedVolume }
        if unmutes { _ = try? setMuted(false) }
        return "Volume \(Int((volume * 100).rounded()))%."
    }

    private static func setMuted(_ muted: Bool) throws -> String {
        guard let output = AudioInput.defaultDevice(kAudioHardwarePropertyDefaultOutputDevice) else { throw Failure.fixedVolume }
        var address = outputAddress(kAudioDevicePropertyMute)
        var value: UInt32 = muted ? 1 : 0
        guard AudioObjectSetPropertyData(output, &address, 0, nil, UInt32(MemoryLayout<UInt32>.size), &value) == noErr
        else { throw Failure.fixedVolume }
        return muted ? "Muted." : "Sound on."
    }

    private static func outputAddress(_ selector: AudioObjectPropertySelector) -> AudioObjectPropertyAddress {
        AudioObjectPropertyAddress(mSelector: selector, mScope: kAudioObjectPropertyScopeOutput, mElement: kAudioObjectPropertyElementMain)
    }
}
