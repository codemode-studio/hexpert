import AVFoundation
import CoreAudio
import HexpertCore

/// A private, unmuted mix of the Mac's output, excluding Hexpert itself.
nonisolated final class SystemAudioTap {
    static let uidPrefix = "dev.donnes.hexpert.meeting."
    private var tap = AudioObjectID(kAudioObjectUnknown)
    private var device = AudioDeviceID(kAudioObjectUnknown)
    private var callback: AudioDeviceIOProcID?
    private var buffer: OutputBuffer?

    func start() throws {
        let description = CATapDescription(monoGlobalTapButExcludeProcesses: Self.ownProcesses())
        description.name = "Hexpert Meeting"
        description.isPrivate = true
        description.muteBehavior = .unmuted
        do {
            try check(AudioHardwareCreateProcessTap(description, &tap))
            var format = AudioStreamBasicDescription()
            var size = UInt32(MemoryLayout.size(ofValue: format))
            var address = AudioObjectPropertyAddress(
                mSelector: kAudioTapPropertyFormat, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
            try check(AudioObjectGetPropertyData(tap, &address, 0, nil, &size, &format))
            guard format.mFormatID == kAudioFormatLinearPCM, format.mFormatFlags & kAudioFormatFlagIsFloat != 0,
                format.mBitsPerChannel == 32, format.mChannelsPerFrame == 1, (8_000...384_000).contains(format.mSampleRate)
            else { throw HexEngineError(message: "Unsupported output format. Choose a different sound output.") }

            let aggregate: [String: Any] = [
                kAudioAggregateDeviceNameKey: "Hexpert Meeting",
                kAudioAggregateDeviceUIDKey: Self.uidPrefix + UUID().uuidString,
                kAudioAggregateDeviceIsPrivateKey: true,
                kAudioAggregateDeviceTapAutoStartKey: true,
                kAudioAggregateDeviceTapListKey: [[
                    kAudioSubTapUIDKey: description.uuid.uuidString,
                    kAudioSubTapDriftCompensationKey: true,
                ]],
            ]
            try check(AudioHardwareCreateAggregateDevice(aggregate as CFDictionary, &device))
            let buffer = try OutputBuffer(sampleRate: format.mSampleRate)
            self.buffer = buffer
            try check(AudioDeviceCreateIOProcIDWithBlock(&callback, device, nil) { _, input, _, _, _ in
                buffer.push(input.pointee.mBuffers)
            })
            try check(AudioDeviceStart(device, callback))
        } catch {
            stop()
            throw error
        }
    }

    func drain() throws -> [Float] { try buffer?.drain() ?? [] }

    func stop() {
        if let callback {
            AudioDeviceStop(device, callback)
            AudioDeviceDestroyIOProcID(device, callback)
            self.callback = nil
        }
        if device != kAudioObjectUnknown {
            AudioHardwareDestroyAggregateDevice(device)
            device = kAudioObjectUnknown
        }
        if tap != kAudioObjectUnknown {
            AudioHardwareDestroyProcessTap(tap)
            tap = kAudioObjectUnknown
        }
    }

    deinit { stop() }

    private func check(_ result: OSStatus) throws {
        guard result == noErr else {
            throw HexEngineError(message: "Couldn't capture system audio (\(result)). Check Screen & System Audio Recording in System Settings.")
        }
    }

    private static func ownProcesses() -> [AudioObjectID] {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyTranslatePIDToProcessObject, mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain)
        var pid = getpid()
        var process = AudioObjectID(kAudioObjectUnknown)
        var size = UInt32(MemoryLayout.size(ofValue: process))
        let result = AudioObjectGetPropertyData(
            AudioObjectID(kAudioObjectSystemObject), &address, UInt32(MemoryLayout.size(ofValue: pid)), &pid, &size, &process)
        return result == noErr && process != kAudioObjectUnknown ? [process] : []
    }
}
