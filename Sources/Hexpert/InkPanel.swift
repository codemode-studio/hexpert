import AppKit
import HexpertCore

/// Covers the recorded display to outline what the pointer rests on. Clicks pass through unless the user is drawing.
final class InkPanel: NSPanel {
    nonisolated static let color = CGColor(srgbRed: 1, green: 0.42, blue: 0.1, alpha: 1)

    private let canvas: InkCanvas
    private let area: CGRect
    private(set) var isDrawing = false

    /// `area` is in global screen points, measured from the top left like the points passed to `drew`.
    init(area: CGRect, hideFromSharing: Bool, clock: @escaping () -> Int, drew: @escaping ([AnnotationNote.Point]) -> Void) {
        self.area = area
        canvas = InkCanvas(clock: clock) { points in
            drew(points.map { .init(atMs: $0.atMs, position: CGPoint(x: $0.position.x + area.minX, y: $0.position.y + area.minY)) })
        }
        super.init(contentRect: .zero, styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: false)
        title = "Hexpert Annotation"
        isOpaque = false
        backgroundColor = .clear
        hasShadow = false
        hidesOnDeactivate = false
        ignoresMouseEvents = true
        level = .init(rawValue: NSWindow.Level.statusBar.rawValue + 1)
        collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .stationary, .ignoresCycle]
        sharingType = hideFromSharing ? .none : .readOnly
        contentView = canvas
        let height = NSScreen.screens.first?.frame.maxY ?? 0
        setFrame(CGRect(x: area.minX, y: height - area.maxY, width: area.width, height: area.height), display: true)
    }

    override var canBecomeKey: Bool { false }
    override var canBecomeMain: Bool { false }
    override func constrainFrameRect(_ frameRect: NSRect, to screen: NSScreen?) -> NSRect { frameRect }

    func outline(_ frame: CGRect?) {
        canvas.outline(frame.map { $0.offsetBy(dx: -area.minX, dy: -area.minY) })
    }

    func setDrawing(_ drawing: Bool, at pointer: CGPoint) {
        isDrawing = drawing || canvas.hasStroke
        if ignoresMouseEvents == isDrawing { ignoresMouseEvents = !isDrawing }
        canvas.tip(isDrawing ? CGPoint(x: pointer.x - area.minX, y: pointer.y - area.minY) : nil)
    }
}

private final class InkCanvas: NSView {
    private let clock: () -> Int
    private let drew: ([AnnotationNote.Point]) -> Void
    private let box = CALayer()
    private let dot = CALayer()
    private var stroke: (layer: CAShapeLayer, path: CGMutablePath, points: [AnnotationNote.Point])?

    var hasStroke: Bool { stroke != nil }

    init(clock: @escaping () -> Int, drew: @escaping ([AnnotationNote.Point]) -> Void) {
        self.clock = clock
        self.drew = drew
        super.init(frame: .zero)
        wantsLayer = true
        box.borderColor = InkPanel.color
        box.borderWidth = 2.5
        box.cornerRadius = 8
        box.cornerCurve = .continuous
        box.opacity = 0
        dot.backgroundColor = InkPanel.color
        dot.bounds.size = CGSize(width: 10, height: 10)
        dot.cornerRadius = 5
        dot.isHidden = true
        layer?.addSublayer(box)
        layer?.addSublayer(dot)
    }

    required init?(coder: NSCoder) { nil }

    override var isFlipped: Bool { true }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    func outline(_ frame: CGRect?) {
        if let frame { still { box.frame = frame.insetBy(dx: -4, dy: -4) } }
        CATransaction.begin()
        CATransaction.setAnimationDuration(0.12)
        box.opacity = frame == nil ? 0 : 1
        CATransaction.commit()
    }

    func tip(_ point: CGPoint?) {
        still {
            dot.isHidden = point == nil
            if let point { dot.position = point }
        }
    }

    override func mouseDown(with event: NSEvent) {
        let ink = CAShapeLayer()
        ink.strokeColor = InkPanel.color
        ink.fillColor = nil
        ink.lineWidth = 4
        ink.lineCap = .round
        ink.lineJoin = .round
        layer?.insertSublayer(ink, below: dot)
        let point = convert(event.locationInWindow, from: nil)
        let path = CGMutablePath()
        path.move(to: point)
        stroke = (ink, path, [.init(atMs: clock(), position: point)])
    }

    override func mouseDragged(with event: NSEvent) {
        guard let stroke else { return }
        let point = convert(event.locationInWindow, from: nil)
        stroke.path.addLine(to: point)
        self.stroke?.points.append(.init(atMs: clock(), position: point))
        still {
            stroke.layer.path = stroke.path.copy()
            dot.position = point
        }
    }

    override func mouseUp(with event: NSEvent) {
        guard let stroke else { return }
        self.stroke = nil
        let size = stroke.points.map(\.position).bounds.size
        guard max(size.width, size.height) > 8 else { return stroke.layer.removeFromSuperlayer() }
        drew(stroke.points)
        Task {
            try? await Task.sleep(for: .seconds(2.5))
            CATransaction.begin()
            CATransaction.setAnimationDuration(0.3)
            CATransaction.setCompletionBlock { stroke.layer.removeFromSuperlayer() }
            stroke.layer.opacity = 0
            CATransaction.commit()
        }
    }

    private func still(_ change: () -> Void) {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        change()
        CATransaction.commit()
    }
}
