import QuartzCore
import SwiftUI

/// The logo's hexagon, drawn in the app icon's coordinates.
struct HexBubble: Shape {
    nonisolated static let bounds = CGRect(x: 210, y: 184, width: 604, height: 652)

    nonisolated func path(in rect: CGRect) -> Path {
        var path = Path()
        func point(_ x: Double, _ y: Double) -> CGPoint { CGPoint(x: x, y: y) }
        path.move(to: point(512, 196))
        path.addCurve(to: point(546, 205), control1: point(524, 196), control2: point(536, 199))
        path.addLine(to: point(768, 333))
        path.addCurve(to: point(802, 392), control1: point(789, 345), control2: point(802, 367))
        path.addLine(to: point(802, 632))
        path.addCurve(to: point(768, 691), control1: point(802, 657), control2: point(789, 679))
        path.addLine(to: point(546, 819))
        path.addCurve(to: point(478, 819), control1: point(525, 831), control2: point(499, 831))
        path.addLine(to: point(256, 691))
        path.addCurve(to: point(222, 632), control1: point(235, 679), control2: point(222, 657))
        path.addLine(to: point(222, 392))
        path.addCurve(to: point(256, 333), control1: point(222, 367), control2: point(235, 345))
        path.addLine(to: point(478, 205))
        path.addCurve(to: point(512, 196), control1: point(488, 199), control2: point(500, 196))
        path.closeSubpath()
        return path.applying(Self.transform(to: rect))
    }

    nonisolated static func transform(to rect: CGRect) -> CGAffineTransform {
        CGAffineTransform(translationX: rect.minX, y: rect.minY)
            .scaledBy(x: rect.width / bounds.width, y: rect.height / bounds.height)
            .translatedBy(x: -bounds.minX, y: -bounds.minY)
    }
}

/// The colors a state gives the bubble: the two lights inside the glass, and the top and bottom of the bars.
private struct Tint: Equatable {
    var lights: [SIMD3<Double>]
    var bars: [SIMD3<Double>]

    static let off = Tint(0xCFDCF0, 0xD3D2EE, 0x93A4C2, 0x7D87B0)
    static let listening = Tint(0x7DE8FF, 0x8F7DFF, 0x2EB5EB, 0x6B54F0)
    static let hearing = Tint(0xFF8668, 0xFF4A78, 0xFF4632, 0xD4184C)
    static let busy = Tint(0x9B8CFF, 0xD07BFF, 0x7A4DFF, 0xB02FE6)
    static let ignoring = Tint(0xFFD584, 0xFFA550, 0xFFA12E, 0xE96A10)

    private init(_ colors: Int...) {
        let values = colors.map { SIMD3(Double($0 >> 16 & 255), Double($0 >> 8 & 255), Double($0 & 255)) / 255 }
        lights = Array(values[0...1])
        bars = Array(values[2...3])
    }

    func mixed(with other: Tint, by amount: Double) -> Tint {
        var mix = self
        for index in 0...1 {
            mix.lights[index] += (other.lights[index] - lights[index]) * amount
            mix.bars[index] += (other.bars[index] - bars[index]) * amount
        }
        return mix
    }
}

private extension Color {
    init(_ rgb: SIMD3<Double>, opacity: Double = 1) { self.init(red: rgb.x, green: rgb.y, blue: rgb.z, opacity: opacity) }
}

/// The logo as a piece of glass. Lights in the color of what Hexpert is doing flow inside it, faster the busier it is, and
/// hold still when it's off. Its three bars follow the voice while someone speaks: the low, middle and high parts of the
/// sound each move their own bar. While Hexpert ignores what it hears, they sink to dots and breathe.
struct BubbleWave: View, Animatable {
    static let size = CGSize(width: 38, height: 41)
    static let recording = Color(red: 1, green: 0.41, blue: 0.38)
    private static let bars = [180.0, 304, 180]
    /// The middle bar takes the low part of the voice, which carries most of it.
    private static let bands = [1, 0, 2]

    /// Whether the microphone is on, from 0 to 1.
    var listening: Double
    var speaking: Double
    var transcribing: Double
    /// Rocks the bubble while Hexpert works, from 0 to 1.
    var working: Double
    /// Sinks the bars to dots that slowly rise and fall, from 0 to 1.
    var resting: Double
    let voice: () -> SIMD3<Float>
    let reduceMotion: Bool
    @State private var swayStart = Date.now

    var animatableData: AnimatablePair<AnimatablePair<Double, Double>, AnimatablePair<Double, AnimatablePair<Double, Double>>> {
        get { .init(.init(listening, speaking), .init(transcribing, .init(working, resting))) }
        set {
            (listening, speaking) = (newValue.first.first, newValue.first.second)
            transcribing = newValue.second.first
            (working, resting) = (newValue.second.second.first, newValue.second.second.second)
        }
    }

    private var tint: Tint {
        Tint.off.mixed(with: .listening, by: listening)
            .mixed(with: .busy, by: max(transcribing, working))
            .mixed(with: .ignoring, by: resting)
            .mixed(with: .hearing, by: speaking)
    }

    /// Radians a second.
    private func speed(volume: Double) -> Double {
        var speed = 0.8 * listening
        speed += (3.6 - speed) * transcribing
        speed += (2.6 - speed) * working
        speed += (0.6 - speed) * resting
        return speed + (1.6 + volume * 3 - speed) * speaking
    }

    var body: some View {
        let paused = reduceMotion || (speaking == 0 && transcribing == 0 && working == 0)
        TimelineView(.animation(minimumInterval: 1.0 / 30, paused: paused)) { context in
            let time = context.date.timeIntervalSinceReferenceDate
            let voice = speaking > 0 && !reduceMotion ? self.voice() : .zero
            let swing = context.date.timeIntervalSince(swayStart) / 2.4 * 2 * .pi
            let volume = speaking * Double(voice.max())
            let tint = tint
            ZStack {
                HexBubble().fill(LinearGradient(
                    colors: [.white, Color(SIMD3(repeating: 1) + (tint.lights[1] - 1) * 0.22)],
                    startPoint: UnitPoint(x: 0.31, y: 0.02), endPoint: UnitPoint(x: 0.69, y: 0.99)))
                    .shadow(color: .black.opacity(0.16), radius: 1.5, y: 1)
                    .shadow(color: .black.opacity(0.28), radius: 6, y: 3)
                Lights(
                    tint: tint, volume: volume, speed: reduceMotion ? 0 : speed(volume: volume),
                    bars: bars(time: time, swing: swing, voice: voice), breathing: resting > 0 && !reduceMotion)
                Glass(edge: tint.bars[1]).equatable()
            }
            .rotationEffect(.degrees(4 * lean(at: swing)), anchor: .bottom)
        }
        .onChange(of: working > 0) { _, working in
            if working { swayStart = .now }
        }
        .frame(width: Self.size.width, height: Self.size.height)
    }

    private func lean(at swing: Double, lag: Double = 0) -> Double {
        reduceMotion ? 0 : working * sin(swing - lag * working)
    }

    private func bars(time: Double, swing: Double, voice: SIMD3<Float>) -> [Bar] {
        let sweep = time.truncatingRemainder(dividingBy: 0.86) / 0.86 * 1.8 - 0.32
        return Self.bars.enumerated().map { index, height in
            let loudness = pow(Double(voice[Self.bands[index]]), 2)
            let reach = 0.5 + loudness * (index == 1 ? 0.75 : 1.1)
            let awake = height * (1 + (reduceMotion ? 0 : speaking * (reach - 1)))
            let asleep = Bar.width + (reduceMotion ? 0.4 * Bar.breaths[index] : 0)
            let light = reduceMotion ? 0.4 : max(0, 1 - abs(sweep - Double(index) / 2) / 0.45)
            return Bar(
                x: (Double(index) - 1) * 116 + lean(at: swing, lag: 0.9 + Double(index) * 0.25) * 24,
                height: awake + resting * (asleep - awake), opacity: 1 - transcribing * 0.65 * (1 - light))
        }
    }
}

/// One of the three bars, in the app icon's coordinates.
private struct Bar {
    static let width = 62.0
    /// How much taller each bar grows with a breath.
    static let breaths = [70.0, 130, 70]

    var x: Double
    var height: Double
    var opacity: Double
}

/// The bars, and two lights circling behind them that grow with the voice. Core Animation turns the lights and breathes the
/// bars, so a bubble that listens or ignores all day doesn't redraw.
private struct Lights: NSViewRepresentable {
    let tint: Tint
    let volume: Double
    /// Radians a second.
    let speed: Double
    let bars: [Bar]
    let breathing: Bool

    func makeNSView(context: Context) -> LightsView { LightsView() }

    func updateNSView(_ view: LightsView, context: Context) {
        view.show(tint, volume: volume, bars: bars)
        view.turn(at: speed)
        view.breathe(breathing)
    }
}

private final class LightsView: NSView {
    private let wheel = CALayer()
    private let lights = [(angle: 3.95, radius: 360.0, opacity: 0.85), (angle: 0.86, radius: 430.0, opacity: 0.92)]
        .map { (layer: CAGradientLayer(), angle: $0.angle, radius: $0.radius, opacity: $0.opacity) }
    private let bars = Bar.breaths.map { _ in CAGradientLayer() }
    private let hexagon = CAShapeLayer()
    private var breathing = false
    private let scale = BubbleWave.size.width / HexBubble.bounds.width

    init() {
        let area = CGRect(origin: .zero, size: BubbleWave.size)
        super.init(frame: area)
        wantsLayer = true
        let glass = CALayer()
        glass.isGeometryFlipped = true
        glass.frame = area
        hexagon.path = HexBubble().path(in: area).cgPath
        glass.mask = hexagon
        wheel.position = CGPoint(x: area.midX, y: (513 - HexBubble.bounds.minY) * scale)
        for light in lights {
            light.layer.type = .radial
            light.layer.startPoint = CGPoint(x: 0.5, y: 0.5)
            light.layer.endPoint = CGPoint(x: 1, y: 1)
            light.layer.locations = [0, 0.45, 1]
            light.layer.bounds.size = CGSize(width: light.radius * 2 * scale, height: light.radius * 2 * scale)
            light.layer.position = CGPoint(x: cos(light.angle) * 275 * scale, y: sin(light.angle) * 275 * scale)
            wheel.addSublayer(light.layer)
        }
        glass.addSublayer(wheel)
        for bar in bars {
            bar.cornerRadius = Bar.width / 2 * scale
            glass.addSublayer(bar)
        }
        layer?.addSublayer(glass)
    }

    required init?(coder: NSCoder) { nil }

    override func hitTest(_ point: NSPoint) -> NSView? { nil }

    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        guard window != nil, wheel.animation(forKey: "turn") == nil else { return }
        let turn = CABasicAnimation(keyPath: "transform.rotation.z")
        turn.byValue = 2 * Double.pi
        turn.duration = 2 * .pi
        turn.repeatCount = .infinity
        turn.isRemovedOnCompletion = false
        turn.preferredFrameRateRange = CAFrameRateRange(minimum: 15, maximum: 30, preferred: 30)
        wheel.add(turn, forKey: "turn")
    }

    override func viewDidChangeBackingProperties() {
        super.viewDidChangeBackingProperties()
        hexagon.contentsScale = window?.backingScaleFactor ?? 2
    }

    func show(_ tint: Tint, volume: Double, bars shown: [Bar]) {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        for (light, color) in zip(lights, tint.lights) {
            let opacity = light.opacity + (1 - light.opacity) * volume
            light.layer.colors = [opacity, opacity * 0.6, 0].map { (alpha: Double) in
                CGColor(srgbRed: color.x, green: color.y, blue: color.z, alpha: alpha)
            }
            light.layer.transform = CATransform3DMakeScale(1 + volume * 0.4, 1 + volume * 0.4, 1)
        }
        for (layer, bar) in zip(bars, shown) {
            let height = bar.height * scale
            layer.bounds.size = CGSize(width: Bar.width * scale, height: height)
            layer.position = CGPoint(x: wheel.position.x + bar.x * scale, y: wheel.position.y)
            layer.colors = tint.bars.map { CGColor(srgbRed: $0.x, green: $0.y, blue: $0.z, alpha: 1) }
            layer.startPoint = CGPoint(x: 0.5, y: 0.5 - 9 / height)
            layer.endPoint = CGPoint(x: 0.5, y: 0.5 + 9 / height)
            layer.opacity = Float(bar.opacity)
        }
        CATransaction.commit()
    }

    func breathe(_ breathing: Bool) {
        guard breathing != self.breathing else { return }
        self.breathing = breathing
        for (index, bar) in bars.enumerated() {
            let breath = CABasicAnimation(keyPath: "bounds.size.height")
            breath.isAdditive = true
            if breathing {
                breath.fromValue = 0
                breath.toValue = Bar.breaths[index] * scale
                breath.duration = 2.1
                breath.beginTime = bar.convertTime(CACurrentMediaTime(), from: nil) + 0.5 * Double(index)
                breath.timingFunction = CAMediaTimingFunction(name: .easeInEaseOut)
                breath.autoreverses = true
                breath.repeatCount = .infinity
                breath.isRemovedOnCompletion = false
                breath.preferredFrameRateRange = CAFrameRateRange(minimum: 15, maximum: 30, preferred: 30)
            } else {
                breath.fromValue = (bar.presentation()?.bounds.height ?? bar.bounds.height) - bar.bounds.height
                breath.toValue = 0
                breath.duration = 0.3
                breath.timingFunction = CAMediaTimingFunction(name: .easeOut)
            }
            bar.add(breath, forKey: "breath")
        }
    }

    /// Changes speed from wherever the lights are, so they never jump.
    func turn(at speed: Double) {
        let speed = Float((speed * 10).rounded() / 10)
        guard speed != wheel.speed else { return }
        let now = CACurrentMediaTime()
        wheel.timeOffset = wheel.convertTime(now, from: nil) - now * Double(speed)
        wheel.speed = speed
    }
}

/// What lies over the lights: the bright rim, the shine and the outline.
private struct Glass: View, Equatable {
    let edge: SIMD3<Double>

    var body: some View {
        Canvas { graphics, size in
            var graphics = graphics
            graphics.concatenate(HexBubble.transform(to: CGRect(origin: .zero, size: size)))
            let hexagon = HexBubble().path(in: HexBubble.bounds)
            var glass = graphics
            glass.clip(to: hexagon)
            for width in [70.0, 46, 26, 12] {
                glass.stroke(hexagon, with: .color(.white.opacity(0.29)), lineWidth: width)
            }
            var shine = Path()
            shine.move(to: CGPoint(x: 276, y: 436))
            shine.addLine(to: CGPoint(x: 276, y: 404))
            shine.addCurve(to: CGPoint(x: 304, y: 358), control1: CGPoint(x: 276, y: 382), control2: CGPoint(x: 286, y: 368))
            shine.addLine(to: CGPoint(x: 470, y: 262))
            glass.stroke(shine, with: .color(.white.opacity(0.95)), style: StrokeStyle(lineWidth: 22, lineCap: .round))
            graphics.stroke(hexagon, with: .color(Color(edge, opacity: 0.45)), lineWidth: 10)
        }
    }
}
