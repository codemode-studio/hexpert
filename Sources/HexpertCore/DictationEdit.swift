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

    private static func needsSpace(_ left: Character?, _ right: Character?) -> Bool {
        guard let left, let right, right.isLetter || right.isNumber else { return false }
        return left.isLetter || left.isNumber || ".,?!:;)".contains(left)
    }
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
        if requiresTextField && !isText { return .copyOnly }
        if isSelf && !isText { return .copyOnly }
        if bundleID == "com.apple.finder" && !isText { return .copyOnly }
        if !isText, let role, nonEditableRoles.contains(role) { return .copyOnly }
        return .paste(restoreClipboard: isText)
    }
}
