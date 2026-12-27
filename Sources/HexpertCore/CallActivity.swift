import CoreAudio
import Foundation
import IOKit.pwr_mgt

/// When to take what the Mac plays out of the recording: from the moment something plays until it has been quiet for a
/// while, and never during a call, whose own echo cancellation it would upset.
public struct SpeakerIsolationPolicy: Sendable {
    private static let linger: Duration = .seconds(10)
    private var lastPlaying: ContinuousClock.Instant?

    public init() {}

    public mutating func shouldIsolate(playing: Bool, inCall: Bool, at now: ContinuousClock.Instant = .now) -> Bool {
        if inCall { lastPlaying = nil }
        else if playing { lastPlaying = now }
        return lastPlaying.map { now - $0 < Self.linger } ?? false
    }
}

/// Whether another app is in a call, so the microphone also hears people talking to each other.
public enum CallActivity {
    struct AudioApp: Equatable {
        let pid: pid_t
        let listens: Bool
        let plays: Bool
    }

    public static func isActive() -> Bool {
        inCall(apps: audioApps(), awake: wakeReasons(), own: getpid())
    }

    /// Whether another app plays sound that this Mac's microphone would hear too.
    public static func othersArePlaying() -> Bool {
        !playingProcesses().isEmpty
    }

    /// The processes of other apps that play sound now.
    public static func playingProcesses() -> [pid_t] {
        audioApps().filter { $0.pid != getpid() && $0.plays }.map(\.pid)
    }

    /// A call listens and plays at once, while recorders and dictation tools only listen. Browsers stop using the
    /// microphone while muted, but keep the Mac awake for the connection.
    static func inCall(apps: [AudioApp], awake: [String], own: pid_t) -> Bool {
        apps.contains { $0.pid != own && $0.listens && $0.plays } || awake.contains { $0.contains("PeerConnection") }
    }

    private static func audioApps() -> [AudioApp] {
        var address = address(kAudioHardwarePropertyProcessObjectList)
        let system = AudioObjectID(kAudioObjectSystemObject)
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(system, &address, 0, nil, &size) == noErr else { return [] }
        var objects = [AudioObjectID](repeating: 0, count: Int(size) / MemoryLayout<AudioObjectID>.stride)
        guard AudioObjectGetPropertyData(system, &address, 0, nil, &size, &objects) == noErr else { return [] }
        return objects.compactMap { object in
            guard let pid: pid_t = value(kAudioProcessPropertyPID, of: object, default: 0) else { return nil }
            return AudioApp(
                pid: pid,
                listens: value(kAudioProcessPropertyIsRunningInput, of: object, default: UInt32(0)) == 1,
                plays: value(kAudioProcessPropertyIsRunningOutput, of: object, default: UInt32(0)) == 1)
        }
    }

    private static func value<Value: BitwiseCopyable>(
        _ selector: AudioObjectPropertySelector, of object: AudioObjectID, default initial: Value
    ) -> Value? {
        var address = address(selector)
        var value = initial
        var size = UInt32(MemoryLayout<Value>.size)
        return AudioObjectGetPropertyData(object, &address, 0, nil, &size, &value) == noErr ? value : nil
    }

    private static func address(_ selector: AudioObjectPropertySelector) -> AudioObjectPropertyAddress {
        AudioObjectPropertyAddress(
            mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    }

    private static func wakeReasons() -> [String] {
        var assertions: Unmanaged<CFDictionary>?
        guard IOPMCopyAssertionsByProcess(&assertions) == kIOReturnSuccess,
            let byProcess = assertions?.takeRetainedValue() as? [NSNumber: [[String: Any]]]
        else { return [] }
        return byProcess.values.joined().compactMap { $0[kIOPMAssertionNameKey] as? String }
    }
}
