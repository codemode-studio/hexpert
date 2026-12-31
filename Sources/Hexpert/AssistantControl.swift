import AppKit
import Carbon.HIToolbox
import HexpertCore
import Observation

@Observable final class AssistantControl {
    struct Status: Identifiable, Equatable {
        enum Phase { case asking, paused, waiting, controlling }
        let id = UUID()
        let owner: UUID
        let app: String
        let shownAt = ContinuousClock.now
        var phase: Phase
    }

    private(set) var status: Status?
    private(set) var owner: UUID?
    private var bundleID: String?
    private var permission: CheckedContinuation<Bool, Never>?
    private var allowed: [UUID: Set<String>] = [:]
    private let stop: (UUID?) -> Void
    private var keys: [Any] = []
    private var mouse: [Any] = []
    private var activation: NSObjectProtocol?
    private var lastEscape: TimeInterval?
    private var guide: ControlHighlight?
    private var corners: [ControlCorner] = []

    init(stop: @escaping (UUID?) -> Void) {
        self.stop = stop
    }

    static var userIsAway: Bool {
        let session = CGSessionCopyCurrentDictionary() as? [String: Any]
        return session?["CGSSessionScreenIsLocked"] as? Bool == true || !userIsBusy(within: 5)
    }

    private static func userIsBusy(within seconds: Double) -> Bool {
        let recent: [CGEventType] = [.keyDown, .mouseMoved, .leftMouseDown, .rightMouseDown, .scrollWheel, .leftMouseDragged]
        return NSEvent.pressedMouseButtons != 0 || recent.contains {
            CGEventSource.secondsSinceLastEventType(.hidSystemState, eventType: $0) < seconds
        }
    }

    func prepare(
        owner: UUID, bundleID: String, app: String, window: ComputerWindow? = nil, requirement: InputDelivery.Requirement,
        asks: Bool, hideFromSharing: Bool, destinations: Set<String> = []
    ) async throws -> InputDelivery {
        try Task.checkCancellation()
        guard self.owner == nil || self.owner == owner, permission == nil else { throw CancellationError() }
        let foreground = requirement != .window || NSWorkspace.shared.frontmostApplication?.bundleIdentifier == bundleID
        if destinations.isEmpty, self.owner == owner, self.bundleID == bundleID, foreground == (status?.phase == .controlling) {
            if foreground { showCorners(for: window, hideFromSharing: hideFromSharing) }
            return foreground ? .foreground : .background
        }
        finish(owner)
        self.owner = owner
        self.bundleID = bundleID
        if !foreground {
            watchActivation()
            return .background
        }
        if !asks {
            try await waitForPause(owner: owner, app: app)
        } else if Self.userIsBusy(within: 1.5), allowed[owner]?.contains(bundleID) != true {
            try await ask(owner: owner, app: app)
            allowed = [owner: allowed[owner, default: []].union([bundleID])]
        }
        status = Status(owner: owner, app: app, phase: .controlling)
        let previous = NSWorkspace.shared.frontmostApplication
        let temporary = requirement != .activate && previous?.bundleIdentifier != bundleID
        watchActivation(restoring: temporary ? previous?.processIdentifier : nil, destinations: destinations)
        watchPointer()
        showCorners(for: window, hideFromSharing: hideFromSharing)
        await Task.yield()
        guard self.owner == owner, !Task.isCancelled else { throw CancellationError() }
        return .foreground
    }

    /// Takes over as soon as the user's hands are still, so their own movement doesn't stop the request at once.
    private func waitForPause(owner: UUID, app: String) async throws {
        let started = ContinuousClock.now
        // macOS can report a movement up to a second late, so a shorter pause would miss a moving mouse.
        while Self.userIsBusy(within: 1.1) {
            if status == nil, ContinuousClock.now - started >= .milliseconds(600) {
                status = Status(owner: owner, app: app, phase: .waiting)
            }
            try await Task.sleep(for: .milliseconds(80))
            guard self.owner == owner else { throw CancellationError() }
        }
    }

    private func ask(owner: UUID, app: String) async throws {
        let question = Status(owner: owner, app: app, phase: .asking)
        status = question
        let expiration = Task {
            do { try await Task.sleep(for: .seconds(50)) } catch { return }
            if status?.id == question.id { stop(owner) }
        }
        defer { expiration.cancel() }
        let allowed = await withTaskCancellationHandler {
            await withCheckedContinuation { permission = $0 }
        } onCancel: {
            Task { @MainActor [weak self] in
                if self?.status?.id == question.id { self?.finish(owner) }
            }
        }
        guard allowed, self.owner == owner, !Task.isCancelled else { throw CancellationError() }
    }

    func later(_ id: UUID) {
        guard status?.id == id, status?.phase == .asking, permission != nil else { return }
        status?.phase = .paused
    }

    func allow(_ id: UUID) {
        guard status?.id == id, let permission else { return }
        self.permission = nil
        permission.resume(returning: true)
    }

    /// Answers the question on screen by voice. Returns false when nothing is being asked.
    func answer(_ allow: Bool, spokenAt: ContinuousClock.Instant) -> Bool {
        guard let status, permission != nil, spokenAt > status.shownAt else { return false }
        if allow { self.allow(status.id) } else { stop(status.owner) }
        return true
    }

    func finish(_ id: UUID) {
        guard owner == id else { return }
        owner = nil
        bundleID = nil
        let pending = permission
        permission = nil
        pending?.resume(returning: false)
        if let activation { NSWorkspace.shared.notificationCenter.removeObserver(activation) }
        activation = nil
        endForeground()
    }

    private func endForeground() {
        status = nil
        mouse.forEach(NSEvent.removeMonitor)
        mouse.removeAll()
        for panel in corners { panel.orderOut(nil) }
    }

    private func watchActivation(restoring previous: pid_t? = nil, destinations: Set<String> = []) {
        activation = NSWorkspace.shared.notificationCenter.addObserver(
            forName: NSWorkspace.didActivateApplicationNotification, object: nil, queue: .main
        ) { [weak self] _ in
            MainActor.assumeIsolated {
                guard let self, let owner = self.owner, let current = NSWorkspace.shared.frontmostApplication else { return }
                if let id = current.bundleIdentifier, destinations.contains(id) { return }
                let targetIsActive = current.bundleIdentifier == self.bundleID
                guard targetIsActive != (self.status?.phase == .controlling) else { return }
                // Cua restores the previous app after a temporary foreground input.
                if current.processIdentifier == previous { self.endForeground() }
                else { self.stop(owner) }
            }
        }
    }

    private func showCorners(for window: ComputerWindow?, hideFromSharing: Bool) {
        let target = window.flatMap { WindowPointer.visibleBounds(of: $0) }
        let screen = target.flatMap { bounds -> NSScreen? in
            guard let primary = NSScreen.screens.first else { return nil }
            let rect = CGRect(x: bounds.minX, y: primary.frame.maxY - bounds.maxY, width: bounds.width, height: bounds.height)
            func area(_ screen: NSScreen) -> CGFloat {
                let intersection = screen.frame.intersection(rect)
                return intersection.width * intersection.height
            }
            return NSScreen.screens.filter { $0.frame.intersects(rect) }.max { area($0) < area($1) }
        } ?? NSScreen.main
        guard let screen else { return }
        if corners.isEmpty {
            corners = [false, true].flatMap { right in [false, true].map { ControlCorner(right: right, top: $0) } }
        }
        for panel in corners { panel.show(on: screen, hideFromSharing: hideFromSharing) }
    }

    func listen(_ active: Bool) {
        lastEscape = nil
        if active {
            guard keys.isEmpty else { return }
            keys = monitors(.keyDown) { [weak self] event in self?.keyDown(event) }
        } else {
            keys.forEach(NSEvent.removeMonitor)
            keys.removeAll()
        }
    }

    private func keyDown(_ event: NSEvent) {
        guard !event.isARepeat, !Self.posted(event) else { return }
        guard event.keyCode == kVK_Escape, event.modifierFlags.intersection([.shift, .command, .option, .control]).isEmpty else {
            lastEscape = nil
            if status?.phase == .controlling { stop(owner) }
            return
        }
        if let lastEscape, event.timestamp - lastEscape < NSEvent.doubleClickInterval {
            self.lastEscape = nil
            stop(nil)
        } else {
            lastEscape = event.timestamp
        }
    }

    private func watchPointer() {
        let origin = NSEvent.mouseLocation
        mouse = monitors([.mouseMoved, .leftMouseDragged, .rightMouseDragged, .otherMouseDragged, .leftMouseDown, .rightMouseDown, .otherMouseDown, .scrollWheel]) {
            [weak self] event in
            guard let self, let owner, !Self.posted(event) else { return }
            let current = NSEvent.mouseLocation
            if event.type != .mouseMoved || hypot(current.x - origin.x, current.y - origin.y) >= 6 { stop(owner) }
        }
    }

    /// Synthetic CGEvents posted by our own cua-driver; only physical HID input takes over.
    private static func posted(_ event: NSEvent) -> Bool {
        event.cgEvent.map { $0.getIntegerValueField(.eventSourceUnixProcessID) != 0 } ?? false
    }

    private func monitors(_ mask: NSEvent.EventTypeMask, handle: @escaping (NSEvent) -> Void) -> [Any] {
        let local = NSEvent.addLocalMonitorForEvents(matching: mask) { event in
            handle(event)
            return event
        }
        let global = NSEvent.addGlobalMonitorForEvents(matching: mask, handler: handle)
        return [local, global].compactMap { $0 }
    }

    func highlight(_ window: ComputerWindow, frame: CGRect, hideFromSharing: Bool) throws {
        let guide = self.guide ?? ControlHighlight()
        self.guide = guide
        try guide.show(window: window, frame: frame, hideFromSharing: hideFromSharing)
    }

    func dismissHighlight() { guide?.dismiss() }

    func clear() {
        dismissHighlight()
        if let owner { finish(owner) }
    }
}

private final class ControlHighlight: NSPanel {
    private var lifetime: Task<Void, Never>?

    init() {
        super.init(contentRect: .zero, styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: true)
        isOpaque = false
        backgroundColor = .clear
        hasShadow = false
        ignoresMouseEvents = true
        hidesOnDeactivate = false
        sharingType = .none
        collectionBehavior = [.fullScreenAuxiliary, .ignoresCycle, .transient]
        let outline = NSView()
        outline.wantsLayer = true
        outline.layer?.cornerRadius = 11
        outline.layer?.cornerCurve = .continuous
        outline.layer?.borderWidth = 2.5
        outline.layer?.borderColor = NSColor(calibratedRed: 0.25, green: 0.58, blue: 1, alpha: 1).cgColor
        outline.layer?.backgroundColor = NSColor.systemBlue.withAlphaComponent(0.08).cgColor
        contentView = outline
    }

    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }

    func show(window: ComputerWindow, frame: CGRect, hideFromSharing: Bool) throws {
        dismiss()
        guard let primary = NSScreen.screens.first, let bounds = WindowPointer.visibleBounds(of: window),
            bounds.contains(frame), !frame.isEmpty
        else { throw HexEngineError(message: "That control isn’t visible. Bring its window forward and try again.") }
        let rect = CGRect(x: frame.minX, y: primary.frame.maxY - frame.maxY, width: frame.width, height: frame.height)
        guard NSScreen.screens.contains(where: { $0.frame.intersects(rect) }) else {
            throw HexEngineError(message: "That control is off screen.")
        }
        sharingType = hideFromSharing ? .none : .readOnly
        setFrame(rect.insetBy(dx: -3, dy: -3), display: true)
        order(.above, relativeTo: Int(window.id))
        lifetime = Task { [weak self] in
            let deadline = ContinuousClock.now + .seconds(4)
            repeat {
                do { try await Task.sleep(for: .milliseconds(160)) } catch { return }
                guard !Task.isCancelled else { return }
            } while ContinuousClock.now < deadline && WindowPointer.visibleBounds(of: window) == bounds
            self?.dismiss()
        }
    }

    func dismiss() {
        lifetime?.cancel()
        lifetime = nil
        if isVisible { orderOut(nil) }
    }

}

private final class ControlCorner: NSPanel {
    private let right: Bool
    private let top: Bool
    private let glow = CornerGlow()

    init(right: Bool, top: Bool) {
        self.right = right
        self.top = top
        let size = CGSize(width: 112, height: 112)
        glow.corner = CGPoint(x: right ? size.width : 0, y: top ? size.height : 0)
        super.init(contentRect: CGRect(origin: .zero, size: size),
            styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: true)
        isOpaque = false
        backgroundColor = .clear
        hasShadow = false
        ignoresMouseEvents = true
        hidesOnDeactivate = false
        level = .init(rawValue: NSWindow.Level.statusBar.rawValue + 1)
        collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle, .transient]
        sharingType = .none
        contentView = glow
    }

    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }
    override func constrainFrameRect(_ frameRect: NSRect, to screen: NSScreen?) -> NSRect { frameRect }

    func show(on screen: NSScreen, hideFromSharing: Bool) {
        sharingType = hideFromSharing ? .none : .readOnly
        let origin = CGPoint(x: right ? screen.frame.maxX - frame.width : screen.frame.minX,
            y: top ? screen.frame.maxY - frame.height : screen.frame.minY)
        if frame.origin != origin { setFrameOrigin(origin) }
        glow.edge = screen.edge(from: origin)
        if !isVisible { orderFrontRegardless() }
    }
}

private extension NSScreen {
    /// The outline of the visible screen, which rounds only a MacBook's top corners, measured from a point on it.
    func edge(from origin: CGPoint) -> CGPath {
        // AppKit has no public API for the shape of the screen.
        let bezel = Selector(("bezelPath"))
        let outline = responds(to: bezel) ? perform(bezel)?.takeUnretainedValue() as? NSBezierPath : nil
        let path = outline.flatMap { $0.isEmpty ? nil : $0.cgPath } ?? CGPath(rect: frame, transform: nil)
        let start = path.boundingBoxOfPath.origin
        var move = CGAffineTransform(translationX: frame.minX - start.x - origin.x, y: frame.minY - start.y - origin.y)
        return path.copy(using: &move) ?? path
    }
}

private final class CornerGlow: NSView {
    var corner = CGPoint.zero
    var edge: CGPath? {
        didSet { if edge != oldValue { needsDisplay = true } }
    }

    override func draw(_ dirtyRect: NSRect) {
        guard let context = NSGraphicsContext.current?.cgContext, let edge else { return }
        let tint = NSColor(srgbRed: 1, green: 0.31, blue: 0.27, alpha: 1)
        func fade(_ alpha: CGFloat) {
            let colors = [alpha, alpha * 0.35, 0].map { tint.withAlphaComponent($0).cgColor }
            guard let gradient = CGGradient(colorsSpace: CGColorSpaceCreateDeviceRGB(), colors: colors as CFArray,
                locations: [0, 0.45, 1]) else { return }
            context.drawRadialGradient(gradient, startCenter: corner, startRadius: 0, endCenter: corner,
                endRadius: bounds.width, options: [])
        }
        fade(0.23)
        context.addPath(edge)
        context.setLineWidth(5)
        context.replacePathWithStrokedPath()
        context.clip()
        fade(0.48)
    }
}
