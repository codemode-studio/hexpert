import AppKit
import HexpertCore
import ScreenCaptureKit
import Synchronization

@MainActor final class LiveWindowBuffer {
    private var target: ComputerWindow?
    private var changes = WindowChanges()
    private var observer: WindowObserver?
    private var stream: SCStream?
    private var receiver: StreamReceiver?
    private var startup: Task<Void, Never>?
    private var captureTask: Task<Void, Never>?
    private var idle: Task<Void, Never>?
    private var captureID = UUID()

    @discardableResult func track(_ window: ComputerWindow?, settings: ComputerUseSettings) -> WindowChanges? {
        guard let window, settings.allows(window.bundleID), settings.allowInteraction else {
            stop()
            return nil
        }
        if window == target { return changes }
        stop()
        target = window
        let signal = WindowChanges()
        changes = signal
        signal.scrollPosition = { frame, vertical in
            await ComputerAccess.scrollPosition(in: window, frame: frame, vertical: vertical)
        }
        signal.onWait = { [weak self, weak signal] in
            guard let self, let signal, self.changes === signal else { return }
            if self.startup == nil {
                self.startup = Task { [weak self] in
                    let watcher = await WindowObserver.make(window, changes: signal)
                    guard !Task.isCancelled, let self, self.changes === signal else { return }
                    self.observer = watcher
                    watcher?.start()
                }
            }
            guard settings.autonomy == .autonomous else { return }
            if self.captureTask == nil { self.beginCapture(window, signal: signal) }
            self.idle?.cancel()
            self.idle = Task { [weak self] in
                do { try await Task.sleep(for: .milliseconds(600)) } catch { return }
                self?.stopCapture()
            }
        }
        return signal
    }

    private func beginCapture(_ window: ComputerWindow, signal: WindowChanges) {
        let id = captureID
        captureTask = Task { [weak self] in
            defer {
                if let self, self.captureID == id, self.stream == nil { self.captureTask = nil }
            }
            guard !Task.isCancelled, CGPreflightScreenCaptureAccess(), await ComputerAccess.focusBlock(window.pid) == nil,
                let self,
                let candidate = await Self.find(window), !Task.isCancelled, self.changes === signal
            else { return }
            let receiver = StreamReceiver { [weak self] stopped in
                guard let self, self.changes === signal, self.captureID == id else { return }
                if stopped {
                    self.stopCapture()
                    return
                }
                signal.signal()
            }
            let size = candidate.frame.size
            let stream = SCStream(filter: SCContentFilter(desktopIndependentWindow: candidate),
                configuration: Self.config(size), delegate: receiver)
            do {
                try stream.addStreamOutput(receiver, type: .screen,
                    sampleHandlerQueue: DispatchQueue(label: "dev.donnes.hexpert.window", qos: .utility))
                try await stream.startCapture()
                guard !Task.isCancelled, self.changes === signal, self.captureID == id else {
                    try? await stream.stopCapture()
                    return
                }
                self.receiver = receiver
                self.stream = stream
            } catch { return }
        }
    }

    private func stopCapture() {
        captureID = UUID()
        captureTask?.cancel()
        captureTask = nil
        idle?.cancel()
        idle = nil
        if let stream { Task { try? await stream.stopCapture() } }
        stream = nil
        receiver = nil
    }

    func stop() {
        target = nil
        changes = WindowChanges()
        stopCapture()
        startup?.cancel()
        startup = nil
        observer?.stop()
        observer = nil
    }

    func captureJPEG(for window: ComputerWindow) async -> Data? {
        guard target == window, CGPreflightScreenCaptureAccess() else { return nil }
        let signal = changes
        let image = await Self.capture(window)
        guard !Task.isCancelled, changes === signal else { return nil }
        return image
    }

    nonisolated private static func find(_ window: ComputerWindow) async -> SCWindow? {
        let content = try? await SCShareableContent.excludingDesktopWindows(true, onScreenWindowsOnly: true)
        return content?.windows.first {
            $0.windowID == window.id && $0.owningApplication?.processID == window.pid
                && $0.owningApplication?.bundleIdentifier == window.bundleID
        }
    }

    @concurrent private static func capture(_ window: ComputerWindow) async -> Data? {
        guard let candidate = await find(window), !Task.isCancelled, await ComputerAccess.focusBlock(window.pid) == nil,
            let image = try? await SCScreenshotManager.captureImage(
                contentFilter: SCContentFilter(desktopIndependentWindow: candidate),
                configuration: config(candidate.frame.size, maxDimension: 1024)),
            await ComputerAccess.focusBlock(window.pid) == nil
        else { return nil }
        return NSBitmapImageRep(cgImage: image).representation(using: .jpeg, properties: [.compressionFactor: 0.72])
    }

    nonisolated private static func config(_ size: CGSize, maxDimension: CGFloat = 320) -> SCStreamConfiguration {
        let config = SCStreamConfiguration()
        let scale = min(1, maxDimension / max(1, size.width, size.height))
        config.width = max(2, Int(size.width * scale) & ~1)
        config.height = max(2, Int(size.height * scale) & ~1)
        config.minimumFrameInterval = CMTime(value: 1, timescale: 12)
        config.pixelFormat = kCVPixelFormatType_32BGRA
        config.showsCursor = false
        config.queueDepth = 3
        return config
    }
}

nonisolated private final class StreamReceiver: NSObject, SCStreamOutput, SCStreamDelegate, Sendable {
    private let last = Mutex<Int?>(nil)
    private let event: @MainActor @Sendable (Bool) -> Void

    init(_ event: @escaping @MainActor @Sendable (Bool) -> Void) { self.event = event }

    private func changed(_ buffer: CVPixelBuffer) -> Bool {
        guard CVPixelBufferLockBaseAddress(buffer, .readOnly) == kCVReturnSuccess else { return false }
        defer { CVPixelBufferUnlockBaseAddress(buffer, .readOnly) }
        guard let base = CVPixelBufferGetBaseAddress(buffer) else { return false }
        let width = CVPixelBufferGetWidth(buffer) * 4
        let height = CVPixelBufferGetHeight(buffer)
        let stride = CVPixelBufferGetBytesPerRow(buffer)
        var hash = Hasher()
        for row in 0..<height {
            hash.combine(bytes: UnsafeRawBufferPointer(start: base.advanced(by: row * stride), count: width))
        }
        let next = hash.finalize()
        return last.withLock { previous in
            guard previous != next else { return false }
            previous = next
            return true
        }
    }

    func stream(_ stream: SCStream, didStopWithError error: Error) {
        Task { @MainActor in event(true) }
    }

    func stream(_ stream: SCStream, didOutputSampleBuffer sample: CMSampleBuffer, of type: SCStreamOutputType) {
        guard type == .screen, sample.isValid,
            let info = (CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: false)
                as? [[SCStreamFrameInfo: Any]])?.first,
            info[.status] as? Int == SCFrameStatus.complete.rawValue,
            (info[.dirtyRects] as? [Any])?.isEmpty != true,
            let buffer = sample.imageBuffer, changed(buffer)
        else { return }
        Task { @MainActor in event(false) }
    }
}
