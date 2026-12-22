import Foundation
import Testing

@testable import HexpertCore

struct DictationEditTests {
    @Test func `successive dictations separate words without duplicating spaces or moving punctuation`() {
        for (left, right) in [("First.", ""), ("First. ", ""), ("", "Third."), ("First. ", "Third.")] {
            let edit = DictationEdit("Second.", in: left + right, selection: NSRange(location: left.utf16.count, length: 0))
            let words = [left.trimmingCharacters(in: .whitespaces), "Second.", right].filter { !$0.isEmpty }
            #expect(edit?.result == words.joined(separator: " "))
        }
        #expect(DictationEdit("ready", in: "Are you ?", selection: NSRange(location: 8, length: 0))?.result == "Are you ready?")
    }

    @Test func `replacing a selection preserves surrounding text and places the caret after the new words`() throws {
        let original = "🌎 Review it today."
        let edit = try #require(DictationEdit("this 🎉", in: original, selection: NSRange(location: 10, length: 2)))
        #expect(edit.insertion == "this 🎉")
        #expect(edit.result == "🌎 Review this 🎉 today.")
        #expect(edit.caret == "🌎 Review this 🎉".utf16.count)
        #expect(DictationEdit("test", in: original, selection: NSRange(location: 1, length: 0)) == nil)
        #expect(DictationEdit("test", in: original, selection: NSRange(location: 25, length: 0)) == nil)
    }

    @Test func `dictation pastes into active apps and terminals, restores clipboard on text inputs, and copies only on password fields or Finder`() {
        #expect(DictationDelivery.decide(
            accessibilityGranted: false, bundleID: "com.apple.TextEdit", isSelf: false, role: "AXTextArea", subrole: nil
        ) == .copyOnly)
        #expect(DictationDelivery.decide(
            accessibilityGranted: true, bundleID: "com.apple.Safari", isSelf: false, role: "AXTextField", subrole: "AXSecureTextField"
        ) == .copyOnly)
        #expect(DictationDelivery.decide(
            accessibilityGranted: true, bundleID: "com.apple.finder", isSelf: false, role: "AXOutline", subrole: nil
        ) == .copyOnly)
        #expect(DictationDelivery.decide(
            accessibilityGranted: true, bundleID: "com.apple.finder", isSelf: false, role: "AXTextField", subrole: nil
        ) == .paste(restoreClipboard: true))
        #expect(DictationDelivery.decide(
            accessibilityGranted: true, bundleID: "dev.donnes.hexpert", isSelf: true, role: "AXWindow", subrole: nil
        ) == .copyOnly)
        #expect(DictationDelivery.decide(
            accessibilityGranted: true, bundleID: "com.apple.Safari", isSelf: false, role: "AXButton", subrole: nil
        ) == .copyOnly)
        // Electron / Tiptap / browsers / terminals with AXTextArea or AXWebArea paste and restore clipboard.
        #expect(DictationDelivery.decide(
            accessibilityGranted: true, bundleID: "com.t3code.app", isSelf: false, role: "AXTextArea", subrole: nil
        ) == .paste(restoreClipboard: true))
        #expect(DictationDelivery.decide(
            accessibilityGranted: true, bundleID: "com.google.Chrome", isSelf: false, role: "AXWebArea", subrole: nil
        ) == .paste(restoreClipboard: true))
        // GPU terminals or uninitialized Electron trees still paste, keeping clipboard as safety net.
        #expect(DictationDelivery.decide(
            accessibilityGranted: true, bundleID: "com.mitchellh.ghostty", isSelf: false, role: "AXGroup", subrole: nil
        ) == .paste(restoreClipboard: false))
        #expect(DictationDelivery.decide(
            accessibilityGranted: true, bundleID: "dev.zed.Zed", isSelf: false, role: nil, subrole: nil
        ) == .paste(restoreClipboard: false))
    }

    @Test func `voice dictation pastes only into a confirmed text field and otherwise leaves the words on the clipboard`() {
        for role in [nil, "AXGroup", "AXWindow", "AXWebArea"] as [String?] {
            #expect(DictationDelivery.decide(
                accessibilityGranted: true, bundleID: "com.t3tools.t3code", isSelf: false, role: role, subrole: nil, requiresTextField: true
            ) == .copyOnly)
        }
        #expect(DictationDelivery.decide(
            accessibilityGranted: true, bundleID: "com.t3tools.t3code", isSelf: false, role: "AXGroup", subrole: nil, editable: true,
            requiresTextField: true
        ) == .paste(restoreClipboard: true))
    }

    @Test func `only words Hexpert dictated, still right before the cursor, can be erased`() {
        let value = "Note: use a toggle.\u{a0}Save right away. 👍 Later"
        let dictated = "Save right away. 👍"
        let end = ("Note: use a toggle.\u{a0}" + dictated).utf16.count
        let range = DictationEdit.range(of: " " + dictated, before: NSRange(location: end, length: 0), in: value)
        #expect(range == NSRange(location: 19, length: end - 19))
        #expect(DictationEdit.range(of: dictated, before: NSRange(location: value.utf16.count, length: 0), in: value) == nil)
        #expect(DictationEdit.range(of: dictated, before: NSRange(location: end, length: 2), in: value) == nil)
        #expect(DictationEdit.range(of: dictated, before: NSRange(location: 3, length: 0), in: value) == nil)
    }
}
