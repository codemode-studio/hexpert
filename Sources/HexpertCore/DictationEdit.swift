import Foundation

/// A single insertion at an Accessibility selection, whose offsets are measured in UTF-16.
public struct DictationEdit: Sendable {
    public let insertion: String
    public let result: String
    public let caret: Int

    public init?(_ text: String, in value: String, selection: NSRange) {
        guard let range = Range(selection, in: value),
            range.lowerBound.samePosition(in: value) != nil, range.upperBound.samePosition(in: value) != nil
        else { return nil }
        var words = text
        if range.isEmpty {
            if Self.needsSpace(value[..<range.lowerBound].last, text.first) { words = " " + words }
            if Self.needsSpace(text.last, value[range.upperBound...].first) { words += " " }
        }
        insertion = words
        result = value.replacingCharacters(in: range, with: words)
        caret = selection.location + words.utf16.count
    }

    /// Where `text` sits right before the caret, or nil when the field no longer has exactly that text there.
    package static func range(of text: String, before selection: NSRange, in value: String) -> NSRange? {
        func plain(_ text: String) -> String { text.replacing("\u{a0}", with: " ") }
        let range = NSRange(location: selection.location - text.utf16.count, length: text.utf16.count)
        guard !text.isEmpty, selection.length == 0, range.location >= 0, let found = Range(range, in: value),
            plain(String(value[found])) == plain(text)
        else { return nil }
        return range
    }

    private static func needsSpace(_ left: Character?, _ right: Character?) -> Bool {
        guard let left, let right, right.isLetter || right.isNumber else { return false }
        return left.isLetter || left.isNumber || ".,?!:;)".contains(left)
    }
}

/// How dictated text is written: Hex's four styles, applied by `hexpert-decide`.
public enum DictationStyle: String, Codable, Sendable, CaseIterable {
    case polished, casual, notes, verbatim
}

/// Decides whether local dictation should paste into the active app or only copy to the clipboard.
public enum DictationDelivery: Equatable, Sendable {
    case paste(restoreClipboard: Bool)
    case copyOnly

    private static let textRoles: Set<String> = ["AXTextField", "AXTextArea", "AXComboBox", "AXSearchField", "AXWebArea"]
    private static let nonEditableRoles: Set<String> = [
        "AXButton", "AXCheckBox", "AXRadioButton", "AXPopUpButton", "AXMenuButton", "AXMenuItem",
        "AXTabButton", "AXSlider", "AXToolbar", "AXSplitter", "AXMenuBarItem", "AXDockItem", "AXLink", "AXImage",
    ]

    public static func decide(
        accessibilityGranted: Bool,
        bundleID: String?,
        isSelf: Bool,
        role: String?,
        subrole: String?,
        editable: Bool = false,
        enabled: Bool = true,
        requiresTextField: Bool = false
    ) -> Self {
        guard accessibilityGranted, enabled, subrole != "AXSecureTextField" else { return .copyOnly }
        let isText = editable || role.map(textRoles.contains) == true
        // A web page reports its whole area as text, with no text box selected.
        if requiresTextField && !editable && (!isText || role == "AXWebArea") { return .copyOnly }
        if isSelf && !isText { return .copyOnly }
        if bundleID == "com.apple.finder" && !isText { return .copyOnly }
        if !isText, let role, nonEditableRoles.contains(role) { return .copyOnly }
        return .paste(restoreClipboard: isText)
    }
}
