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
