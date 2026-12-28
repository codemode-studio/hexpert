import AppKit
import HexpertCore
import SwiftUI

@Observable
final class OverlayInteraction {
    var visible = false
    var controlsToggles = 0
    var dragging = false
    var statusBelow = true
    var responseBelow = true
    var hiddenReply: UUID?
    var openedReply: UUID?
}

private struct OverlayPlacement: Codable {
    var preset: OverlayPosition
    var presetScreenCenter: CGPoint?
    var launcherCenter: CGPoint?
    /// Where the reply was left, or nil while it hangs under the bubble.
    var detachedAt: CGPoint?

    private static let url = FileManager.default.homeDirectoryForCurrentUser
        .appending(path: "Library/Application Support/Hexpert/overlay.json")

    static func load(preset: OverlayPosition) -> Self {
        guard let data = try? Data(contentsOf: url),
              let saved = try? JSONDecoder().decode(Self.self, from: data) else {
            return Self(preset: preset)
        }
        return saved
    }

    func save() {
        try? FileManager.default.createDirectory(at: Self.url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try? JSONEncoder().encode(self).write(to: Self.url, options: .atomic)
    }
}

final class OverlayController: NSObject {
    private static let snapPositions: [OverlayPosition] = [.topLeft, .topCenter, .topRight, .bottomLeft, .bottomRight]
    /// How close the reply has to come to its place under the bubble to attach.
    private static let attachDistance: CGFloat = 48

    private let launcher = OverlayPanel(.launcher)
    private let status = OverlayPanel(.status)
    private let response = OverlayPanel(.response)
    private let interaction = OverlayInteraction()
    private let moved: (OverlayPosition) -> Void
    private var placement: OverlayPlacement
    private var dragged: OverlayPanel?
    var isVisible: Bool { interaction.visible }

    init(coordinator: Coordinator, openSettings: @escaping () -> Void, moved: @escaping (OverlayPosition) -> Void) {
        placement = .load(preset: coordinator.config.position)
        self.moved = moved
        super.init()
        launcher.host(Halo(coordinator: coordinator, interaction: interaction).environment(\.colorScheme, .dark), size: BubbleWave.size)
        for panel in [status, response] {
            panel.host(OverlayView(coordinator: coordinator, openSettings: openSettings, interaction: interaction,
                                   attached: panel === status) { [weak self, weak panel] layout in
                guard let self, let panel else { return }
                // AppKit keeps the panel key after its text field disappears until it's ordered out.
                if !layout.acceptsTyping, panel.isKeyWindow { panel.orderOut(nil) }
                panel.layout = layout
                place(panel)
                if panel === status { place(response, animate: true) }
            }, size: .zero)
        }
        for panel in [launcher, response] {
            panel.beganDrag = { [weak self, weak panel] in
                self?.dragged = panel
                self?.interaction.dragging = true
            }
        }
        launcher.dropped = { [weak self] screen in self?.dropLauncher(on: screen) }
        response.dropped = { [weak self] screen in self?.dropResponse(on: screen) }
        response.magnet = { [weak self] rect in self?.attachedRect(near: rect) }
        apply(coordinator.config)
        placeLauncher()
        NotificationCenter.default.addObserver(
            self, selector: #selector(launcherMoved), name: NSWindow.didMoveNotification, object: launcher)
        NotificationCenter.default.addObserver(
            self, selector: #selector(screensChanged), name: NSApplication.didChangeScreenParametersNotification, object: nil)
    }

    func apply(_ config: OverlayConfig) {
        for panel in [launcher, status, response] {
            panel.sharingType = config.hideFromSharing ? .none : .readOnly
            panel.collectionBehavior = config.allSpaces ? [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle] : [.ignoresCycle]
        }
        if config.position != placement.preset {
            placement.preset = config.position
            placement.launcherCenter = nil
            placement.presetScreenCenter = nil
            placement.save()
            screensChanged()
        }
    }

    func show() {
        interaction.visible = true
        launcher.orderFrontRegardless()
        place(status)
        place(response)
    }

    func hide() {
        interaction.visible = false
        response.orderOut(nil)
        status.orderOut(nil)
        launcher.orderOut(nil)
    }

    @objc private func launcherMoved() {
        place(status)
        if placement.detachedAt == nil { place(response) }
    }

    @objc private func screensChanged() {
        placeLauncher()
        place(status)
        place(response)
    }

    private func placeLauncher() {
        guard let screen = screen(at: placement.launcherCenter ?? placement.presetScreenCenter) else { return }
        let bounds = Self.bounds(on: screen)
        let center = placement.launcherCenter ?? Self.center(at: placement.preset, in: bounds)
        launcher.place(size: launcher.contentRect.size, center: center, in: bounds)
    }

    private func dropLauncher(on screen: NSScreen) {
        let bounds = Self.bounds(on: screen)
        let center = launcher.contentRect.clamped(to: bounds).center
        let snapped = Self.snapPositions.first {
            let target = Self.center(at: $0, in: bounds)
            return hypot(center.x - target.x, center.y - target.y) <= 40
        }
        if let snapped {
            launcher.place(
                size: launcher.contentRect.size, center: Self.center(at: snapped, in: bounds), in: bounds, animate: true)
            placement.preset = snapped
            placement.presetScreenCenter = screen.frame.center
            placement.launcherCenter = nil
            moved(snapped)
        } else {
            launcher.place(size: launcher.contentRect.size, center: center, in: bounds)
            placement.presetScreenCenter = nil
            placement.launcherCenter = center
        }
        placement.save()
        endDrag()
        place(status)
        place(response)
    }

    private func dropResponse(on screen: NSScreen) {
        let rect = response.contentRect
        placement.detachedAt = attachedRect(near: rect) == nil
            ? rect.clamped(to: Self.bounds(on: screen)).anchor(in: screen.visibleFrame) : nil
        placement.save()
        endDrag()
        place(response)
    }

    private func endDrag() {
        dragged = nil
        interaction.dragging = false
    }

    /// Where a reply dragged to `rect` attaches, once it's close enough.
    private func attachedRect(near rect: CGRect) -> CGRect? {
        guard let (target, down) = spot(for: response, size: rect.size, anchor: nil) else { return nil }
        let edge = down ? rect.maxY - target.maxY : rect.minY - target.minY
        return hypot(rect.midX - target.midX, edge) <= Self.attachDistance ? target : nil
    }

    private func place(_ panel: OverlayPanel, animate: Bool = false) {
        guard isVisible, panel.layout.size != .zero else {
            if panel.isVisible { panel.orderOut(nil) }
            return
        }
        guard panel !== dragged,
            let (rect, down) = spot(for: panel, size: panel.layout.size, anchor: panel === response ? placement.detachedAt : nil)
        else { return }
        if panel === status { interaction.statusBelow = down } else { interaction.responseBelow = down }
        panel.place(rect, animate: animate && panel.isVisible)
        if !panel.isVisible { panel.orderFrontRegardless() }
    }

    /// Hangs a panel from its anchor, or from the bubble: the status first, then the reply after it.
    private func spot(for panel: OverlayPanel, size: CGSize, anchor: CGPoint?) -> (rect: CGRect, down: Bool)? {
        let halo = launcher.contentRect
        guard let screen = screen(at: anchor ?? halo.center) else { return nil }
        let bounds = Self.bounds(on: screen)
        let down = (anchor?.y ?? halo.midY) > bounds.midY
        var above = halo
        var gap: CGFloat = 10
        if panel === response, status.layout.size != .zero, let (shown, _) = spot(for: status, size: status.layout.size, anchor: nil) {
            above = shown
            gap = 8
        }
        let edge = anchor?.y ?? (down ? above.minY - gap : above.maxY + gap)
        var center = CGPoint(x: anchor?.x ?? halo.midX, y: edge + (down ? -1 : 1) * size.height / 2)
        let space = down ? edge - bounds.minY : bounds.maxY - edge
        if anchor == nil, size.height > space {
            let offset = 10 + size.width / 2
            center.x = halo.midX > bounds.midX ? above.minX - offset : above.maxX + offset
        }
        let origin = CGPoint(x: center.x - size.width / 2, y: center.y - size.height / 2)
        return (CGRect(origin: origin, size: size).clamped(to: bounds), down)
    }

    private func screen(at point: CGPoint?) -> NSScreen? {
        if let point, let screen = NSScreen.screens.first(where: { $0.frame.contains(point) }) { return screen }
        return NSScreen.main
    }

    private static func bounds(on screen: NSScreen) -> CGRect {
        screen.visibleFrame.insetBy(dx: 12, dy: 12)
    }

    private static func center(at position: OverlayPosition, in bounds: CGRect) -> CGPoint {
        let area = bounds.insetBy(dx: BubbleWave.size.width / 2, dy: BubbleWave.size.height / 2)
        let x = switch position.column {
        case .left: area.minX
        case .center: area.midX
        case .right: area.maxX
        }
        return CGPoint(x: x, y: position.isTop ? area.maxY : area.minY)
    }
}

private extension CGRect {
    var center: CGPoint { CGPoint(x: midX, y: midY) }

    func anchor(in screen: CGRect) -> CGPoint {
        CGPoint(x: midX, y: midY > screen.midY ? maxY : minY)
    }

    func clamped(to bounds: CGRect) -> CGRect {
        let x = max(bounds.minX, min(minX, bounds.maxX - width))
        let y = max(bounds.minY, min(minY, bounds.maxY - height))
        return CGRect(origin: CGPoint(x: x.rounded(), y: y.rounded()), size: size)
    }
}

final class OverlayPanel: NSPanel {
    enum Role { case launcher, status, response }

    private let padding = OverlayShadow.reach
    private let role: Role
    var layout = OverlayView.Layout()
    var beganDrag: () -> Void = {}
    var dropped: (NSScreen) -> Void = { _ in }
    /// Where the panel is pulled to when it's dragged to a place, or nil to follow the pointer.
    var magnet: (CGRect) -> CGRect? = { _ in nil }
    private var goal = CGRect.zero
    private var settles = ContinuousClock.now

    init(_ role: Role) {
        self.role = role
        super.init(contentRect: .zero, styleMask: [.nonactivatingPanel, .borderless], backing: .buffered, defer: false)
        title = switch role {
        case .launcher: "Hexpert Launcher"
        case .status: "Hexpert Status"
        case .response: "Hexpert Response"
        }
        isFloatingPanel = true
        becomesKeyOnlyIfNeeded = true
        allowsToolTipsWhenApplicationIsInactive = true
        acceptsMouseMovedEvents = true
        level = .floating
        hidesOnDeactivate = false
        backgroundColor = .clear
        isOpaque = false
        hasShadow = false
    }

    override var canBecomeKey: Bool { layout.acceptsTyping }
    override var canBecomeMain: Bool { false }

    // AppKit otherwise constrains the transparent shadow margin to the menu bar.
    override func constrainFrameRect(_ frameRect: NSRect, to screen: NSScreen?) -> NSRect { frameRect }

    var contentRect: CGRect { frame.insetBy(dx: padding, dy: padding) }

    func host(_ view: some View, size: CGSize) {
        let host = NSHostingView(rootView: view.fixedSize().padding(padding))
        host.sizingOptions = []
        setContentSize(CGSize(width: size.width + 2 * padding, height: size.height + 2 * padding))
        contentView = host
    }

    func place(size: CGSize, center: CGPoint, in bounds: CGRect, animate: Bool = false) {
        let origin = CGPoint(x: center.x - size.width / 2, y: center.y - size.height / 2)
        place(CGRect(origin: origin, size: size).clamped(to: bounds), animate: animate)
    }

    func place(_ content: CGRect, animate: Bool = false) {
        let target = content.insetBy(dx: -padding, dy: -padding)
        let settling = ContinuousClock.now < settles
        guard target != (settling ? goal : frame) else { return }
        // A panel already on its way takes a new target without jumping there.
        guard animate || settling, !NSWorkspace.shared.accessibilityDisplayShouldReduceMotion else {
            return setFrame(target, display: true)
        }
        goal = target
        settles = .now + .seconds(0.2)
        NSAnimationContext.runAnimationGroup { context in
            context.duration = 0.2
            context.timingFunction = CAMediaTimingFunction(controlPoints: 0.23, 1, 0.32, 1)
            animator().setFrame(target, display: true)
        }
    }

    private func stopMoving() {
        settles = .now
        NSAnimationContext.runAnimationGroup { context in
            context.duration = 0
            animator().setFrame(frame, display: true)
        }
    }

    override func sendEvent(_ event: NSEvent) {
        // AppKit's selectable text starts tracking on mouse-down. Leave a click queued for links, but handle a drag here.
        if layout.dragAnywhere, event.type == .leftMouseDown, contentRect.contains(screenPoint(for: event)),
           !(contentView?.hitTest(event.locationInWindow) is NSScroller) {
            while let next = nextEvent(
                matching: [.leftMouseDragged, .leftMouseUp], until: .distantFuture, inMode: .eventTracking, dequeue: false),
                  next.type == .leftMouseDragged {
                if next.isDrag(from: event) {
                    drag(from: event, firstDrag: next)
                    return
                }
                _ = nextEvent(matching: .leftMouseDragged)
            }
        }
        super.sendEvent(event)
    }

    fileprivate func drag(from down: NSEvent, firstDrag: NSEvent) {
        guard role != .status else { return }
        if ContinuousClock.now < settles { stopMoving() }
        let start = screenPoint(for: down)
        let origin = frame.origin
        var pointer = start
        beganDrag()
        var pulled = magnet(contentRect) != nil
        func move(_ event: NSEvent) {
            pointer = screenPoint(for: event)
            let free = CGPoint(x: origin.x + pointer.x - start.x, y: origin.y + pointer.y - start.y)
            let target = magnet(CGRect(origin: free, size: frame.size).insetBy(dx: padding, dy: padding))
            setFrameOrigin(target.map { CGPoint(x: $0.minX - padding, y: $0.minY - padding) } ?? free)
            if (target != nil) != pulled {
                pulled.toggle()
                NSHapticFeedbackManager.defaultPerformer.perform(.alignment, performanceTime: .now)
            }
        }
        move(firstDrag)
        trackEvents(matching: [.leftMouseDragged, .leftMouseUp], timeout: .infinity, mode: .eventTracking) { event, stop in
            guard let event, event.type != .leftMouseUp else { stop.pointee = true; return }
            move(event)
        }

        if let destination = NSScreen.screens.first(where: { $0.frame.contains(pointer) }) ?? screen ?? NSScreen.main {
            dropped(destination)
        }
    }

    private func screenPoint(for event: NSEvent) -> NSPoint {
        event.cgEvent?.unflippedLocation ?? convertPoint(toScreen: event.locationInWindow)
    }
}

private extension NSEvent {
    func isDrag(from down: NSEvent) -> Bool {
        let a = down.locationInWindow, b = locationInWindow
        return hypot(a.x - b.x, a.y - b.y) > 3
    }
}

/// Tracks hover and pointer movement even when the panel isn't key and receives drags on the island's background.
struct IslandMouseArea: NSViewRepresentable {
    struct Press {
        let tap: () -> Void
        let hold: () -> Bool
        let release: () -> Void
        let secondary: () -> Void
    }

    let hover: (Bool) -> Void
    var press: Press?
    let move: (CGPoint?) -> Void

    func makeNSView(context: Context) -> MouseView { MouseView() }
    func updateNSView(_ view: MouseView, context: Context) {
        view.press = press
        view.hover = hover
        view.move = move
    }

    final class MouseView: NSView {
        var hover: (Bool) -> Void = { _ in }
        var move: (CGPoint?) -> Void = { _ in }

        var press: Press?
        private var down: NSEvent?
        private var holdTask: Task<Void, Never>?
        private var held = false

        override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

        override func rightMouseDown(with event: NSEvent) {
            if let press { press.secondary() } else { super.rightMouseDown(with: event) }
        }

        override func mouseDown(with event: NSEvent) {
            if let press, event.modifierFlags.contains(.control) { return press.secondary() }
            down = event
            held = false
            guard let press else { return }
            holdTask = Task { [weak self] in
                do { try await Task.sleep(for: .milliseconds(320)) } catch { return }
                guard let self, down != nil else { return }
                held = press.hold()
            }
        }

        override func mouseDragged(with event: NSEvent) {
            guard let down, !held else { return }
            guard event.isDrag(from: down) else { return }
            holdTask?.cancel()
            self.down = nil
            (window as? OverlayPanel)?.drag(from: down, firstDrag: event)
        }

        override func mouseUp(with event: NSEvent) {
            guard down != nil else { return }
            holdTask?.cancel()
            down = nil
            if held { press?.release() } else { press?.tap() }
            held = false
        }

        override func updateTrackingAreas() {
            super.updateTrackingAreas()
            for area in trackingAreas { removeTrackingArea(area) }
            addTrackingArea(NSTrackingArea(
                rect: .zero, options: [.mouseEnteredAndExited, .mouseMoved, .activeAlways, .inVisibleRect], owner: self))
        }

        private func swiftUIPoint(for event: NSEvent) -> CGPoint {
            let local = convert(event.locationInWindow, from: nil)
            return CGPoint(x: local.x, y: isFlipped ? local.y : bounds.height - local.y)
        }

        override func mouseEntered(with event: NSEvent) {
            hover(true)
            move(swiftUIPoint(for: event))
        }

        override func mouseMoved(with event: NSEvent) {
            move(swiftUIPoint(for: event))
        }

        override func mouseExited(with event: NSEvent) {
            move(nil)
            hover(false)
        }
    }
}
