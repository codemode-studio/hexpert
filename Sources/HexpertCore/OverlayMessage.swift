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
        let (limit, maxLines) = isNotice ? (180, 4) : (480, 12)
        let start = String(message.prefix(limit + 1))
        let lines = start.split(maxSplits: maxLines, omittingEmptySubsequences: false, whereSeparator: \.isNewline)
        guard start.count > limit || lines.count > maxLines else {
            summary = message
            details = nil
            return
        }

        details = text
        let lead = lines.prefix(2).prefix { !$0.isEmpty }
        if lead.contains(where: Self.introducesMore) {
            let visible = lines.prefix(maxLines).joined(separator: "\n")
            summary = lines.count > maxLines ? visible.trimmingCharacters(in: .whitespacesAndNewlines) : Self.cut(visible, to: limit)
        } else {
            summary = Self.outcome(of: lead.joined(separator: "\n"))
        }
    }

    private static func introducesMore(_ line: Substring) -> Bool {
        line.last { !$0.isWhitespace && $0 != "*" && $0 != "_" }.map { ":：".contains($0) } ?? false
    }

    private static func outcome(of lead: String) -> String {
        let limit = 180
        var sentences: Substring?
        lead.enumerateSubstrings(in: lead.startIndex..., options: [.bySentences, .substringNotRequired]) { _, range, _, stop in
            let candidate = lead[..<range.upperBound]
            stop = sentences != nil || candidate.count > limit
            if candidate.count <= limit { sentences = candidate }
        }
        return sentences?.trimmingCharacters(in: .whitespacesAndNewlines) ?? cut(lead, to: limit)
    }

    private static func cut(_ text: String, to limit: Int) -> String {
        let prefix = text.prefix(limit)
        return prefix[..<(prefix.lastIndex(where: \.isWhitespace) ?? prefix.endIndex)].trimmingCharacters(in: .whitespacesAndNewlines) + "…"
    }

    /// How long a finished response stays visible before hiding itself while the user isn't hovering or typing.
    package static func autoDismissDelay(for text: String, needsAttention: Bool = false) -> Duration {
        let words = text.split(whereSeparator: \.isWhitespace).count
        let minimum = needsAttention ? 12 : 8
        return .seconds(min(16, max(minimum, 6 + words / 4)))
    }
}
