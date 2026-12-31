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
    var hiddenAnswer: UUID?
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
    private let coordinator: Coordinator
    private let moved: (OverlayPosition) -> Void
    /// Replies kept on screen beside the newest one, oldest first.
    private var earlier: [(id: Card.ID, panel: OverlayPanel)] = []
    /// Where single replies were dragged to.
    private var spots: [Card.ID: CGPoint] = [:]
    /// An empty place the replies moved to, when the one they belong in covers something.
    private var emptySpot: Anchor?
    private var roomWatch: Task<Void, Never>?
    private var roomSearch: Task<Void, Never>?
    private var searchedIDs: [Card.ID] = []
    private var searchedSizes: [CGSize] = []
    private var needsRoom = false
    /// New replies wait for the search, so they don't show up in one place and jump to another.
    private var holdsNewReplies = false
    private var placement: OverlayPlacement
    private var dragged: OverlayPanel?
    var isVisible: Bool { interaction.visible }

    init(coordinator: Coordinator, openSettings: @escaping () -> Void, moved: @escaping (OverlayPosition) -> Void) {
        placement = .load(preset: coordinator.config.position)
        self.moved = moved
        self.coordinator = coordinator
        super.init()
        launcher.host(Halo(coordinator: coordinator, interaction: interaction).environment(\.colorScheme, .dark), size: BubbleWave.size)
        for panel in [status, response] {
            panel.host(OverlayView(coordinator: coordinator, openSettings: openSettings, interaction: interaction,
                                   attached: panel === status) { [weak self, weak panel] layout in
                guard let self, let panel else { return }
                // AppKit keeps the panel key after its text field disappears until it's ordered out.
                if !layout.acceptsTyping, panel.isKeyWindow { panel.orderOut(nil) }
                panel.layout = layout
                if panel === status {
                    place(panel)
                    placeReplies(animate: true)
                } else {
                    updateEarlier()
                    placeReplies()
                }
            }, size: .zero)
        }
        trackDrag(launcher)
        launcher.dropped = { [weak self] screen in self?.dropLauncher(on: screen) }
        makeMovable(response)
        apply(coordinator.config)
        watchReplies()
        placeLauncher()
        NotificationCenter.default.addObserver(
            self, selector: #selector(launcherMoved), name: NSWindow.didMoveNotification, object: launcher)
        NotificationCenter.default.addObserver(
            self, selector: #selector(screensChanged), name: NSApplication.didChangeScreenParametersNotification, object: nil)
    }

    private func trackDrag(_ panel: OverlayPanel) {
        panel.beganDrag = { [weak self, weak panel] in
            self?.dragged = panel
            self?.interaction.dragging = true
        }
    }

    private func makeMovable(_ reply: OverlayPanel) {
        trackDrag(reply)
        reply.dropped = { [weak self, weak reply] screen in
            if let reply { self?.drop(reply, on: screen) }
        }
        reply.magnet = { [weak self, weak reply] rect in
            reply.flatMap { self?.attachedRect(for: $0, near: rect) }
        }
    }

    private func watchReplies() {
        withObservationTracking {
            _ = coordinator.shownReplies.map(\.id)
        } onChange: { [weak self] in
            Task { @MainActor in
                guard let self else { return }
                self.updateEarlier()
                self.placeReplies()
                self.watchReplies()
            }
        }
    }

    private func updateEarlier() {
        let shown = coordinator.shownReplies.map(\.id)
        let ids = Array(shown.dropLast())
        guard ids != earlier.map(\.id) else { return }
        spots = spots.filter { shown.contains($0.key) }
        for (id, panel) in earlier where !ids.contains(id) { panel.orderOut(nil) }
        earlier = ids.map { id in (id, earlier.first { $0.id == id }?.panel ?? earlierPanel(for: id)) }
    }

    private func earlierPanel(for id: Card.ID) -> OverlayPanel {
        let panel = OverlayPanel(.response)
        apply(coordinator.config, to: panel)
        makeMovable(panel)
        let size = panel.host(EarlierReply(coordinator: coordinator, id: id) { [weak self, weak panel] size in
            guard let self, let panel, size != panel.layout.size else { return }
            panel.layout.size = size
            placeReplies()
        }, size: .zero)
        panel.layout = OverlayView.Layout(size: size, dragAnywhere: true)
        return panel
    }

    private func apply(_ config: OverlayConfig, to panel: OverlayPanel) {
        panel.sharingType = config.hideFromSharing ? .none : .readOnly
        panel.collectionBehavior = config.allSpaces ? [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle] : [.ignoresCycle]
    }

    func apply(_ config: OverlayConfig) {
        for panel in [launcher, status] + replies { apply(config, to: panel) }
        if config.repliesAvoidContent != (roomWatch != nil) { config.repliesAvoidContent ? watchContent() : stopWatchingContent() }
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
        placeReplies()
    }

    func hide() {
        interaction.visible = false
        for panel in replies { panel.orderOut(nil) }
        status.orderOut(nil)
        launcher.orderOut(nil)
    }

    @objc private func launcherMoved() {
        place(status)
        if placement.detachedAt == nil { placeReplies() }
    }

    @objc private func screensChanged() {
        placeLauncher()
        place(status)
        placeReplies()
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
        emptySpot = nil
        needsRoom = roomWatch != nil
        place(status)
        placeReplies()
    }

    private func drop(_ reply: OverlayPanel, on screen: NSScreen) {
        let rect = reply.contentRect
        let spot = attachedRect(for: reply, near: rect) == nil
            ? rect.clamped(to: Self.bounds(on: screen)).anchor(in: screen.visibleFrame) : nil
        let id = id(of: reply)
        let alone = id == nil || !stack.contains { $0 !== reply }
        // A place the user chose is never one Hexpert moves the reply away from.
        if let id { spots[id] = alone && roomWatch == nil ? nil : spot }
        if alone {
            emptySpot = nil
            placement.detachedAt = spot
            placement.save()
        }
        endDrag()
        placeReplies()
    }

    private var replies: [OverlayPanel] { earlier.map(\.panel) + [response] }

    /// The replies that follow each other, without the ones dragged away on their own.
    private var stack: [OverlayPanel] { replies.filter { $0.layout.size != .zero && ownSpot(of: $0) == nil } }

    private func id(of reply: OverlayPanel) -> Card.ID? {
        reply === response ? coordinator.shownReplies.last?.id : earlier.first { $0.panel === reply }?.id
    }

    private func ownSpot(of reply: OverlayPanel) -> CGPoint? { id(of: reply).flatMap { spots[$0] } }

    private func placeReplies(animate: Bool = false) {
        let ids = coordinator.shownReplies.map(\.id), sizes = stack.map(\.layout.size)
        if roomWatch != nil, ids != searchedIDs || sizes != searchedSizes {
            (searchedIDs, searchedSizes) = (ids, sizes)
            needsRoom = !sizes.isEmpty
            if sizes.isEmpty { emptySpot = nil } else if !stack.contains(where: \.isVisible) { holdNewReplies() }
            findRoom()
        }
        for panel in replies { place(panel, animate: animate) }
    }

    // MARK: Keeping off content

    private func watchContent() {
        searchedIDs = []
        roomWatch = Task { [weak self] in
            var seen = DisplayGlance.frontWindows()
            var changed = false
            while !Task.isCancelled {
                try? await Task.sleep(for: .seconds(1))
                guard let self, self.isVisible, !self.stack.isEmpty else { continue }
                let now = DisplayGlance.frontWindows()
                // A window that is still loading or moving gets a second to settle.
                if now != seen { changed = true } else if changed { (changed, needsRoom) = (false, true) }
                seen = now
                if needsRoom { findRoom() }
            }
        }
        placeReplies()
    }

    private func stopWatchingContent() {
        roomWatch?.cancel()
        roomWatch = nil
        roomSearch?.cancel()
        emptySpot = nil
        needsRoom = false
        holdsNewReplies = false
        placeReplies(animate: true)
    }

    private func holdNewReplies() {
        holdsNewReplies = true
        Task { [weak self] in
            try? await Task.sleep(for: .milliseconds(400))
            self?.showNewReplies()
        }
    }

    private func showNewReplies() {
        guard holdsNewReplies else { return }
        holdsNewReplies = false
        for panel in replies { place(panel) }
    }

    private var isReading: Bool {
        dragged != nil || response.isKeyWindow || replies.contains { $0.isVisible && $0.contentRect.contains(NSEvent.mouseLocation) }
    }

    private func findRoom() {
        guard needsRoom, roomSearch == nil, coordinator.meeting == nil else { return }
        guard !isReading, let screen = screen(at: placement.detachedAt ?? launcher.contentRect.center), let display = screen.displayID else {
            return showNewReplies()
        }
        needsRoom = false
        roomSearch = Task { [weak self] in
            let detail = await DisplayGlance.detail(of: display)
            guard let self else { return }
            roomSearch = nil
            if let detail, !Task.isCancelled, !isReading { move(toRoomIn: detail, on: screen) }
            showNewReplies()
            if needsRoom, !isReading { findRoom() }
        }
    }

    private func move(toRoomIn detail: ScreenDetail, on screen: NSScreen) {
        guard let current = stackRect(from: stackAnchor), let home = stackRect(from: homeAnchor) else { return }
        func flipped(_ rect: CGRect) -> CGRect {
            CGRect(x: rect.minX - screen.frame.minX, y: screen.frame.maxY - rect.maxY, width: rect.width, height: rect.height)
        }
        // The pill beside the bubble comes and goes, so its place stays free.
        let pill = spot(for: status, size: CGSize(width: 260, height: 40), anchor: nil)?.rect
        let dragged = replies.filter { $0.isVisible && ownSpot(of: $0) != nil }.map(\.contentRect)
        let taken = ([launcher.contentRect] + dragged + [pill].compactMap(\.self)).map(flipped)
        guard let place = detail.place(
            for: flipped(current), home: flipped(home), in: flipped(Self.bounds(on: screen)), avoiding: taken) else { return }
        emptySpot = place == flipped(home) ? nil
            : Anchor(point: CGPoint(x: place.midX + screen.frame.minX, y: screen.frame.maxY - place.minY), down: true)
        for panel in replies { self.place(panel, animate: true) }
    }

    private func stackRect(from anchor: Anchor?) -> CGRect? {
        let rects = stack.compactMap { spot(for: $0, size: $0.layout.size, anchor: anchor)?.rect }
        return rects.first.map { rects.reduce($0) { $0.union($1) } }
    }

    private var homeAnchor: Anchor? { placement.detachedAt.flatMap(anchor) }
    private var stackAnchor: Anchor? { emptySpot ?? homeAnchor }

    private func anchor(at point: CGPoint) -> Anchor? {
        screen(at: point).map { Anchor(point: point, down: point.y > Self.bounds(on: $0).midY) }
    }

    private func endDrag() {
        dragged = nil
        interaction.dragging = false
    }

    /// Where a reply dragged to `rect` attaches, once it's close enough.
    private func attachedRect(for reply: OverlayPanel, near rect: CGRect) -> CGRect? {
        let alone = !stack.contains { $0 !== reply }
        guard let (target, down) = spot(for: reply, size: rect.size, anchor: alone ? nil : stackAnchor) else { return nil }
        let edge = down ? rect.maxY - target.maxY : rect.minY - target.minY
        return hypot(rect.midX - target.midX, edge) <= Self.attachDistance ? target : nil
    }

    private func place(_ panel: OverlayPanel, animate: Bool = false) {
        guard isVisible, panel.layout.size != .zero else {
            if panel.isVisible { panel.orderOut(nil) }
            return
        }
        let own = panel === status ? nil : ownSpot(of: panel).flatMap(anchor)
        guard panel !== dragged, panel === status || panel.isVisible || !holdsNewReplies,
            let (rect, down) = spot(
                for: panel, size: panel.layout.size, anchor: panel === status ? nil : own ?? stackAnchor, alone: own != nil)
        else { return }
        if panel === status { interaction.statusBelow = down } else if panel === response { interaction.responseBelow = down }
        panel.place(rect, animate: animate && panel.isVisible)
        if !panel.isVisible { panel.orderFrontRegardless() }
    }

    /// Hangs a panel from its anchor, or from the bubble: the status first, then the replies after it, oldest first.
    private func spot(for panel: OverlayPanel, size: CGSize, anchor: Anchor?, alone: Bool = false) -> (rect: CGRect, down: Bool)? {
        let halo = launcher.contentRect
        guard let screen = screen(at: anchor?.point ?? halo.center) else { return nil }
        let bounds = Self.bounds(on: screen)
        let down = anchor?.down ?? (halo.midY > bounds.midY)
        let before = alone || panel === status ? nil : replies.prefix { $0 !== panel }.last { reply in stack.contains { $0 === reply } }
        var above = halo
        var gap: CGFloat = 10
        if let before, let (shown, _) = spot(for: before, size: before.layout.size, anchor: anchor) {
            above = shown
            gap = 8
        } else if anchor == nil, panel !== status, status.layout.size != .zero,
            let (shown, _) = spot(for: status, size: status.layout.size, anchor: nil) {
            above = shown
            gap = 8
        }
        let hangs = before == nil ? anchor?.point : nil
        let edge = hangs?.y ?? (down ? above.minY - gap : above.maxY + gap)
        var center = CGPoint(x: hangs?.x ?? (before == nil ? halo.midX : above.midX), y: edge + (down ? -1 : 1) * size.height / 2)
        let space = down ? edge - bounds.minY : bounds.maxY - edge
        if hangs == nil, size.height > space {
            let offset = (before == nil ? 10 : gap) + size.width / 2
            center.x = above.midX > bounds.midX ? above.minX - offset : above.maxX + offset
            // The next column starts level with the first reply.
            if before != nil, let first = stack.first, let (top, _) = spot(for: first, size: first.layout.size, anchor: anchor) {
                center.y = down ? top.maxY - size.height / 2 : top.minY + size.height / 2
            }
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

/// The edge a stack of replies hangs from, down or up.
private struct Anchor {
    let point: CGPoint
    let down: Bool
}

private extension NSScreen {
    var displayID: CGDirectDisplayID? { deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? CGDirectDisplayID }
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

    /// Returns the size the view asks for.
    @discardableResult func host(_ view: some View, size: CGSize) -> CGSize {
        let host = NSHostingView(rootView: view.fixedSize().padding(padding))
        host.sizingOptions = []
        setContentSize(CGSize(width: size.width + 2 * padding, height: size.height + 2 * padding))
        contentView = host
        let fitting = host.fittingSize
        return CGSize(width: fitting.width - 2 * padding, height: fitting.height - 2 * padding)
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
