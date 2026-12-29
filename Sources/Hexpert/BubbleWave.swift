import SwiftUI

/// The logo's hexagonal speech bubble, drawn in the app icon's coordinates.
struct HexBubble: Shape {
    nonisolated static let bounds = CGRect(x: 210, y: 184, width: 604, height: 684)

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
        path.addLine(to: point(420, 786))
        path.addLine(to: point(282, 852))
        path.addCurve(to: point(259, 835), control1: point(270, 858), control2: point(257, 848))
        path.addLine(to: point(276, 723))
        path.addLine(to: point(256, 711))
        path.addCurve(to: point(222, 652), control1: point(235, 699), control2: point(222, 677))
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

/// The logo as a piece of glass. Its three bars turn red and follow the voice while someone speaks: the low, middle and
/// high parts of the sound each move their own bar. While Hexpert ignores what it hears, they sink to dots
/// and breathe, and the glow turns orange.
struct BubbleWave: View, Animatable {
    static let size = CGSize(width: 38, height: 43)
    static let recording = Color(red: 1, green: 0.41, blue: 0.38)
    private static let ignoring = Color(red: 1, green: 0.6, blue: 0.12)
    private static let bars = [180.0, 304, 180]
    /// The middle bar takes the low part of the voice, which carries most of it.
    private static let bands = [1, 0, 2]

    /// Whether the microphone is on, from 0 to 1.
    var listening: Double
    var speaking: Double
    var transcribing: Double
    /// Rocks the bubble from its tail while Hexpert works, from 0 to 1.
    var swaying: Double
    /// Sinks the bars to dots that slowly rise and fall, from 0 to 1.
    var resting: Double
    let voice: () -> SIMD3<Float>
    let reduceMotion: Bool
    @State private var swayStart = Date.now
    @State private var restStart = Date.now

    var animatableData: AnimatablePair<AnimatablePair<Double, Double>, AnimatablePair<Double, AnimatablePair<Double, Double>>> {
        get { .init(.init(listening, speaking), .init(transcribing, .init(swaying, resting))) }
        set {
            (listening, speaking) = (newValue.first.first, newValue.first.second)
            transcribing = newValue.second.first
            (swaying, resting) = (newValue.second.second.first, newValue.second.second.second)
        }
    }

    var body: some View {
        TimelineView(.animation(minimumInterval: 1.0 / 30, paused: reduceMotion || (speaking == 0 && transcribing == 0 && swaying == 0 && resting == 0))) { context in
            let time = context.date.timeIntervalSinceReferenceDate
            let voice = speaking > 0 && !reduceMotion ? self.voice() : .zero
            let volume = Double(voice.max())
            let swing = context.date.timeIntervalSince(swayStart) / 2.4 * 2 * .pi
            let breath = context.date.timeIntervalSince(restStart) / 4.2 * 2 * .pi
            let drift = reduceMotion ? 0 : max(speaking, transcribing)
            ZStack {
                HexBubble().fill(Self.recording.mix(with: Self.ignoring, by: resting))
                    .blur(radius: 6 + volume * 6)
                    .scaleEffect(1.04 + volume * 0.16)
                    .opacity(max(0.7 * listening, speaking * (0.6 + volume * 0.4)))
                HexBubble().fill(.white)
                    .shadow(color: .black.opacity(0.4), radius: 5, y: 5)
                Glass(drift: drift, time: drift == 0 ? 0 : time).equatable()
                Canvas { graphics, size in
                    drawBars(in: &graphics, size: size, time: time, swing: swing, breath: breath, voice: voice)
                }
            }
            .rotationEffect(.degrees(4 * lean(at: swing)), anchor: UnitPoint(x: 0.5, y: 0.95))
        }
        .onChange(of: swaying > 0) { _, swaying in
            if swaying { swayStart = .now }
        }
        .onChange(of: resting > 0) { _, resting in
            if resting { restStart = .now }
        }
        .frame(width: Self.size.width, height: Self.size.height)
    }

    private func lean(at swing: Double, lag: Double = 0) -> Double {
        swaying * sin(swing - lag * swaying)
    }

    private func drawBars(
        in graphics: inout GraphicsContext, size: CGSize, time: Double, swing: Double, breath: Double, voice: SIMD3<Float>
    ) {
        let scale = size.width / HexBubble.bounds.width
        let center = CGPoint(x: size.width / 2, y: (512 - HexBubble.bounds.minY) * scale)
        let gradient = Gradient(colors: [Color(red: 0.18, green: 0.71, blue: 0.92), Color(red: 0.42, green: 0.33, blue: 0.94)])
        let sweep = time.truncatingRemainder(dividingBy: 0.86) / 0.86 * 1.8 - 0.32
        for (index, height) in Self.bars.enumerated() {
            let loudness = pow(Double(voice[Self.bands[index]]), 2)
            let reach = 0.5 + loudness * (index == 1 ? 0.75 : 1.1)
            let awake = height * (1 + (reduceMotion ? 0 : speaking * (reach - 1)))
            let rise = reduceMotion ? 0.4 : 0.5 - 0.5 * cos(breath - Double(index) * 0.75)
            let asleep = 62 + rise * (index == 1 ? 130 : 70)
            let tall = (awake + resting * (asleep - awake)) * scale
            let width = 62 * scale
            let trail = lean(at: swing, lag: 0.9 + Double(index) * 0.25) * 24
            let x = center.x + ((Double(index) - 1) * 116 + trail) * scale
            let bar = Path(
                roundedRect: CGRect(x: x - width / 2, y: center.y - tall / 2, width: width, height: tall), cornerRadius: width / 2)
            let light = reduceMotion ? 0.4 : max(0, 1 - abs(sweep - Double(index) / 2) / 0.45)
            graphics.opacity = 1 - transcribing * 0.65 * (1 - light)
            graphics.fill(bar, with: .linearGradient(
                gradient, startPoint: CGPoint(x: x, y: center.y - 9), endPoint: CGPoint(x: x, y: center.y + 9)))
            graphics.fill(bar, with: .color(Self.recording.opacity(speaking)))
        }
    }
}

/// Cyan and violet light inside the bubble, lit along its edges.
private struct Glass: View, Equatable {
    let drift: Double
    let time: Double

    var body: some View {
        Canvas { graphics, size in draw(in: graphics, size: size) }
    }

    private func draw(in graphics: GraphicsContext, size: CGSize) {
        let logo = HexBubble.transform(to: CGRect(origin: .zero, size: size))
        let scale = size.width / HexBubble.bounds.width
        let bubble = HexBubble().path(in: CGRect(origin: .zero, size: size))
        var glass = graphics
        glass.clip(to: bubble)
        glass.fill(bubble, with: .radialGradient(
            Gradient(stops: [
                .init(color: .white, location: 0),
                .init(color: Color(red: 0.92, green: 0.95, blue: 1), location: 0.6),
                .init(color: Color(red: 0.81, green: 0.83, blue: 1), location: 1),
            ]),
            center: CGPoint(x: size.width * 0.4, y: size.height * 0.34), startRadius: 0, endRadius: size.height * 0.85))
        glass.drawLayer { light in
            light.addFilter(.blur(radius: 52 * scale))
            for (index, glow) in [
                (CGRect(x: 420, y: 550, width: 460, height: 300), Color(red: 0.55, green: 0.48, blue: 1).opacity(0.55)),
                (CGRect(x: 190, y: 200, width: 380, height: 240), Color(red: 0.49, green: 0.91, blue: 1).opacity(0.5)),
            ].enumerated() {
                let phase = Double(index) * 2
                let moved = glow.0.offsetBy(dx: sin(time * 3.2 + phase) * 50 * drift, dy: cos(time * 2.6 + phase) * 38 * drift)
                light.fill(Path(ellipseIn: moved).applying(logo), with: .color(glow.1))
            }
        }
        glass.drawLayer { edge in
            edge.addFilter(.blur(radius: 22 * scale))
            edge.stroke(bubble, with: .color(.white.opacity(0.95)), lineWidth: 46 * scale)
        }
        var shine = Path()
        shine.move(to: CGPoint(x: 276, y: 436))
        shine.addLine(to: CGPoint(x: 276, y: 404))
        shine.addCurve(to: CGPoint(x: 304, y: 358), control1: CGPoint(x: 276, y: 382), control2: CGPoint(x: 286, y: 368))
        shine.addLine(to: CGPoint(x: 470, y: 262))
        glass.drawLayer { highlight in
            highlight.addFilter(.blur(radius: 5 * scale))
            highlight.stroke(
                shine.applying(logo), with: .color(.white.opacity(0.95)), style: StrokeStyle(lineWidth: 24 * scale, lineCap: .round))
        }
        graphics.stroke(bubble, with: .color(Color(red: 0.44, green: 0.53, blue: 0.85).opacity(0.38)), lineWidth: 12 * scale)
    }
}
