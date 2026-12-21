import Foundation

package struct OverlayMessage {
    package let summary: String
    package let details: String?

    package init(_ text: String, isNotice: Bool = false) {
        var message = text.trimmingCharacters(in: .whitespacesAndNewlines)
        if isNotice {
            message = message.replacingOccurrences(
                of: #"\A(\S.{0,239}?)(?:[ \n]\1)+\z"#, with: "$1", options: .regularExpression)
        }
        let limit = 180
        let start = String(message.prefix(limit + 1))
        let lines = start.split(maxSplits: 4, omittingEmptySubsequences: false, whereSeparator: \.isNewline)
        guard start.count > limit || lines.count > 4 else {
            summary = message
            details = nil
            return
        }

        details = text
        let lead = lines.prefix(2).prefix { !$0.isEmpty }.joined(separator: "\n")
        var sentences: Substring?
        lead.enumerateSubstrings(in: lead.startIndex..., options: [.bySentences, .substringNotRequired]) { _, range, _, stop in
            let candidate = lead[..<range.upperBound]
            stop = sentences != nil || candidate.count > limit
            if candidate.count <= limit { sentences = candidate }
        }
        if let sentences {
            summary = sentences.trimmingCharacters(in: .whitespacesAndNewlines)
        } else {
            let prefix = lead.prefix(limit)
            summary = String(prefix[..<(prefix.lastIndex(where: \.isWhitespace) ?? prefix.endIndex)]) + "…"
        }
    }
}
