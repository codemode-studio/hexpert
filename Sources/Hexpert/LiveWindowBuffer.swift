import AppKit
import HexpertCore
import ScreenCaptureKit
import Synchronization
import VideoToolbox
import Vision

@MainActor final class LiveWindowBuffer {
    struct ScreenContext: Sendable, Equatable {
        let window: ComputerWindow
        let visibleText: String?
    }

    private var target: ComputerWindow?
    private var changes = WindowChanges()
    private var observer: WindowObserver?
    private var stream: SCStream?
    private var receiver: StreamReceiver?
    private var startup: Task<Void, Never>?
    private var captureTask: Task<Void, Never>?
    private var starting: [UUID: Task<Void, Never>] = [:]
    private var isClosed = false
    private var idle: Task<Void, Never>?
    private var ocrTask: Task<Void, Never>?
    private var ocrDeferredTask: Task<Void, Never>?
    private var ocrPending = false
    private var lastOCRAt: ContinuousClock.Instant?
    private var lastOCRGeneration: UInt64?
    private var latestOCR: (windowID: UInt32, generation: UInt64, epoch: UInt64, text: String)?
    private var captureID = UUID()
    private var continuousStreaming = false

    @discardableResult func track(
        _ window: ComputerWindow?, settings: ComputerUseSettings, continuous: Bool = false
    ) -> WindowChanges? {
        guard let window, settings.allows(window.bundleID), settings.allowInteraction else {
            stop()
            return nil
        }
        let wantsContinuous = continuous && settings.autonomy == .autonomous
        if window == target {
            continuousStreaming = wantsContinuous
            if wantsContinuous {
                idle?.cancel()
                idle = nil
                if captureTask == nil && stream == nil {
                    beginCapture(window, signal: changes, continuous: true)
                }
            } else if stream != nil {
                scheduleIdleStop()
            }
            return changes
        }
        stop()
        target = window
        continuousStreaming = wantsContinuous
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
            if self.captureTask == nil && self.stream == nil {
                self.beginCapture(window, signal: signal, continuous: self.continuousStreaming)
            }
            if !self.continuousStreaming {
                self.scheduleIdleStop()
            }
        }
        if wantsContinuous {
            beginCapture(window, signal: signal, continuous: true)
        }
        return signal
    }

    private func scheduleIdleStop() {
        idle?.cancel()
        idle = Task { [weak self] in
            do { try await Task.sleep(for: .milliseconds(600)) } catch { return }
            guard let self, !self.continuousStreaming else { return }
            self.stopCapture()
        }
    }

    private func beginCapture(_ window: ComputerWindow, signal: WindowChanges, continuous: Bool) {
        guard !isClosed else { return }
        let id = captureID
        let task = Task { [weak self] in
            defer {
                self?.starting[id] = nil
                if let self, self.captureID == id, self.stream == nil { self.captureTask = nil }
            }
            guard !Task.isCancelled, CGPreflightScreenCaptureAccess(), await ComputerAccess.focusBlock(window.pid) == nil,
                let self,
                let candidate = await Self.find(window), !Task.isCancelled, self.changes === signal
            else { return }
            let receiver = StreamReceiver(pid: window.pid, retainFrame: continuous) { [weak self] kind in
                guard let self, self.changes === signal, self.captureID == id else { return }
                switch kind {
                case .stopped:
                    self.stopCapture()
                case .protected:
                    self.clearCachedVisuals()
                case .frame:
                    signal.signal()
                    if self.continuousStreaming {
                        self.scheduleOCR(for: window, signal: signal, captureID: id)
                    }
                }
            }
            let size = candidate.frame.size
            let streamConfig = continuous
                ? Self.config(size, maxDimension: 1440, fps: 8)
                : Self.config(size, maxDimension: 320, fps: 12)
            // The latest CGImage and an in-flight Vision request can each retain a ScreenCaptureKit surface.
            if continuous { streamConfig.queueDepth = 4 }
            let stream = SCStream(filter: SCContentFilter(desktopIndependentWindow: candidate),
                configuration: streamConfig, delegate: receiver)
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
                if self.continuousStreaming, receiver.latestImage() != nil {
                    self.scheduleOCR(for: window, signal: signal, captureID: id)
                }
            } catch { return }
        }
        captureTask = task
        starting[id] = task
    }

    private func scheduleOCR(for window: ComputerWindow, signal: WindowChanges, captureID id: UUID) {
        if ocrTask != nil {
            ocrPending = true
            return
        }
        if let lastOCRAt {
            let elapsed = ContinuousClock.now - lastOCRAt
            if elapsed < .milliseconds(1200) {
                ocrPending = true
                if ocrDeferredTask == nil {
                    let delay = Duration.milliseconds(1200) - elapsed
                    ocrDeferredTask = Task { [weak self] in
                        defer {
                            if let self, self.captureID == id { self.ocrDeferredTask = nil }
                        }
                        do { try await Task.sleep(for: delay) } catch { return }
                        guard !Task.isCancelled, let self, self.changes === signal, self.captureID == id,
                            self.continuousStreaming, self.ocrPending
                        else { return }
                        self.ocrPending = false
                        self.scheduleOCR(for: window, signal: signal, captureID: id)
                    }
                }
                return
            }
        }
        guard let frame = receiver?.latestImage(), frame.generation != lastOCRGeneration else { return }
        let frameGeneration = frame.generation
        let frameEpoch = frame.epoch
        lastOCRGeneration = frameGeneration
        ocrDeferredTask?.cancel()
        ocrDeferredTask = nil
        ocrPending = false
        lastOCRAt = .now
        ocrTask = Task { [weak self] in
            defer {
                if let self, self.captureID == id {
                    self.ocrTask = nil
                    if self.ocrPending, self.changes === signal, self.continuousStreaming {
                        self.ocrPending = false
                        self.scheduleOCR(for: window, signal: signal, captureID: id)
                    }
                }
            }
            guard !Task.isCancelled else { return }
            let blockedBefore = await ComputerAccess.focusBlock(window.pid) != nil
            guard !Task.isCancelled, let self, self.changes === signal, self.captureID == id else { return }
            if blockedBefore {
                self.clearCachedVisuals()
                return
            }
            let text = await Self.recognizeText(in: frame.image)
            guard !Task.isCancelled, self.changes === signal, self.captureID == id else { return }
            let blockedAfter = await ComputerAccess.focusBlock(window.pid) != nil
            guard !Task.isCancelled, self.changes === signal, self.captureID == id else { return }
            if blockedAfter {
                self.clearCachedVisuals()
                return
            }
            // Allow benign cursor blinks while rejecting frames predating a password-field clear or a newer OCR pass.
            guard self.receiver?.currentEpoch() == frameEpoch,
                self.latestOCR.map({ frameGeneration >= $0.generation }) ?? true
            else { return }
            if let text, !text.isEmpty {
                self.latestOCR = (window.id, frameGeneration, frameEpoch, text)
            } else {
                self.latestOCR = nil
            }
        }
    }

    private func clearCachedVisuals() {
        ocrTask?.cancel()
        ocrTask = nil
        ocrDeferredTask?.cancel()
        ocrDeferredTask = nil
        ocrPending = false
        latestOCR = nil
        lastOCRGeneration = nil
        receiver?.clearFrame()
    }

    private func stopCapture() {
        captureID = UUID()
        captureTask?.cancel()
        captureTask = nil
        idle?.cancel()
        idle = nil
        ocrTask?.cancel()
        ocrTask = nil
        ocrDeferredTask?.cancel()
        ocrDeferredTask = nil
        ocrPending = false
        latestOCR = nil
        lastOCRAt = nil
        lastOCRGeneration = nil
        if let stream { Task { try? await stream.stopCapture() } }
        stream = nil
        receiver?.clearFrame()
        receiver = nil
    }

    func stop() {
        target = nil
        continuousStreaming = false
        changes = WindowChanges()
        stopCapture()
        startup?.cancel()
        startup = nil
        observer?.stop()
        observer = nil
    }

    var isStarting: Bool { !starting.isEmpty }

    /// macOS keeps a capture in the menu bar's sharing list for good if the app exits while it is starting.
    func close() async {
        isClosed = true
        stop()
        for task in starting.values { await task.value }
    }

    func screenContext(for window: ComputerWindow, onDemand: Bool = false) async -> ScreenContext? {
        guard target == window, CGPreflightScreenCaptureAccess() else { return nil }
        let signal = changes
        let id = captureID
        let blockedBefore = await ComputerAccess.focusBlock(window.pid) != nil
        guard !Task.isCancelled, changes === signal, captureID == id else { return nil }
        if blockedBefore {
            clearCachedVisuals()
            return nil
        }
        if stream != nil, let cached = latestOCR, cached.windowID == window.id,
            cached.epoch == receiver?.currentEpoch()
        {
            return ScreenContext(window: window, visibleText: cached.text)
        }
        if onDemand, stream != nil, let frame = receiver?.latestImage() {
            let frameGeneration = frame.generation
            let frameEpoch = frame.epoch
            let text = await Self.recognizeText(in: frame.image)
            guard !Task.isCancelled, changes === signal, captureID == id else { return nil }
            let blockedAfter = await ComputerAccess.focusBlock(window.pid) != nil
            guard !Task.isCancelled, changes === signal, captureID == id else { return nil }
            if blockedAfter {
                clearCachedVisuals()
                return nil
            }
            guard receiver?.currentEpoch() == frameEpoch else {
                return ScreenContext(window: window, visibleText: nil)
            }
            if let text, !text.isEmpty {
                if latestOCR.map({ frameGeneration >= $0.generation }) ?? true {
                    latestOCR = (window.id, frameGeneration, frameEpoch, text)
                }
                return ScreenContext(window: window, visibleText: text)
            }
            if latestOCR.map({ frameGeneration >= $0.generation }) ?? true {
                latestOCR = nil
            }
        }
        return ScreenContext(window: window, visibleText: nil)
    }

    func captureJPEG(for window: ComputerWindow) async -> Data? {
        guard target == window, CGPreflightScreenCaptureAccess() else { return nil }
        let signal = changes
        let id = captureID
        let blockedBefore = await ComputerAccess.focusBlock(window.pid) != nil
        guard !Task.isCancelled, changes === signal, captureID == id else { return nil }
        if blockedBefore {
            clearCachedVisuals()
            return nil
        }
        if stream != nil, let frame = receiver?.latestImage() {
            let frameEpoch = frame.epoch
            if let data = await Self.encodeJPEG(frame.image) {
                guard !Task.isCancelled, changes === signal, captureID == id else { return nil }
                let blockedAfter = await ComputerAccess.focusBlock(window.pid) != nil
                guard !Task.isCancelled, changes === signal, captureID == id else { return nil }
                if blockedAfter {
                    clearCachedVisuals()
                    return nil
                }
                if receiver?.currentEpoch() == frameEpoch {
                    return data
                }
            }
        }
        let image = await Self.capture(window)
        guard !Task.isCancelled, changes === signal, captureID == id else { return nil }
        return image
    }

    nonisolated private static func find(_ window: ComputerWindow) async -> SCWindow? {
        let content = try? await SCShareableContent.excludingDesktopWindows(true, onScreenWindowsOnly: true)
        return content?.windows.first {
            $0.windowID == window.id && $0.owningApplication?.processID == window.pid
                && $0.owningApplication?.bundleIdentifier == window.bundleID
        }
    }

    @concurrent private static func encodeJPEG(_ image: CGImage) async -> Data? {
        NSBitmapImageRep(cgImage: image).representation(using: .jpeg, properties: [.compressionFactor: 0.72])
    }

    @concurrent private static func recognizeText(in image: CGImage) async -> String? {
        let request = VNRecognizeTextRequest()
        request.recognitionLevel = .accurate
        request.usesLanguageCorrection = true
        let handler = VNImageRequestHandler(cgImage: image, options: [:])
        do {
            try handler.perform([request])
        } catch {
            return nil
        }
        guard let observations = request.results, !observations.isEmpty else { return nil }
        let positioned = observations.compactMap { observation -> ScreenTextSummarizer.PositionedLine? in
            guard let candidate = observation.topCandidates(1).first,
                candidate.confidence >= 0.45
            else { return nil }
            let text = candidate.string.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !text.isEmpty else { return nil }
            return ScreenTextSummarizer.PositionedLine(
                text: text, midY: Double(observation.boundingBox.midY), minX: Double(observation.boundingBox.minX))
        }
        return ScreenTextSummarizer.summarize(ScreenTextSummarizer.orderLines(positioned), maxCharacters: 600)
    }

    @concurrent private static func capture(_ window: ComputerWindow) async -> Data? {
        guard let candidate = await find(window), !Task.isCancelled, await ComputerAccess.focusBlock(window.pid) == nil,
            let image = try? await SCScreenshotManager.captureImage(
                contentFilter: SCContentFilter(desktopIndependentWindow: candidate),
                configuration: config(candidate.frame.size, maxDimension: 1024, fps: 4)),
            await ComputerAccess.focusBlock(window.pid) == nil
        else { return nil }
        return NSBitmapImageRep(cgImage: image).representation(using: .jpeg, properties: [.compressionFactor: 0.72])
    }

    nonisolated private static func config(_ size: CGSize, maxDimension: CGFloat = 320, fps: Int32 = 12) -> SCStreamConfiguration {
        let config = SCStreamConfiguration()
        let scale = min(1, maxDimension / max(1, size.width, size.height))
        config.width = max(2, Int(size.width * scale) & ~1)
        config.height = max(2, Int(size.height * scale) & ~1)
        config.minimumFrameInterval = CMTime(value: 1, timescale: fps)
        config.pixelFormat = kCVPixelFormatType_32BGRA
        config.showsCursor = false
        config.queueDepth = 2
        return config
    }
}

nonisolated private final class StreamReceiver: NSObject, SCStreamOutput, SCStreamDelegate, Sendable {
    enum Event: Sendable {
        case frame
        case protected
        case stopped
    }

    private struct State {
        var lastHash: Int?
        var generation: UInt64 = 0
        var clearEpoch: UInt64 = 0
        var latestFrame: (image: CGImage, generation: UInt64, epoch: UInt64)?
    }

    private let pid: Int32
    private let retainFrame: Bool
    private let state = Mutex<State>(State())
    private let event: @MainActor @Sendable (Event) -> Void

    init(pid: Int32, retainFrame: Bool, _ event: @escaping @MainActor @Sendable (Event) -> Void) {
        self.pid = pid
        self.retainFrame = retainFrame
        self.event = event
    }

    func currentEpoch() -> UInt64 {
        state.withLock { $0.clearEpoch }
    }

    func latestImage() -> (image: CGImage, generation: UInt64, epoch: UInt64)? {
        state.withLock { $0.latestFrame }
    }

    func clearFrame() {
        state.withLock {
            $0.latestFrame = nil
            $0.generation &+= 1
            $0.clearEpoch &+= 1
        }
    }

    private func ingest(_ buffer: CVPixelBuffer) -> Event? {
        if retainFrame, ComputerAccess.focusBlockSync(pid) != nil {
            let cleared = state.withLock { current -> Bool in
                let hadFrame = current.latestFrame != nil
                current.latestFrame = nil
                current.lastHash = nil
                current.generation &+= 1
                current.clearEpoch &+= 1
                return hadFrame
            }
            return cleared ? .protected : nil
        }
        guard CVPixelBufferLockBaseAddress(buffer, .readOnly) == kCVReturnSuccess else { return nil }
        defer { CVPixelBufferUnlockBaseAddress(buffer, .readOnly) }
        guard let base = CVPixelBufferGetBaseAddress(buffer) else { return nil }
        let width = CVPixelBufferGetWidth(buffer) * 4
        let height = CVPixelBufferGetHeight(buffer)
        let stride = CVPixelBufferGetBytesPerRow(buffer)
        var hash = Hasher()
        let rowStep = max(1, height / 180)
        for row in Swift.stride(from: 0, to: height, by: rowStep) {
            hash.combine(bytes: UnsafeRawBufferPointer(start: base.advanced(by: row * stride), count: width))
        }
        let next = hash.finalize()
        var image: CGImage?
        let shouldExtract = state.withLock { current in
            current.lastHash != next || (retainFrame && current.latestFrame == nil)
        }
        guard shouldExtract else { return nil }
        if retainFrame {
            var cgImage: CGImage?
            if VTCreateCGImageFromCVPixelBuffer(buffer, options: nil, imageOut: &cgImage) == noErr {
                image = cgImage
            }
            // Re-check after pixel extraction so a frame can never be retained across a password-focus transition.
            if ComputerAccess.focusBlockSync(pid) != nil {
                state.withLock { current in
                    current.latestFrame = nil
                    current.lastHash = nil
                    current.generation &+= 1
                    current.clearEpoch &+= 1
                }
                return .protected
            }
        }
        let signaled = state.withLock { current in
            let changed = current.lastHash != next
            current.lastHash = next
            if let image {
                current.generation &+= 1
                current.latestFrame = (image, current.generation, current.clearEpoch)
            }
            return changed || image != nil
        }
        return signaled ? .frame : nil
    }

    func stream(_ stream: SCStream, didStopWithError error: Error) {
        Task { @MainActor in event(.stopped) }
    }

    func stream(_ stream: SCStream, didOutputSampleBuffer sample: CMSampleBuffer, of type: SCStreamOutputType) {
        guard type == .screen, sample.isValid,
            let info = (CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: false)
                as? [[SCStreamFrameInfo: Any]])?.first,
            info[.status] as? Int == SCFrameStatus.complete.rawValue,
            (info[.dirtyRects] as? [Any])?.isEmpty != true,
            let buffer = sample.imageBuffer, let outcome = ingest(buffer)
        else { return }
        Task { @MainActor in event(outcome) }
    }
}
