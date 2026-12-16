import Carbon.HIToolbox
import Testing

@testable import HexpertCore

struct TalkKeyTests {
    @Test func `each key registers the key code Carbon expects`() {
        let expected = ["A": kVK_ANSI_A, "D": kVK_ANSI_D, "M": kVK_ANSI_M, "O": kVK_ANSI_O, "5": kVK_ANSI_5, "0": kVK_ANSI_0,
                        "Space": kVK_Space, "F1": kVK_F1, "F5": kVK_F5, "F12": kVK_F12]
        for (key, code) in expected {
            #expect(TalkKey(key: key, modifiers: [.control])?.keyCode == code, "\(key)")
            #expect(TalkKey.key(forCode: code) == key)
        }
    }

    @Test func `a talk key needs control, option or command so typing never sets it off`() {
        #expect(TalkKey(key: "d", modifiers: [.option, .control]) == .standard)
        #expect(TalkKey(key: "D", modifiers: []) == nil)
        #expect(TalkKey(key: "F", modifiers: []) == nil)
        #expect(TalkKey(key: "D", modifiers: [.shift]) == nil)
        #expect(TalkKey(key: "F5", modifiers: [])?.symbols == ["F5"])
        #expect(TalkKey(key: "Tab", modifiers: [.control]) == nil)
    }
}
