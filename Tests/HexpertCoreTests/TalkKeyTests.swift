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

    @Test func `Command Control works in either order for hold and toggle without misfiring on key combos`() throws {
        let shortcut = try #require(TalkKey(key: "Modifiers", modifiers: [.command, .control]))
        #expect(shortcut.symbols == ["⌃", "⌘"])
        #expect(!shortcut.replacesTyping)
        #expect(TalkKey(key: "Modifiers", modifiers: [.command])?.replacesTyping == true)
        #expect(shortcut == TalkKey(key: "Modifiers", modifiers: [.control, .command]))
        #expect(TalkKey(key: "Modifiers", modifiers: []) == nil)
        #expect(try JSONDecoder().decode(TalkKey.self, from: JSONEncoder().encode(shortcut)) == shortcut)

        // Hold mode: either press order fires pressed then released.
        var hold = ModifierChord(shortcut.modifiers)
        let holdSteps: [[TalkKey.Modifier]] = [[.control], [.command, .control], [.control, .command], [.command], [],
                                               [.command], [.control, .command], [.control], []]
        #expect(holdSteps.compactMap { hold.update($0, mode: .hold) } == [.pressed, .released, .pressed, .released])

        // Hold mode: pressing another key (e.g. ⌃⌘F or ⌃⌘Space) cancels immediately instead of finishing dictation.
        #expect(hold.update([.control], mode: .hold) == nil)
        #expect(hold.update([.control, .command], mode: .hold) == .pressed)
        #expect(hold.keyPressed(mode: .hold) == .cancelled)
        #expect(hold.update([.control], mode: .hold) == nil)
        #expect(hold.update([], mode: .hold) == nil)

        // Hold mode: adding an extra modifier (e.g. ⌃⌘⇧4) cancels instead of releasing.
        #expect(hold.update([.control, .command], mode: .hold) == .pressed)
        #expect(hold.update([.control, .command, .shift], mode: .hold) == .cancelled)
        #expect(hold.update([.control, .command], mode: .hold) == nil)
        #expect(hold.update([], mode: .hold) == nil)

        // Toggle mode: fires on clean release only, never when another key or extra modifier intervenes.
        var toggle = ModifierChord(shortcut.modifiers)
        #expect(toggle.update([.control], mode: .toggle) == nil)
        #expect(toggle.update([.control, .command], mode: .toggle) == nil)
        #expect(toggle.update([.control], mode: .toggle) == .toggled)
        #expect(toggle.update([], mode: .toggle) == nil)

        #expect(toggle.update([.command], mode: .toggle) == nil)
        #expect(toggle.update([.control, .command], mode: .toggle) == nil)
        #expect(toggle.keyPressed(mode: .toggle) == nil)
        #expect(toggle.update([.command], mode: .toggle) == nil)
        #expect(toggle.update([], mode: .toggle) == nil)

        #expect(toggle.update([.control, .command], mode: .toggle) == nil)
        #expect(toggle.update([.control, .command, .shift], mode: .toggle) == nil)
        #expect(toggle.update([.control, .command], mode: .toggle) == nil)
        #expect(toggle.update([], mode: .toggle) == nil)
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
