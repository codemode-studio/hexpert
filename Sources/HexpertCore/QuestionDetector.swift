import Foundation

// Ported from Earpiece's server/lib/detect.js (MIT, github.com/AllanLotta/earpiece): cheap local rules that
// decide whether the end of what the other side said might be a question or request aimed at the user.

public struct DetectedQuestion: Sendable, Equatable {
    /// The question as the rules read it: the sentence that asks plus the one before it, unless that one is an
    /// earlier question.
    public let question: String
    public let reasons: [String]
}

public enum QuestionDetector {
    public static func analyze(_ text: String, myNames: [String] = []) -> DetectedQuestion? {
        let clean = text
            .replacing("\u{2019}", with: "'")
            .split(whereSeparator: \.isWhitespace)
            .joined(separator: " ")
        guard !clean.isEmpty, !clean.contains(Patterns.backchannel) else { return nil }

        let all = sentences(clean)
        let questionIndex = all.indices.reversed().prefix(3).first { all[$0].hasSuffix("?") }
        let focus: [String] =
            if let questionIndex {
                questionIndex > 0 && !all[questionIndex - 1].hasSuffix("?")
                    ? [all[questionIndex - 1], all[questionIndex]] : [all[questionIndex]]
            } else {
                Array(all.suffix(2))
            }
        let focusText = focus.joined(separator: " ")

        let end = questionIndex ?? all.count - 1
        let nearText = all[max(0, end - 3)...end].joined(separator: " ")
        let nearWords = Set(words(nearText))
        let named = myNames.contains { name in
            let parts = words(name)
            return !parts.isEmpty && parts.allSatisfy(nearWords.contains)
        }

        let hasQuestionMark = questionIndex != nil
        let interrogative = focus.contains { $0.contains(Patterns.interrogativeEN) || $0.contains(Patterns.interrogativePT) }
        let request = focusText.contains(Patterns.request)
        let directed = named || focusText.contains(Patterns.directed)
        let group = focusText.contains(Patterns.group)

        var score = 0
        var reasons: [String] = []
        if hasQuestionMark { score += 2; reasons.append("question_mark") }
        if interrogative { score += 1; reasons.append("interrogative") }
        if request { score += 2; reasons.append("request") }
        if named { score += 3; reasons.append("named") } else if directed { score += 1; reasons.append("you") }
        if group { score += 1; reasons.append("group") }
        if clean.split(separator: " ").count < 3, !named { score -= 2 }

        let audioCheck = !named && focusText.contains(Patterns.audioCheck)
        let tagQuestion = !named && !focusText.contains(Patterns.directed)
            && (clean.contains(Patterns.tagQuestion) || focus.contains { $0.contains(Patterns.tagQuestion) })

        let asks = hasQuestionMark || interrogative || request
        guard asks, !audioCheck, !tagQuestion, named || directed || hasQuestionMark || group, score >= 2 else { return nil }
        return DetectedQuestion(question: focusText.count > 8 ? focusText : clean, reasons: reasons)
    }

    static func sentences(_ text: String) -> [String] {
        var result: [String] = []
        var current = ""
        var previousEndsSentence = false
        for character in text {
            if previousEndsSentence, character.isWhitespace {
                result.append(current.trimmingCharacters(in: .whitespaces))
                current = ""
            }
            current.append(character)
            previousEndsSentence = ".?!".contains(character)
        }
        let last = current.trimmingCharacters(in: .whitespaces)
        if !last.isEmpty { result.append(last) }
        return result.filter { !$0.isEmpty }
    }

    static func words(_ text: String) -> [String] {
        text.lowercased()
            .folding(options: .diacriticInsensitive, locale: nil)
            .split { !$0.isLetter && !$0.isNumber }
            .map(String.init)
    }
}

/// Picks when to ask the agents: after Hex writes new lines from the other side whose tail reads as a question
/// that wasn't already answered in the last few minutes.
public struct QuestionTrigger: Sendable {
    public var myNames: [String]
    private var recent: [(tokens: Set<String>, at: Date)] = []
    private var lastFired: Date?

    private let dedupeWindow: TimeInterval = 600
    private let dedupeSimilarity = 0.6
    private let minimumGap: TimeInterval = 4

    public init(myNames: [String]) {
        self.myNames = myNames
    }

    public mutating func evaluate(transcript: [TranscriptLine], newLines: [TranscriptLine], now: Date) -> DetectedQuestion? {
        guard newLines.contains(where: { $0.source == .system }) else { return nil }
        if let lastFired, now.timeIntervalSince(lastFired) < minimumGap { return nil }
        guard let question = QuestionDetector.analyze(Self.recentWindow(transcript), myNames: myNames) else { return nil }

        let window = dedupeWindow
        recent.removeAll { now.timeIntervalSince($0.at) > window }
        let tokens = Set(QuestionDetector.words(question.question))
        guard !recent.contains(where: { Self.jaccard($0.tokens, tokens) >= dedupeSimilarity }) else { return nil }
        recent.append((tokens, now))
        lastFired = now
        return question
    }

    /// The end of what the other side said: the last line, plus earlier ones until there's enough to read a
    /// question in context. Hex writes short fragments, so a question often spans several lines.
    public static func recentWindow(_ transcript: [TranscriptLine], minWords: Int = 30, minSentences: Int = 4, maxLines: Int = 6) -> String {
        var window: [String] = []
        for line in transcript.reversed() where line.source == .system {
            window.insert(line.text, at: 0)
            let text = window.joined(separator: " ")
            let enough = text.split(separator: " ").count >= minWords && QuestionDetector.sentences(text).count >= minSentences
            if enough || window.count >= maxLines { break }
        }
        return window.joined(separator: " ")
    }

    static func jaccard(_ a: Set<String>, _ b: Set<String>) -> Double {
        let union = a.union(b).count
        return union == 0 ? 0 : Double(a.intersection(b).count) / Double(union)
    }
}

private enum Patterns {
    static var backchannel: Regex<Substring> { /^(?:ok(?:ay)?|yeah|yes|yep|yup|no|nope|right|cool|sure|got it|sounds good|makes sense|nice|great|perfect|awesome|absolutely|exactly|thanks?(?: you)?|thank you|uh+|um+|hmm+|mhm+|mm+(?:[- ]?hmm+)?|uh[- ]?huh|ah+|oh+|bye|see you|beleza|certo|isso|t[aá]|legal|show|valeu|obrigad[oa]|total|perfeito|exato)(?:[\s,.!]+(?:ok(?:ay)?|yeah|right|cool|sure|thanks|bye|everyone|guys|absolutely|exactly|beleza|certo|isso))*[.!?]*$/.ignoresCase() }
    static var interrogativeEN: Regex<Substring> { /^(?:(?:so|and|but|okay|ok|also|then|um|uh|hey|quick one,?) )*(?:what|what's|whats|how|how's|why|when|where|who|which|can|could|would|will|do|does|did|is|are|was|were|should|shall|have|has|any|anything|isn't|aren't|don't|didn't|won't|wouldn't)\b/.ignoresCase() }
    static var interrogativePT: Regex<Substring> { /^(?:(?:e|então|entao|tipo|olha) )*(?:o que|que|qual|quais|como|por que|porque|pq|quando|onde|quem|quanto|pode|podes|consegue|vai|voc[eê]|vc|tu|tem|t[aá]|já|ja)\b/.ignoresCase() }
    static var directed: Regex<Substring> { /\byou\b|\byour\b|\byourself\b|\bvoc[eê]\b|\bvc\b|\bteu\b|\btua\b|\bseu\b|\bsua\b/.ignoresCase() }
    static var request: Regex<Substring> { /\b(?:can|could|would|will) you\b|\bwhat do you think\b|\bwalk (?:me|us) through\b|\btell (?:me|us)\b|\bany (?:thoughts|ideas|concerns|questions|updates?|objections)\b|\bhow about you\b|\blet (?:me|us) know\b|\bwhat(?:'s| is) your (?:take|view|opinion|plan|estimate)\b|\byour (?:take|thoughts|opinion)\b|\bwhat would you\b|\bhow would you\b|\bdo you (?:have|want|mind|know)\b|\b(?:i'?d like|i would like|i want|i need|we need|we'd like|i'?d love) you to\b|\byou(?:'ll| will) (?:need to|have to)\b|\bo que (?:voc[eê]|vc) acha\b|\b(?:pode|consegue) (?:me |nos )?(?:falar|explicar|contar|pegar|ver)\b|\bme (?:conta|fala|explica)\b/.ignoresCase() }
    static var group: Regex<Substring> { /\b(?:anyone|anybody|everyone|everybody|guys|folks|team|alguém|alguem|pessoal|galera)\b/.ignoresCase() }
    static var audioCheck: Regex<Substring> { /\b(?:can|could) (?:you|everyone|everybody|you all|y'all|you guys) (?:all )?(?:hear|see) (?:me|my screen)\b|\bam i (?:on )?muted?\b|\bis my (?:audio|mic|screen) (?:ok|okay|working)\b|\b(?:voc[eê]s?|t[aá]) (?:me )?(?:ouvindo|vendo)\b/.ignoresCase() }
    static var tagQuestion: Regex<Substring> { /[,?]\s*(?:right|huh|no|eh|ok|okay|n[eé]|certo)\s*[?.!]*\s*$/.ignoresCase() }
}
