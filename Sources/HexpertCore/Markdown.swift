import Foundation

/// The block structure of a provider's Markdown reply. Inline formatting (bold, italics, code, links) stays in
/// each block's text for the view to render.
public enum MarkdownBlock: Equatable, Sendable {
    case paragraph(String)
    case heading(String)
    case bullet(String)
    case numbered(String, String)
    case code(String)

    public static func parse(_ markdown: String) -> [MarkdownBlock] {
        var blocks: [MarkdownBlock] = []
        var paragraph: [String] = []
        var code: [String]?

        func endParagraph() {
            if !paragraph.isEmpty { blocks.append(.paragraph(paragraph.joined(separator: " "))) }
            paragraph = []
        }

        for rawLine in markdown.split(separator: "\n", omittingEmptySubsequences: false) {
            let line = rawLine.trimmingCharacters(in: .whitespaces)
            if line.hasPrefix("```") {
                if let lines = code {
                    blocks.append(.code(lines.joined(separator: "\n")))
                    code = nil
                } else {
                    endParagraph()
                    code = []
                }
            } else if code != nil {
                code?.append(String(rawLine))
            } else if line.isEmpty {
                endParagraph()
            } else if let match = line.wholeMatch(of: /#{1,6}\s+(.+)/) {
                endParagraph()
                blocks.append(.heading(String(match.1)))
            } else if let match = line.wholeMatch(of: /[-*•]\s+(.+)/) {
                endParagraph()
                blocks.append(.bullet(String(match.1)))
            } else if let match = line.wholeMatch(of: /(\d+)[.)]\s+(.+)/) {
                endParagraph()
                blocks.append(.numbered(String(match.1), String(match.2)))
            } else {
                paragraph.append(line)
            }
        }
        endParagraph()
        if let code { blocks.append(.code(code.joined(separator: "\n"))) }
        return blocks
    }
}
