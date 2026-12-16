import Carbon.HIToolbox
import Foundation
import Testing

@testable import HexpertCore

struct TalkKeyTests {
    @Test func `each key registers the key code Carbon expects`() {
        let expected = ["A": kVK_ANSI_A, "D": kVK_ANSI_D, "M": kVK_ANSI_M, "O": kVK_ANSI_O, "5": kVK_ANSI_5, "0": kVK_ANSI_0,
                        "Space": kVK_Space, "F1": kVK_F1, "F5": kVK_F5, "F12": kVK_F12,
                        "Tab": kVK_Tab, "F19": kVK_F19, "/": kVK_ANSI_Slash, "Left": kVK_LeftArrow]
        for (key, code) in expected {
            #expect(TalkKey(key: key, modifiers: [.control])?.keyCode == code, "\(key)")
            #expect(TalkKey.key(forCode: code) == key)
        }
    }

    @Test func `Command Control is the same shortcut in either order`() throws {
        let shortcut = try #require(TalkKey(key: "Modifiers", modifiers: [.command, .control]))
        #expect(shortcut.symbols == ["⌃", "⌘"])
        var chord = ModifierChord(shortcut.modifiers)
        let changes = [[.control], [.command, .control], [.control, .command], [.command], [],
                       [.command], [.control, .command], [.control], []] as [[TalkKey.Modifier]]
        let transitions = changes.compactMap { chord.update($0) }
        #expect(transitions == [.pressed, .released, .pressed, .released])
        #expect(shortcut == TalkKey(key: "Modifiers", modifiers: [.control, .command]))
        #expect(TalkKey(key: "Modifiers", modifiers: []) == nil)
        #expect(try JSONDecoder().decode(TalkKey.self, from: JSONEncoder().encode(shortcut)) == shortcut)
    }

    @Test func `speech shortcuts support ordinary keys with optional modifiers`() throws {
        #expect(TalkKey(key: "d", modifiers: [.option, .control]) == .standard)
        #expect(TalkKey(key: "D", modifiers: [])?.symbols == ["D"])
        #expect(TalkKey(key: "D", modifiers: [.shift])?.symbols == ["⇧", "D"])
        #expect(TalkKey(key: "F5", modifiers: [])?.symbols == ["F5"])
        #expect(TalkKey(key: "Unknown", modifiers: []) == nil)
        for name in ["Tab", "Space", "F", "/"] {
            for modifiers: [TalkKey.Modifier] in [[], [.shift], [.command]] {
                let shortcut = try #require(TalkKey(key: name, modifiers: modifiers))
                #expect(try JSONDecoder().decode(TalkKey.self, from: JSONEncoder().encode(shortcut)) == shortcut)
            }
        }
    }
}
