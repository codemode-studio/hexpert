import AppKit
import Carbon.HIToolbox
import HexpertCore

final class AssistantControl {
    private let stop: () -> Void
    private var keys: [Any] = []
    private var mouse: [Any] = []
    private var lastEscape: TimeInterval?
    private var guide: ControlHighlight?

    init(stop: @escaping () -> Void) {
        self.stop = stop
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
            return
        }
        if let lastEscape, event.timestamp - lastEscape < NSEvent.doubleClickInterval {
            self.lastEscape = nil
            stop()
        } else {
            lastEscape = event.timestamp
        }
    }

    func watchPointer(_ active: Bool) {
        mouse.forEach(NSEvent.removeMonitor)
        mouse.removeAll()
        guard active else { return }
        let origin = NSEvent.mouseLocation
        mouse = monitors([.mouseMoved, .leftMouseDragged, .rightMouseDragged, .otherMouseDragged, .leftMouseDown, .rightMouseDown, .scrollWheel]) {
            [weak self] event in
            if Self.posted(event) { return }
            let current = NSEvent.mouseLocation
            if event.type != .mouseMoved || hypot(current.x - origin.x, current.y - origin.y) >= 24 { self?.stop() }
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
        watchPointer(false)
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
        guard let primary = NSScreen.screens.first, let bounds = Self.visibleBounds(of: window),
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
            } while ContinuousClock.now < deadline && Self.visibleBounds(of: window) == bounds
            self?.dismiss()
        }
    }

    func dismiss() {
        lifetime?.cancel()
        lifetime = nil
        if isVisible { orderOut(nil) }
    }

    private static func visibleBounds(of window: ComputerWindow) -> CGRect? {
        guard let info = CGWindowListCopyWindowInfo(.optionIncludingWindow, window.id) as? [[String: Any]],
            let item = info.first, item[kCGWindowIsOnscreen as String] as? Bool == true,
            item[kCGWindowOwnerPID as String] as? pid_t == window.pid,
            let bounds = item[kCGWindowBounds as String] as? NSDictionary else { return nil }
        return CGRect(dictionaryRepresentation: bounds)
    }
}
