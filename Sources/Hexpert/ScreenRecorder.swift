import AppKit
import HexpertCore
import ScreenCaptureKit

/// Records one display. Only apps known to be safe are in the picture, so a protected app never appears, even as it opens.
final class ScreenRecorder {
    let area: CGRect
    /// The app left out while it asks for a password.
    private(set) var hidden: pid_t?
    private let display: SCDisplay
    private let stream: SCStream
    private let events: RecordingEvents
    private var included: Set<pid_t>
    private var refreshed = ContinuousClock.now
    private var startedAt = ContinuousClock.now
    private var guardian: Task<Void, Never>?

    var elapsedMs: Int { Int(startedAt.duration(to: .now) / .milliseconds(1)) }

    private init(display: SCDisplay, apps: [SCRunningApplication], stream: SCStream, events: RecordingEvents) {
        self.display = display
        self.stream = stream
        self.events = events
        area = display.frame
        included = Set(apps.map(\.processID))
    }

    /// Starts recording the display under the pointer. `interrupted` runs when macOS or the user ends the recording first.
    static func start(to url: URL, interrupted: @escaping () -> Void) async throws -> ScreenRecorder {
        let content = try await content()
        let pointer = CGEvent(source: nil)?.location ?? .zero
        guard let display = content.displays.first(where: { $0.frame.contains(pointer) }) ?? content.displays.first
        else { throw HexEngineError(message: "There’s no display to record.") }
        let secret = await password(in: NSWorkspace.shared.frontmostApplication?.processIdentifier)
        let apps = safe(content.applications, hiding: secret)
        let filter = SCContentFilter(display: display, including: apps, exceptingWindows: [])
        let configuration = SCStreamConfiguration()
        configuration.width = Int(display.frame.width * CGFloat(filter.pointPixelScale))
        configuration.height = Int(display.frame.height * CGFloat(filter.pointPixelScale))
        configuration.minimumFrameInterval = CMTime(value: 1, timescale: 15)
        let output = SCRecordingOutputConfiguration()
        output.outputURL = url
        output.videoCodecType = .hevc
        let events = RecordingEvents()
        let stream = SCStream(filter: filter, configuration: configuration, delegate: events)
        try stream.addRecordingOutput(SCRecordingOutput(configuration: output, delegate: events))
        let recorder = ScreenRecorder(display: display, apps: apps, stream: stream, events: events)
        recorder.hidden = secret
        do {
            try await stream.startCapture()
            for try await instant in events.started.stream {
                recorder.startedAt = instant
                break
            }
            try Task.checkCancellation()
        } catch {
            try? await stream.stopCapture()
            throw error
        }
        recorder.guardian = Task { [weak recorder] in
            while !Task.isCancelled, let recorder {
                do { try await recorder.keepSecretsOut() } catch { events.interrupted.continuation.yield() }
                try? await Task.sleep(for: .milliseconds(150))
            }
        }
        Task {
            for await _ in events.interrupted.stream { return interrupted() }
        }
        return recorder
    }

    /// Ends the recording and waits for macOS to finish writing the video.
    func stop() async {
        guardian?.cancel()
        try? await stream.stopCapture()
        let timeout = Task {
            try await Task.sleep(for: .seconds(5))
            events.finished.continuation.finish()
        }
        for await _ in events.finished.stream {}
        timeout.cancel()
        events.interrupted.continuation.finish()
    }

    private static func content() async throws -> SCShareableContent {
        try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false)
    }

    private static func safe(_ apps: [SCRunningApplication], hiding pid: pid_t?) -> [SCRunningApplication] {
        apps.filter { ComputerUseSettings.canRecord($0.bundleIdentifier, name: $0.applicationName) && $0.processID != pid }
    }

    private func keepSecretsOut() async throws {
        let front = NSWorkspace.shared.frontmostApplication
        let secret = await Self.password(in: front?.processIdentifier)
        let isNew = front.map { app in
            app.processIdentifier != secret && !included.contains(app.processIdentifier)
                && ComputerUseSettings.canRecord(app.bundleIdentifier, name: app.localizedName ?? "")
        } ?? false
        guard secret != hidden || (isNew && refreshed.duration(to: .now) > .seconds(1)), !Task.isCancelled else { return }
        refreshed = .now
        let apps = Self.safe(try await Self.content().applications, hiding: secret)
        try await stream.updateContentFilter(SCContentFilter(display: display, including: apps, exceptingWindows: []))
        hidden = secret
        included = Set(apps.map(\.processID))
    }

    @concurrent private static func password(in pid: pid_t?) async -> pid_t? {
        pid.flatMap { ComputerAccess.focusBlockSync($0) == .password ? $0 : nil }
    }
}

nonisolated private final class RecordingEvents: NSObject, SCStreamDelegate, SCRecordingOutputDelegate, Sendable {
    let started = AsyncThrowingStream<ContinuousClock.Instant, any Error>.makeStream()
    let interrupted = AsyncStream<Void>.makeStream()
    let finished = AsyncStream<Void>.makeStream()

    func stream(_ stream: SCStream, didStopWithError error: any Error) {
        started.continuation.finish(throwing: error)
        interrupted.continuation.yield()
    }

    func recordingOutputDidStartRecording(_ output: SCRecordingOutput) { started.continuation.yield(.now) }

    func recordingOutput(_ output: SCRecordingOutput, didFailWithError error: any Error) {
        started.continuation.finish(throwing: error)
        recordingOutputDidFinishRecording(output)
    }

    func recordingOutputDidFinishRecording(_ output: SCRecordingOutput) {
        finished.continuation.finish()
        interrupted.continuation.yield()
    }
}
