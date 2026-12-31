import AppKit
import HexpertCore
import Observation

/// Records the screen while the user talks and points, then turns it into notes they can send to an agent.
@Observable final class Annotator {
    struct Saved {
        let folder: URL
        let date: Date
        let notes: [AnnotationNote]

        func markdown() -> String { AnnotationNote.markdown(notes, at: date, picturesIn: folder) }

        /// One line without anything from the screen, since it may be typed into a terminal.
        private(set) var handOff: String?

        /// Copies the notes and pictures, but not the video, to where Hexpert's assistant can read them. Returns the hand-off line.
        mutating func share(in workspace: URL) throws -> String {
            if let handOff { return handOff }
            let destination = workspace.appending(path: "annotations/\(folder.lastPathComponent)")
            let files = FileManager.default
            try files.createDirectory(
                at: destination.deletingLastPathComponent(), withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
            if files.fileExists(atPath: destination.path) { try files.removeItem(at: destination) }
            try files.createDirectory(at: destination, withIntermediateDirectories: true)
            for name in ["notes.md", "pictures"] {
                try files.copyItem(at: folder.appending(path: name), to: destination.appending(path: name))
            }
            let line = "Do what I asked in my annotation. Read \(destination.path)/notes.md and the pictures next to it."
            handOff = line
            return line
        }
    }

    enum Phase {
        case idle, starting, recording(since: Date), writing, ready(Saved)
    }

    private(set) var phase = Phase.idle { didSet { changed() } }
    /// The last thing the user said.
    private(set) var heard = ""
    @ObservationIgnored private var session: AnnotationSession?
    @ObservationIgnored private var starting: Task<Void, Never>?
    @ObservationIgnored private var failed: (any Error) -> Void = { _ in }
    @ObservationIgnored private var changed: () -> Void = {}

    var isRecording: Bool { if case .recording = phase { true } else { false } }
    var isWriting: Bool { if case .writing = phase { true } else { false } }
    /// The last annotation, also after its card closes.
    private(set) var latest: Saved?
    var saved: Saved? { if case .ready(let saved) = phase { saved } else { nil } }
    var isActive: Bool {
        switch phase {
        case .idle, .ready: false
        case .starting, .recording, .writing: true
        }
    }

    func start(
        microphone: String?, hideFromSharing: Bool, transcribe: @escaping ([Float]) async throws -> String,
        stops: @escaping (String) async -> Bool, started: @escaping () -> Void, failed: @escaping (any Error) -> Void, changed: @escaping () -> Void
    ) {
        guard !isActive else { return }
        self.failed = failed
        self.changed = changed
        phase = .starting
        heard = ""
        starting = Task {
            do {
                let session = try await AnnotationSession.start(
                    microphone: microphone, hideFromSharing: hideFromSharing, transcribe: transcribe, stops: stops,
                    heard: { self.heard = $0 }, ended: { self.stop() })
                guard !Task.isCancelled else { return await session.discard() }
                self.session = session
                phase = .recording(since: .now)
                started()
            } catch {
                guard !Task.isCancelled else { return }
                phase = .idle
                failed(error)
            }
        }
    }

    /// Stops recording and writes the notes. Stopping before the recording begins cancels it.
    func stop() {
        if case .starting = phase {
            starting?.cancel()
            phase = .idle
        }
        guard isRecording, let session else { return }
        self.session = nil
        phase = .writing
        Task {
            do {
                let saved = try await session.finish()
                latest = saved
                phase = .ready(saved)
                if let problem = session.problem { failed(problem) }
            } catch {
                phase = .idle
                failed(error)
            }
        }
    }

    func setHidden(_ hidden: Bool) { session?.setHidden(hidden) }

    func close() { if saved != nil { phase = .idle } }

    /// The line that hands the latest annotation to another tool, once its files are where agents can read them.
    func handOff(in workspace: URL) throws -> String? { try latest?.share(in: workspace) }

    func forget() {
        latest = nil
        close()
    }
}

private final class AnnotationSession {
    private static let limitMs = 30 * 60 * 1_000
    /// How long the pointer rests before what's under it is outlined.
    private static let dwell = Duration.milliseconds(380)

    private let folder: URL
    private let date: Date
    private let recorder: ScreenRecorder
    private let microphone: Microphone
    private let lookup: TargetLookup
    private let phrases = AsyncStream<Narration.Phrase>.makeStream()
    private let ended: () -> Void
    private var ink: InkPanel?
    private var recording = AnnotationNote.Recording()
    private var narration = Narration()
    private var loops: [Task<Void, Never>] = []
    private var lookups: [Task<Void, Never>] = []
    private var transcription: Task<Void, Never>?
    private var clicks: Any?
    private(set) var problem: (any Error)?

    private init(folder: URL, date: Date, recorder: ScreenRecorder, microphone: Microphone, ended: @escaping () -> Void) {
        self.folder = folder
        self.date = date
        self.recorder = recorder
        self.microphone = microphone
        self.ended = ended
        lookup = TargetLookup(area: recorder.area)
    }

    static func start(
        microphone id: String?, hideFromSharing: Bool, transcribe: @escaping ([Float]) async throws -> String,
        stops: @escaping (String) async -> Bool, heard: @escaping (String) -> Void, ended: @escaping () -> Void
    ) async throws -> AnnotationSession {
        for access in ComputerAccess.allCases where !access.granted { throw access }
        let date = Date.now
        let folder = ConfigFile.annotations.appending(path: date.formatted(.iso8601.timeSeparator(.omitted)))
        try FileManager.default.createDirectory(
            at: folder.appending(path: "pictures"), withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        let microphone = Microphone()
        do {
            let recorder = try await ScreenRecorder.start(to: folder.appending(path: "recording.mp4"), interrupted: ended)
            let session = AnnotationSession(folder: folder, date: date, recorder: recorder, microphone: microphone, ended: ended)
            do {
                try microphone.start(deviceID: id)
            } catch {
                await recorder.stop()
                throw error
            }
            session.begin(hideFromSharing: hideFromSharing, transcribe: transcribe, stops: stops, heard: heard)
            return session
        } catch {
            try? FileManager.default.removeItem(at: folder)
            throw error
        }
    }

    private func begin(
        hideFromSharing: Bool, transcribe: @escaping ([Float]) async throws -> String, stops: @escaping (String) async -> Bool,
        heard: @escaping (String) -> Void
    ) {
        let ink = InkPanel(area: recorder.area, hideFromSharing: hideFromSharing, clock: { [recorder] in recorder.elapsedMs }) {
            [weak self] in self?.drew($0)
        }
        ink.orderFrontRegardless()
        self.ink = ink
        clicks = NSEvent.addGlobalMonitorForEvents(matching: .leftMouseDown) { [weak self] _ in self?.clicked() }
        loops = [Task { await follow() }, Task { await look() }]
        transcription = Task {
            var transcript = Narration.Transcript()
            for await phrase in phrases.stream {
                do {
                    var lines = transcript.add(try await transcribe(phrase.audio), for: phrase)
                    if let last = lines.last {
                        if await stops(last.text) {
                            lines.removeLast()
                            ended()
                        } else {
                            heard(last.text)
                        }
                    }
                    recording.lines += lines
                } catch {
                    problem = error
                }
            }
        }
    }

    func setHidden(_ hidden: Bool) { ink?.sharingType = hidden ? .none : .readOnly }

    private var pointer: CGPoint { CGEvent(source: nil)?.location ?? .zero }

    private func follow() async {
        var checked = 0
        while !Task.isCancelled {
            let ms = recorder.elapsedMs
            let pointer = pointer
            recording.pointer.append(.init(atMs: ms, position: pointer))
            let held = NSEvent.modifierFlags.intersection([.option, .command, .control, .shift])
            ink?.setDrawing(held == .option, at: pointer)
            do {
                if ms - checked > 1_000 {
                    checked = ms
                    if microphone.needsRestart { try microphone.restartIfNeeded() }
                    if ms > 4_000, !narration.hasAudio {
                        throw HexEngineError(message: "No microphone audio arrived. Check the input in Settings › Voice.")
                    }
                }
                narration.hear(try microphone.drain(), at: ms) { phrases.continuation.yield($0) }
            } catch {
                problem = error
                return ended()
            }
            if ms > Self.limitMs { return ended() }
            try? await Task.sleep(for: .milliseconds(33))
        }
    }

    private func look() async {
        var since = ContinuousClock.now
        while !Task.isCancelled {
            if ink?.isDrawing == true {
                ink?.outline(nil)
            } else {
                let ms = recorder.elapsedMs
                let target = await lookup.target(at: pointer, hidden: recorder.hidden)
                guard !Task.isCancelled else { return }
                if recording.sightings.isEmpty || recording.sightings.last?.target != target {
                    recording.sightings.append(.init(atMs: ms, target: target))
                    since = .now
                    ink?.outline(nil)
                } else if since.duration(to: .now) >= Self.dwell, let frame = target?.frame,
                    frame.width * frame.height < recorder.area.width * recorder.area.height / 3 {
                    ink?.outline(frame)
                }
            }
            try? await Task.sleep(for: .milliseconds(80))
        }
    }

    private func clicked() {
        let ms = recorder.elapsedMs
        let pointer = pointer
        lookups.append(Task {
            recording.clicks.append(.init(atMs: ms, target: await lookup.target(at: pointer, hidden: recorder.hidden)))
        })
    }

    private func drew(_ points: [AnnotationNote.Point]) {
        var area = points.map(\.position).bounds
        // An underline is about the words above it.
        if area.height < 20 { area = CGRect(x: area.minX, y: area.minY - 24, width: area.width, height: area.height + 24) }
        lookups.append(Task {
            var found: [AnnotationNote.Target] = []
            for (x, y) in [(2, 2), (1, 2), (3, 2), (2, 1), (2, 3), (1, 1), (3, 1), (1, 3), (3, 3)] {
                let point = CGPoint(x: area.minX + area.width * CGFloat(x) / 4, y: area.minY + area.height * CGFloat(y) / 4)
                if let target = await lookup.target(at: point, hidden: recorder.hidden) { found.append(target) }
            }
            recording.strokes.append(.init(points: points, targets: AnnotationNote.marked(by: area, among: found)))
        })
    }

    private func end() async {
        for loop in loops { loop.cancel() }
        if let clicks { NSEvent.removeMonitor(clicks) }
        clicks = nil
        ink?.orderOut(nil)
        ink = nil
        recording.durationMs = recorder.elapsedMs
        narration.hear(microphone.stop(), at: recording.durationMs) { phrases.continuation.yield($0) }
        narration.finish { phrases.continuation.yield($0) }
        phrases.continuation.finish()
        await recorder.stop()
        for lookup in lookups { await lookup.value }
        await transcription?.value
    }

    func discard() async {
        await end()
        try? FileManager.default.removeItem(at: folder)
    }

    func finish() async throws -> Annotator.Saved {
        await end()
        var notes = AnnotationNote.notes(from: recording)
        guard !notes.isEmpty else {
            try? FileManager.default.removeItem(at: folder)
            throw problem ?? HexEngineError(message: "Nothing to note. Talk, click or draw while recording.")
        }
        let pictures = AnnotationPictures(video: folder.appending(path: "recording.mp4"), area: recorder.area)
        await pictures.draw(&notes, path: recording.pointer, in: folder)
        try Data(AnnotationNote.markdown(notes, at: date).utf8).write(to: folder.appending(path: "notes.md"), options: .atomic)
        return Annotator.Saved(folder: folder, date: date, notes: notes)
    }
}

/// Names what's under a point through Accessibility, for apps Hexpert may look at.
private actor TargetLookup {
    private let area: CGRect
    private var prepared: Set<pid_t> = []

    init(area: CGRect) { self.area = area }

    func target(at point: CGPoint, hidden: pid_t?) -> AnnotationNote.Target? {
        let ownLayer = NSWindow.Level.statusBar.rawValue + 1
        guard area.contains(point),
            let windows = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]],
            let window = windows.first(where: { item in
                let layer = item[kCGWindowLayer as String] as? Int ?? 0
                let isInk = layer == ownLayer && item[kCGWindowOwnerPID as String] as? pid_t == getpid()
                guard !isInk, layer <= CGWindowLevelForKey(.popUpMenuWindow), item[kCGWindowAlpha as String] as? Double ?? 1 > 0,
                    let bounds = item[kCGWindowBounds as String] as? NSDictionary
                else { return false }
                return CGRect(dictionaryRepresentation: bounds)?.contains(point) == true
            }),
            let pid = window[kCGWindowOwnerPID as String] as? pid_t, pid != hidden, let app = NSRunningApplication(processIdentifier: pid),
            ComputerUseSettings.canRecord(app.bundleIdentifier, name: app.localizedName ?? "")
        else { return nil }
        if prepared.insert(pid).inserted, app.buildsAccessibilityOnRequest { app.requestAccessibilityTree() }
        let element = ComputerAccess.describeElement(at: point, pid: pid)
        return AnnotationNote.Target(
            app: app.localizedName ?? "", window: window[kCGWindowName as String] as? String ?? "",
            role: element?.role ?? "", label: element?.label ?? "", frame: element?.frame)
    }
}
