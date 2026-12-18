import Foundation

public struct PrivateText: Sendable {
    public enum Part: Equatable, Sendable {
        case plain(String)
        case hidden(String)
    }

    public let parts: [Part]

    public var masked: String {
        parts.map { part in
            switch part {
            case .plain(let value): value
            case .hidden: "••••"
            }
        }.joined()
    }

    private static let patterns: [NSRegularExpression]? = {
        let rules = [
            #"\b(?:sk-|pk_live_|rk_live_|github_pat_|gh[pousr]_|xox[baprs]-|AKIA|AIza)[\w-]{8,}"#,
            #"\b(?:bearer|api[ _-]?key|access[ _-]?token|token|password|senha|secret)["']?[\s:=]+["']?[^\s,;"']+"#,
            #"\b(?:otp|pin|code|código|passcode)\b(?:\s+(?:is|é))?[\s:#-]+\d(?:[ -]?\d){3,7}\b"#,
            #"(?<!\d)(?:\d{3}\.?\d{3}\.?\d{3}-?\d{2}|\d{2}\.?\d{3}\.?\d{3}/?\d{4}-?\d{2})(?!\d)"#,
            #"(?<!\d)(?:\d[ \u00a0-]?){12,18}\d(?!\d)"#,
            #"(?<!\w)(?:\+\d{1,3}[ .-]?)?(?:\(\d{2,4}\)[ .-]?|\d{2,4}[ .-]?)?\d{3,5}[ -]?\d{4}\b"#,
            #"[^\s<>(),;:@]{1,64}@[\p{L}\d.-]+\.[\p{L}]{2,}"#,
        ]
        do {
            let detector = try NSDataDetector(types: NSTextCheckingResult.CheckingType.phoneNumber.rawValue
                | NSTextCheckingResult.CheckingType.link.rawValue | NSTextCheckingResult.CheckingType.address.rawValue)
            return [detector] + (try rules.map { try NSRegularExpression(pattern: $0, options: .caseInsensitive) })
        } catch {
            return nil
        }
    }()

    public init(_ text: String) {
        guard let patterns = Self.patterns else {
            parts = [.hidden(text)]
            return
        }
        let range = NSRange(text.startIndex..., in: text)
        let matches = patterns.flatMap { $0.matches(in: text, range: range) }
            .compactMap { Range($0.range, in: text) }
            .sorted { $0.lowerBound < $1.lowerBound }
        var merged: [Range<String.Index>] = []
        for match in matches {
            if let last = merged.last, last.upperBound >= match.lowerBound {
                merged[merged.count - 1] = last.lowerBound..<max(last.upperBound, match.upperBound)
            } else {
                merged.append(match)
            }
        }
        var result: [Part] = []
        var cursor = text.startIndex
        for match in merged {
            if cursor < match.lowerBound { result.append(.plain(String(text[cursor..<match.lowerBound]))) }
            result.append(.hidden(String(text[match])))
            cursor = match.upperBound
        }
        if cursor < text.endIndex { result.append(.plain(String(text[cursor...]))) }
        parts = result
    }
}
