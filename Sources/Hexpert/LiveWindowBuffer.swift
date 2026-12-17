import AppKit
import CoreGraphics
import CoreImage
import CoreMedia
import HexpertCore
import ScreenCaptureKit
import Synchronization

/// On-device ScreenCaptureKit frame buffer for the single active allowed window during a Computer Use turn.
/// Frames stay in local RAM (never written to disk, never captured for protected apps, 0 CPU when idle).
@MainActor final class LiveWindowBuffer {
    nonisolated private static let maxDimension: CGFloat = 1024
    private static let maxFrameAge: TimeInterval = 1.5

    private var trackedID: CGWindowID?
    private var stream: SCStream?
    private var receiver: StreamReceiver?
    private var startTask: Task<Void, Never>?
    private let latest = FrameStore()

    func track(_ window: ComputerWindow?) {
        guard let window else {
            stop()
            return
        }
        guard CGPreflightScreenCaptureAccess(), ComputerUseSettings.canAdd(window.bundleID) else {
            stop()
            return
        }
        let targetID = CGWindowID(window.id)
        if trackedID == targetID, stream != nil || startTask != nil { return }
        stop()
        trackedID = targetID
        let store = latest
        startTask = Task { [weak self] in
            let started = await Self.startStream(for: targetID, store: store)
            guard let self, !Task.isCancelled, self.trackedID == targetID else {
                if let stream = started?.stream { try? await stream.stopCapture() }
                return
            }
            self.stream = started?.stream
            self.receiver = started?.receiver
            self.startTask = nil
        }
    }

    func stop() {
        trackedID = nil
        startTask?.cancel()
        startTask = nil
        let active = stream
        stream = nil
        receiver = nil
        latest.clear()
        if let active {
            Task { try? await active.stopCapture() }
        }
    }

    /// Returns a recent buffered JPEG frame in ~0 ms, falling back to a single on-demand window capture when needed.
    func captureJPEG(for window: ComputerWindow) async -> Data? {
        guard CGPreflightScreenCaptureAccess(), ComputerUseSettings.canAdd(window.bundleID) else { return nil }
        let targetID = CGWindowID(window.id)
        if let cached = latest.get(),
            cached.windowID == targetID,
            Date.now.timeIntervalSince(cached.capturedAt) <= Self.maxFrameAge
        {
            return cached.jpeg
        }
        let fresh = await Self.captureSingleFrame(for: targetID)
        if let fresh {
            latest.set(windowID: targetID, jpeg: fresh)
        }
        return fresh
    }

    @concurrent private static func startStream(
        for windowID: CGWindowID,
        store: FrameStore
    ) async -> (stream: SCStream, receiver: StreamReceiver)? {
        guard let content = try? await SCShareableContent.excludingDesktopWindows(true, onScreenWindowsOnly: true),
            let scWindow = content.windows.first(where: { $0.windowID == windowID })
        else { return nil }
        let filter = SCContentFilter(desktopIndependentWindow: scWindow)
        let config = makeConfig(for: scWindow.frame.size)
        let receiver = StreamReceiver(windowID: windowID, store: store)
        let stream = SCStream(filter: filter, configuration: config, delegate: nil)
        let queue = DispatchQueue(label: "dev.donnes.hexpert.live-window", qos: .utility)
        do {
            try stream.addStreamOutput(receiver, type: .screen, sampleHandlerQueue: queue)
            try await stream.startCapture()
            return (stream, receiver)
        } catch {
            return nil
        }
    }

    @concurrent private static func captureSingleFrame(for windowID: CGWindowID) async -> Data? {
        guard let content = try? await SCShareableContent.excludingDesktopWindows(true, onScreenWindowsOnly: true),
            let scWindow = content.windows.first(where: { $0.windowID == windowID })
        else { return nil }
        let filter = SCContentFilter(desktopIndependentWindow: scWindow)
        let config = makeConfig(for: scWindow.frame.size)
        guard let cgImage = try? await SCScreenshotManager.captureImage(contentFilter: filter, configuration: config) else {
            return nil
        }
        return encodeJPEG(cgImage)
    }

    nonisolated private static func makeConfig(for size: CGSize) -> SCStreamConfiguration {
        let w = max(1, size.width)
        let h = max(1, size.height)
        let scale = min(1.0, maxDimension / max(w, h))
        let config = SCStreamConfiguration()
        config.width = max(2, Int((w * scale).rounded()) & ~1)
        config.height = max(2, Int((h * scale).rounded()) & ~1)
        config.minimumFrameInterval = CMTime(value: 1, timescale: 2)
        config.queueDepth = 2
        config.showsCursor = false
        config.pixelFormat = kCVPixelFormatType_32BGRA
        return config
    }

    nonisolated fileprivate static func encodeJPEG(_ cgImage: CGImage) -> Data? {
        let rep = NSBitmapImageRep(cgImage: cgImage)
        return rep.representation(using: .jpeg, properties: [.compressionFactor: 0.72])
    }
}

nonisolated private final class FrameStore: Sendable {
    private let state = Mutex<(windowID: CGWindowID, jpeg: Data, capturedAt: Date)?>(nil)

    func get() -> (windowID: CGWindowID, jpeg: Data, capturedAt: Date)? {
        state.withLock { $0 }
    }

    func set(windowID: CGWindowID, jpeg: Data) {
        state.withLock { $0 = (windowID, jpeg, Date.now) }
    }

    func clear() {
        state.withLock { $0 = nil }
    }
}

nonisolated private final class StreamReceiver: NSObject, SCStreamOutput, @unchecked Sendable {
    private let windowID: CGWindowID
    private let store: FrameStore
    private let ciContext = CIContext(options: [.useSoftwareRenderer: false])

    init(windowID: CGWindowID, store: FrameStore) {
        self.windowID = windowID
        self.store = store
    }

    nonisolated func stream(_ stream: SCStream, didOutputSampleBuffer sampleBuffer: CMSampleBuffer, of type: SCStreamOutputType) {
        guard type == .screen, CMSampleBufferIsValid(sampleBuffer),
            let pixelBuffer = CMSampleBufferGetImageBuffer(sampleBuffer)
        else { return }
        let ciImage = CIImage(cvPixelBuffer: pixelBuffer)
        guard let cgImage = ciContext.createCGImage(ciImage, from: ciImage.extent),
            let jpeg = LiveWindowBuffer.encodeJPEG(cgImage)
        else { return }
        store.set(windowID: windowID, jpeg: jpeg)
    }
}
