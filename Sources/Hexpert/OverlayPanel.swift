import AppKit
import HexpertCore
import SwiftUI

/// A floating panel that doesn't activate the app, so the call keeps focus. It only becomes key when the ask
/// field is clicked. Dragging the bar moves it, and letting go snaps it to the nearest corner or edge center.
final class OverlayPanel: NSPanel {
    private var position: OverlayPosition
    private var screenForPosition: NSScreen?
    private let moved: (OverlayPosition) -> Void
    private var dragging = false
    private lazy var guide = SnapGuide()

    init(coordinator: Coordinator, openSettings: @escaping () -> Void, moved: @escaping (OverlayPosition) -> Void) {
        position = coordinator.config.position
        self.moved = moved
        super.init(
            contentRect: NSRect(x: 0, y: 0, width: 480, height: 64),
            styleMask: [.nonactivatingPanel, .borderless],
            backing: .buffered,
            defer: false
        )
        isFloatingPanel = true
        becomesKeyOnlyIfNeeded = true
        allowsToolTipsWhenApplicationIsInactive = true
        acceptsMouseMovedEvents = true
        level = .floating
        hidesOnDeactivate = false
        backgroundColor = .clear
        isOpaque = false
        hasShadow = false
        let host = NSHostingController(rootView: OverlayView(coordinator: coordinator, openSettings: openSettings))
        host.sizingOptions = [.preferredContentSize]
        contentViewController = host
        apply(coordinator.config)
        snap(animate: false)
        NotificationCenter.default.addObserver(
            self, selector: #selector(screensChanged), name: NSApplication.didChangeScreenParametersNotification, object: nil)
    }

    override var canBecomeKey: Bool { true }
    override var canBecomeMain: Bool { false }

    // AppKit otherwise stops the transparent top of the window at the menu bar, even when the island is at the bottom.
    override func constrainFrameRect(_ frameRect: NSRect, to screen: NSScreen?) -> NSRect { frameRect }

    func apply(_ config: OverlayConfig) {
        sharingType = config.hideFromSharing ? .none : .readOnly
        collectionBehavior = config.allSpaces ? [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle] : [.ignoresCycle]
        if config.position != position {
            position = config.position
            snap(animate: !dragging)
        }
    }

    /// Keeps the snapped corner or edge in place when the content grows or shrinks.
    override func setFrame(_ frameRect: NSRect, display flag: Bool) {
        guard frameRect.size != frame.size, !dragging else { return super.setFrame(frameRect, display: flag) }
        guard frame.width > 0 else {
            let visible = (screenForPosition ?? NSScreen.main)?.visibleFrame
            let placed = visible.map { Self.frame(of: frameRect.size, at: position, in: $0) } ?? frameRect
            return super.setFrame(placed, display: flag)
        }
        var anchored = frameRect
        anchored.origin.x =
            switch position.column {
            case .left: frame.minX
            case .center: frame.midX - frameRect.width / 2
            case .right: frame.maxX - frameRect.width
            }
        anchored.origin.y = position.isTop ? frame.maxY - frameRect.height : frame.minY
        super.setFrame(anchored, display: flag)
    }

    static func frame(of size: NSSize, at position: OverlayPosition, in visible: NSRect, margins: EdgeInsets = OverlayView.margins) -> NSRect {
        let gap = OverlayView.screenGap
        let x =
            switch position.column {
            case .left: visible.minX + gap - margins.leading
            case .center: visible.midX - size.width / 2
            case .right: visible.maxX - gap + margins.trailing - size.width
            }
        let y = position.isTop ? visible.maxY - gap + margins.top - size.height : visible.minY + gap - margins.bottom
        return NSRect(origin: NSPoint(x: x, y: y), size: size)
    }

    // MARK: - Dragging

    func drag(from event: NSEvent, islandSize: NSSize, firstDrag: NSEvent? = nil) {
        let start = screenPoint(for: event)
        let origin = frame.origin
        var destination: (NSScreen, OverlayPosition)?
        dragging = true
        defer { dragging = false }
        func move(_ event: NSEvent) {
            let now = screenPoint(for: event)
            let dx = now.x - start.x
            let dy = now.y - start.y
            guard destination != nil || hypot(dx, dy) > 3 else { return }
            guard let (screen, nearest) = nearestPosition(to: now) else { return }
            destination = (screen, nearest)
            setFrameOrigin(NSPoint(x: origin.x + dx, y: origin.y + dy))
            guide.show(on: screen, size: islandSize, nearest: nearest, below: self)
        }
        if let firstDrag { move(firstDrag) }
        trackEvents(matching: [.leftMouseDragged, .leftMouseUp], timeout: .infinity, mode: .eventTracking) { event, stop in
            guard let event, event.type != .leftMouseUp else { stop.pointee = true; return }
            move(event)
        }
        guard let (screen, nearest) = destination else { return }
        guide.hide()
        screenForPosition = screen
        if nearest == position { snap(animate: true) } else { moved(nearest) }
    }

    private func screenPoint(for event: NSEvent) -> NSPoint {
        event.cgEvent?.unflippedLocation ?? convertPoint(toScreen: event.locationInWindow)
    }

    private func nearestPosition(to point: NSPoint) -> (NSScreen, OverlayPosition)? {
        guard let screen = NSScreen.screens.first(where: { $0.frame.contains(point) }) ?? screen ?? NSScreen.main else {
            return nil
        }
        let visible = screen.visibleFrame
        let column: OverlayPosition.Column =
            point.x < visible.minX + visible.width / 3 ? .left : point.x > visible.maxX - visible.width / 3 ? .right : .center
        return (screen, OverlayPosition(column: column, top: point.y > visible.midY))
    }

    private func snap(animate: Bool) {
        let screen = screenForPosition.flatMap { NSScreen.screens.contains($0) ? $0 : nil } ?? NSScreen.main
        guard let visible = screen?.visibleFrame else { return }
        let target = Self.frame(of: frame.size, at: position, in: visible)
        guard animate else { return setFrameOrigin(target.origin) }
        NSAnimationContext.runAnimationGroup { context in
            context.duration = 0.25
            context.timingFunction = CAMediaTimingFunction(controlPoints: 0.23, 1, 0.32, 1)
            animator().setFrame(target, display: true)
        }
    }

    @objc private func screensChanged() {
        snap(animate: false)
    }
}

/// Tracks hover and pointer movement even when the panel isn't key and receives drags on the island's background.
struct IslandMouseArea: NSViewRepresentable {
    struct Press {
        let tap: () -> Void
        let hold: () -> Bool
        let release: () -> Void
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

        override func mouseDown(with event: NSEvent) {
            guard let press else {
                (window as? OverlayPanel)?.drag(from: event, islandSize: bounds.size)
                return
            }
            down = event
            held = false
            holdTask = Task { [weak self] in
                do { try await Task.sleep(for: .milliseconds(320)) } catch { return }
                guard let self, down != nil else { return }
                held = press.hold()
            }
        }

        override func mouseDragged(with event: NSEvent) {
            guard let down, !held else { return }
            let a = down.locationInWindow, b = event.locationInWindow
            guard hypot(a.x - b.x, a.y - b.y) > 3 else { return }
            holdTask?.cancel()
            self.down = nil
            (window as? OverlayPanel)?.drag(from: down, islandSize: bounds.size, firstDrag: event)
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

// MARK: - Snap guide

@Observable
private final class SnapTargets {
    var frames: [OverlayPosition: CGRect] = [:]
    var nearest: OverlayPosition?
}

/// Outlines where the overlay can snap while it's dragged, highlighting the spot it will land on.
private final class SnapGuide: NSPanel {
    private let targets = SnapTargets()
    private var shownFor: (visible: NSRect, size: NSSize)?

    init() {
        super.init(contentRect: .zero, styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: true)
        isOpaque = false
        backgroundColor = .clear
        hasShadow = false
        ignoresMouseEvents = true
        level = .floating
        collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]
        contentView = NSHostingView(rootView: SnapGuideView(targets: targets))
    }

    func show(on screen: NSScreen, size: NSSize, nearest: OverlayPosition, below panel: NSWindow) {
        let visible = screen.visibleFrame
        if shownFor?.visible != visible || shownFor?.size != size {
            shownFor = (visible, size)
            setFrame(visible, display: false)
            targets.frames = Dictionary(uniqueKeysWithValues: OverlayPosition.allCases.map { position in
                let island = OverlayPanel.frame(of: size, at: position, in: visible, margins: .init())
                return (position, CGRect(x: island.minX - visible.minX, y: visible.maxY - island.maxY, width: size.width, height: size.height))
            })
        }
        withAnimation(.easeOut(duration: 0.15)) { targets.nearest = nearest }
        guard !isVisible else { return }
        sharingType = panel.sharingType
        alphaValue = 0
        order(.below, relativeTo: panel.windowNumber)
        NSAnimationContext.runAnimationGroup { context in
            context.duration = 0.15
            animator().alphaValue = 1
        }
    }

    func hide() {
        shownFor = nil
        NSAnimationContext.runAnimationGroup { context in
            context.duration = 0.15
            animator().alphaValue = 0
        } completionHandler: { [weak self] in
            MainActor.assumeIsolated { self?.orderOut(nil) }
        }
    }
}

private struct SnapGuideView: View {
    let targets: SnapTargets

    var body: some View {
        ZStack(alignment: .topLeading) {
            ForEach(OverlayPosition.allCases, id: \.self) { position in
                if let frame = targets.frames[position] {
                    let nearest = targets.nearest == position
                    RoundedRectangle(cornerRadius: 20, style: .continuous)
                        .fill(nearest ? Color.accentColor.opacity(0.25) : .black.opacity(0.25))
                        .strokeBorder(
                            nearest ? Color.accentColor : .white.opacity(0.55),
                            style: StrokeStyle(lineWidth: 2, dash: nearest ? [] : [6, 5]))
                        .frame(width: frame.width, height: frame.height)
                        .offset(x: frame.minX, y: frame.minY)
                }
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
    }
}
