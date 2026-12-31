import CoreGraphics
import Testing
@testable import HexpertCore

struct ScreenDetailTests {
    private let bounds = CGRect(x: 0, y: 0, width: 800, height: 600)
    private let home = CGRect(x: 440, y: 20, width: 340, height: 80)

    /// A plain 800 by 600 display with something to read in `busy`.
    private func display(busy: [CGRect]) -> ScreenDetail {
        var gray = [UInt8](repeating: 30, count: 400 * 300)
        for rect in busy {
            for y in Int(rect.minY / 2)..<Int(rect.maxY / 2) {
                for x in Int(rect.minX / 2)..<Int(rect.maxX / 2) where (x + y).isMultiple(of: 3) { gray[y * 400 + x] = 220 }
            }
        }
        return ScreenDetail(gray: gray, width: 400, height: 300, scale: 0.5)
    }

    @Test func `a reply stays put over an empty area and otherwise takes the nearest empty one`() throws {
        #expect(display(busy: []).place(for: home, home: home, in: bounds, avoiding: []) == nil)

        let covering = display(busy: [CGRect(x: 400, y: 0, width: 400, height: 200)])
        let place = try #require(covering.place(for: home, home: home, in: bounds, avoiding: []))
        #expect(covering.share(in: place) == 0 && bounds.contains(place))
        #expect(place.minY >= 200 && place.minY < 230 && place.minX > 400, "Just below the text, not across the screen")
        #expect(covering.place(for: place, home: home, in: bounds, avoiding: []) == nil, "It doesn't wander once it's clear")
    }

    @Test func `a reply already moved aside shifts a little instead of crossing the screen`() throws {
        let home = CGRect(x: 300, y: 20, width: 200, height: 80), current = CGRect(x: 560, y: 20, width: 200, height: 80)
        let middle = CGRect(x: 230, y: 0, width: 345, height: 600)
        let place = try #require(display(busy: [middle]).place(for: current, home: home, in: bounds, avoiding: []))
        #expect(place.minX > 575 && place.minX < 600, "The left side is empty and closer to home, but far from where the reply is")
    }

    @Test func `a reply never lands on the bubble or on one the user placed`() throws {
        let below = CGRect(x: 400, y: 200, width: 400, height: 150)
        let place = try #require(display(busy: [CGRect(x: 400, y: 0, width: 400, height: 200)])
            .place(for: home, home: home, in: bounds, avoiding: [below]))
        #expect(!place.intersects(below))
    }

    @Test func `with no empty area it moves only to cover much less`() {
        #expect(display(busy: [bounds]).place(for: home, home: home, in: bounds, avoiding: []) == nil)
    }
}
