import Foundation
import Testing
@testable import HexpertCore

struct AnnotationTests {
    private func target(_ label: String, frame: CGRect? = nil) -> AnnotationNote.Target {
        AnnotationNote.Target(app: "Store", window: "Checkout", role: "button", label: label, frame: frame)
    }

    private func line(_ text: String, _ startMs: Int, _ endMs: Int) -> TranscriptLine {
        TranscriptLine(source: .microphone, startMs: startMs, endMs: endMs, text: text)
    }

    private func stroke(_ startMs: Int, _ endMs: Int, over label: String) -> AnnotationNote.Stroke {
        AnnotationNote.Stroke(
            points: [.init(atMs: startMs, position: .init(x: 10, y: 10)), .init(atMs: endMs, position: .init(x: 90, y: 50))],
            targets: [target(label)])
    }

    @Test func `each sentence goes to what the pointer rested on while it was said`() {
        var recording = AnnotationNote.Recording()
        recording.durationMs = 8_000
        recording.sightings = [
            .init(atMs: 0, target: target("Save")), .init(atMs: 2_600, target: target("Cancel")),
            .init(atMs: 2_800, target: target("Total")), .init(atMs: 6_000, target: target("Pay")),
        ]
        recording.clicks = [.init(atMs: 6_500, target: target("")), .init(atMs: 7_000, target: target("Pay"))]
        recording.lines = AnnotationNote.sentences(in: line("Move this left. This price is wrong.", 1_000, 5_000))
        let notes = AnnotationNote.notes(from: recording)

        #expect(notes.map(\.target?.label) == ["Save", "Total", "Pay"])
        #expect(notes.map(\.said) == ["Move this left.", "This price is wrong.", ""])
        #expect(notes.map(\.clicked) == [false, false, true])
    }

    @Test func `a sentence about two things names both but not what the pointer passed over`() {
        var recording = AnnotationNote.Recording()
        recording.durationMs = 6_000
        recording.sightings = [
            .init(atMs: 0, target: target("Cancel")), .init(atMs: 2_500, target: target("Total")), .init(atMs: 2_700, target: target("Pay")),
        ]
        recording.clicks = [.init(atMs: 2_000, target: target("Cancel"))]
        recording.lines = [line("These two look the same.", 500, 4_500)]
        let notes = AnnotationNote.notes(from: recording)

        #expect(notes.map(\.target?.label) == ["Cancel"])
        #expect(notes.first?.others.map(\.label) == ["Pay"])
        #expect(notes.first?.clicked == true)
    }

    @Test func `nothing is named over an app Hexpert may not look at`() {
        var recording = AnnotationNote.Recording()
        recording.durationMs = 3_000
        recording.sightings = [.init(atMs: 0, target: target("Save")), .init(atMs: 1_000, target: nil)]
        recording.clicks = [.init(atMs: 1_500, target: nil)]
        recording.lines = [line("This one.", 2_000, 2_900)]

        #expect(AnnotationNote.notes(from: recording).map(\.target) == [nil])
    }

    @Test func `a drawing belongs to the words around it, over whatever the pointer rested on`() {
        var recording = AnnotationNote.Recording()
        recording.durationMs = 20_000
        recording.sightings = [.init(atMs: 0, target: target("Save"))]
        recording.pointer = [.init(atMs: 0, position: .init(x: 400, y: 400)), .init(atMs: 5_000, position: .init(x: 95, y: 55))]
        recording.strokes = [stroke(5_000, 6_000, over: "Total"), stroke(15_000, 15_500, over: "Footer")]
        recording.lines = [
            line("Rename this.", 1_000, 2_000), line("This gap is too big.", 6_800, 8_000), line("Make it half.", 8_400, 9_000),
        ]
        let notes = AnnotationNote.notes(from: recording)

        #expect(notes.map(\.target?.label) == ["Save", "Total", "Footer"])
        #expect(notes.map(\.said) == ["Rename this.", "This gap is too big. Make it half.", ""])
        #expect(notes.map(\.strokes.count) == [0, 1, 1])
        #expect(notes[1].frameMs == 6_000)
    }

    @Test func `a drawing names what it surrounds, or only the window when it marks part of something`() {
        let small = target("Total", frame: CGRect(x: 100, y: 100, width: 60, height: 20))
        let large = target("Order", frame: CGRect(x: 0, y: 0, width: 900, height: 700))
        let circle = CGRect(x: 90, y: 90, width: 90, height: 40)

        #expect(AnnotationNote.marked(by: circle, among: [large, small, small]) == [small])
        #expect(AnnotationNote.marked(by: circle, among: [large]).map(\.name) == ["Checkout"])
        #expect(AnnotationNote.marked(by: circle, among: []).isEmpty)
    }

    @Test func `a picture leaves out the rest of the display`() {
        let display = CGRect(x: 1_000, y: 0, width: 1_600, height: 1_000)
        func view(_ frame: CGRect) -> CGRect? {
            var recording = AnnotationNote.Recording()
            recording.durationMs = 3_000
            recording.sightings = [.init(atMs: 0, target: target("Pay", frame: frame))]
            recording.lines = [line("Make this bigger.", 500, 2_500)]
            return AnnotationNote.notes(from: recording).first?.view(in: display)
        }

        #expect(view(CGRect(x: 1_700, y: 500, width: 100, height: 40)) == CGRect(x: 1_510, y: 370, width: 480, height: 300))
        #expect(view(CGRect(x: 1_010, y: 10, width: 100, height: 40)) == CGRect(x: 1_000, y: 0, width: 480, height: 300))
        #expect(view(display) == display)
    }

    @Test func `words after the microphone drops out keep their place in the recording`() {
        func sound(_ ms: Int, _ level: Float) -> [Float] { (0..<ms * 16).map { sin(Float($0) * 0.2) * level } }
        var narration = Narration()
        var transcript = Narration.Transcript()
        var lines: [TranscriptLine] = []
        func emit(_ phrase: Narration.Phrase) { lines += transcript.add("Phrase \(lines.count).", for: phrase) }
        narration.hear(sound(1_000, 0) + sound(1_000, 0.2) + sound(1_000, 0), at: 3_200, emit: emit)
        narration.hear(sound(1_000, 0.2), at: 9_200, emit: emit)
        narration.finish(emit: emit)

        #expect(lines.map(\.text) == ["Phrase 0.", "Phrase 1."])
        #expect(lines.map { ($0.startMs + 50) / 100 * 100 } == [1_200, 8_200])
    }
}
