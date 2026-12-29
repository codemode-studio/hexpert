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

/// How far the lights have circled. It adds up as time passes, so they change speed without jumping.
private final class Flow {
    private var angle = 0.0
    private var last: Date?

    func angle(at date: Date, speed: Double) -> Double {
        if let last { angle += min(0.1, max(0, date.timeIntervalSince(last))) * speed }
        last = date
        return angle
    }
}

/// The logo as a piece of glass. Lights in the color of what Hexpert is doing flow inside it, faster the busier it is, and
/// hold still when it's off. Its three bars follow the voice while someone
/// speaks: the low, middle and high parts of the sound each move their own bar. While Hexpert ignores what it hears, they
/// sink to dots and breathe.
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
    @State private var flow = Flow()
    @State private var swayStart = Date.now
    @State private var restStart = Date.now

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
        let still = reduceMotion || (listening == 0 && speaking == 0 && transcribing == 0 && working == 0 && resting == 0)
        let calm = speaking == 0 && transcribing == 0 && working == 0
        TimelineView(.animation(minimumInterval: calm ? 1.0 / 20 : 1.0 / 30, paused: still)) { context in
            let time = context.date.timeIntervalSinceReferenceDate
            let voice = speaking > 0 && !reduceMotion ? self.voice() : .zero
            let swing = context.date.timeIntervalSince(swayStart) / 2.4 * 2 * .pi
            let breath = context.date.timeIntervalSince(restStart) / 4.2 * 2 * .pi
            let volume = speaking * Double(voice.max())
            let angle = flow.angle(at: context.date, speed: still ? 0 : speed(volume: volume))
            let tint = tint
            ZStack {
                HexBubble().fill(.white)
                    .shadow(color: .black.opacity(0.16), radius: 1.5, y: 1)
                    .shadow(color: .black.opacity(0.28), radius: 6, y: 3)
                Glass(tint: tint, volume: volume, angle: angle).equatable()
                Canvas { graphics, size in
                    drawBars(in: &graphics, size: size, tint: tint, time: time, swing: swing, breath: breath, voice: voice)
                }
            }
            .rotationEffect(.degrees(4 * lean(at: swing)), anchor: .bottom)
        }
        .onChange(of: working > 0) { _, working in
            if working { swayStart = .now }
        }
        .onChange(of: resting > 0) { _, resting in
            if resting { restStart = .now }
        }
        .frame(width: Self.size.width, height: Self.size.height)
    }

    private func lean(at swing: Double, lag: Double = 0) -> Double {
        reduceMotion ? 0 : working * sin(swing - lag * working)
    }

    private func drawBars(
        in graphics: inout GraphicsContext, size: CGSize, tint: Tint, time: Double, swing: Double, breath: Double, voice: SIMD3<Float>
    ) {
        let scale = size.width / HexBubble.bounds.width
        let center = CGPoint(x: size.width / 2, y: (513 - HexBubble.bounds.minY) * scale)
        let gradient = Gradient(colors: tint.bars.map { Color($0) })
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
        }
    }
}

/// White glass with two lights circling behind it, brighter along its edges. The lights grow with the voice.
private struct Glass: View, Equatable {
    let tint: Tint
    let volume: Double
    let angle: Double

    var body: some View {
        Canvas { graphics, size in draw(in: graphics, size: size) }
    }

    private func draw(in graphics: GraphicsContext, size: CGSize) {
        var graphics = graphics
        graphics.concatenate(HexBubble.transform(to: CGRect(origin: .zero, size: size)))
        let hexagon = HexBubble().path(in: HexBubble.bounds)
        var glass = graphics
        glass.clip(to: hexagon)
        glass.fill(hexagon, with: .linearGradient(
            Gradient(colors: [.white, Color(SIMD3(repeating: 1) + (tint.lights[1] - 1) * 0.22)]),
            startPoint: CGPoint(x: 400, y: 196), endPoint: CGPoint(x: 624, y: 831)))
        for light in [
            (color: tint.lights[1], start: 0.86, radius: 430 + volume * 160, opacity: 0.92 + volume * 0.08),
            (color: tint.lights[0], start: 3.95 + 0.5 * sin(angle * 0.6), radius: 360 + volume * 150, opacity: 0.85 + volume * 0.15),
        ] {
            let center = CGPoint(x: 512 + cos(angle + light.start) * 275, y: 513 + sin(angle + light.start) * 275)
            glass.fill(hexagon, with: .radialGradient(
                Gradient(stops: [
                    .init(color: Color(light.color, opacity: light.opacity), location: 0),
                    .init(color: Color(light.color, opacity: light.opacity * 0.6), location: 0.45),
                    .init(color: Color(light.color, opacity: 0), location: 1),
                ]),
                center: center, startRadius: 0, endRadius: light.radius))
        }
        for width in [70.0, 46, 26, 12] {
            glass.stroke(hexagon, with: .color(.white.opacity(0.29)), lineWidth: width)
        }
        var shine = Path()
        shine.move(to: CGPoint(x: 276, y: 436))
        shine.addLine(to: CGPoint(x: 276, y: 404))
        shine.addCurve(to: CGPoint(x: 304, y: 358), control1: CGPoint(x: 276, y: 382), control2: CGPoint(x: 286, y: 368))
        shine.addLine(to: CGPoint(x: 470, y: 262))
        glass.stroke(shine, with: .color(.white.opacity(0.95)), style: StrokeStyle(lineWidth: 22, lineCap: .round))
        graphics.stroke(hexagon, with: .color(Color(tint.bars[1], opacity: 0.45)), lineWidth: 10)
    }
}
