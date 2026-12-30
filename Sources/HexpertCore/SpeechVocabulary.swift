import Foundation

/// A name or word to spell a certain way, and what the speech model tends to write instead.
public struct SpeechVocabularyEntry: Codable, Sendable, Equatable {
    public var term: String
    public var soundsLike: [String]

    public init(term: String, soundsLike: [String] = []) {
        self.term = term
        self.soundsLike = soundsLike
    }

    public init(from decoder: any Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        term = try container.decode(String.self, forKey: .term)
        soundsLike = try container.decodeIfPresent([String].self, forKey: .soundsLike) ?? []
    }
}

extension ConfigStore {
    private static let mostWords = 100

    /// Adds a name to the user's own words, which Settings shows and lets them remove. Returns false when it's already there.
    func learnWord(_ raw: String) throws -> Bool {
        let word = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard (3...40).contains(word.count), word.split(separator: " ").count <= 3, word.first?.isUppercase == true || word.dropFirst().contains(where: \.isUppercase),
            word.allSatisfy({ $0.isLetter || $0.isNumber || " -'’".contains($0) })
        else { throw ToolError("Pass one name as it is written, without a handle, address or number.") }
        var config = try load()
        guard !config.vocabulary.contains(where: { $0.term.caseInsensitiveCompare(word) == .orderedSame }) else { return false }
        guard config.vocabulary.count < Self.mostWords else { throw ToolError("The word list is full.") }
        config.vocabulary.append(SpeechVocabularyEntry(term: word))
        try save(config)
        return true
    }
}

public struct LearnedAppAlias: Codable, Sendable, Equatable {
    public let spoken: String
    public let appID: String
    public let appName: String

    public init(spoken: String, appID: String, appName: String) {
        self.spoken = spoken
        self.appID = appID
        self.appName = appName
    }
}

/// Keeps Hex's embedded speech engine seeded with the user's own words, the Mac's distinctive app names, any existing
/// Hex vocabulary, and pronunciation aliases learned automatically when the user confirms a "Did you mean?" prompt.
public struct SpeechVocabularyStore: Sendable {
    public let engineFolder: URL
    public let hexSettingsURL: URL?

    public var aliasesURL: URL { engineFolder.appending(path: "learned-aliases.json") }
    public var engineSettingsURL: URL { engineFolder.appending(path: "settings.json") }

    public init(engineFolder: URL, hexSettingsURL: URL? = nil) {
        self.engineFolder = engineFolder
        self.hexSettingsURL = hexSettingsURL
    }

    public func loadAliases() -> [LearnedAppAlias] {
        guard let data = try? Data(contentsOf: aliasesURL) else { return [] }
        return (try? JSONDecoder().decode([LearnedAppAlias].self, from: data)) ?? []
    }

    @discardableResult
    public func recordAlias(spoken: String, appID: String, appName: String) -> [LearnedAppAlias] {
        var existing = loadAliases()
        let trimmed = spoken.trimmingCharacters(in: .whitespacesAndNewlines)
        let baseName = Self.baseAppName(appName)
        guard trimmed.count >= 3, !baseName.isEmpty else { return existing }

        let key = trimmed.lowercased()
        existing.removeAll { $0.spoken.lowercased() == key }
        existing.append(LearnedAppAlias(spoken: trimmed, appID: appID, appName: baseName))
        if existing.count > 200 {
            existing = Array(existing.suffix(200))
        }
        try? FileManager.default.createDirectory(at: engineFolder, withIntermediateDirectories: true)
        if let data = try? JSONEncoder().encode(existing) {
            try? data.write(to: aliasesURL, options: .atomic)
        }
        return existing
    }

    public func loadHexVocabulary() -> [SpeechVocabularyEntry] {
        guard let hexSettingsURL,
            let data = try? Data(contentsOf: hexSettingsURL),
            let root = try? JSONValue.decode(data),
            let entries = root["vocabulary"]?.arrayValue
        else { return [] }
        return entries.compactMap { entry in
            if let plain = entry.stringValue?.trimmingCharacters(in: .whitespacesAndNewlines), !plain.isEmpty {
                return SpeechVocabularyEntry(term: plain, soundsLike: [])
            }
            guard let term = entry["term"]?.stringValue?.trimmingCharacters(in: .whitespacesAndNewlines),
                !term.isEmpty
            else { return nil }
            let soundsLike = (entry["sounds_like"]?.arrayValue ?? [])
                .compactMap(\.stringValue)
                .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
                .filter { !$0.isEmpty }
            return SpeechVocabularyEntry(term: term, soundsLike: soundsLike)
        }
    }

    /// Writes `settings.json` for `hex service --embedded` so Parakeet biases toward the user's words, apps,
    /// distinctive open window titles, and learned terms. Returns whether the file changed.
    @discardableResult public func syncEngineSettings(
        own: [SpeechVocabularyEntry] = [], apps: [DecisionApp], aliases: [LearnedAppAlias]? = nil, windowTitles: [String] = []
    ) -> Bool {
        let learned = aliases ?? loadAliases()
        let hexEntries = loadHexVocabulary()
        let windowTerms = Self.extractWindowTerms(from: windowTitles)
        let merged = Self.mergeVocabulary(own: own, learned: learned, hexEntries: hexEntries, apps: apps, windowTerms: windowTerms)

        let saved = engineSettings
        var object = saved
        object["vocabulary"] = .array(merged.map { entry in
            [
                "term": .string(entry.term),
                "sounds_like": .array(entry.soundsLike.map(JSONValue.string)),
            ]
        })
        if object["vocabulary_boost"] == nil {
            object["vocabulary_boost"] = .string("normal")
        }
        // Speech models that take no vocabulary still get the "sounds like" spellings corrected.
        var labs: [String: JSONValue] = if case .object(let existing) = object["labs"] { existing } else { [:] }
        if labs["vocabulary_spellings"] == nil { labs["vocabulary_spellings"] = true }
        object["labs"] = .object(labs)
        guard object != saved, let data = try? JSONEncoder().encode(JSONValue.object(object)) else { return false }
        try? FileManager.default.createDirectory(at: engineFolder, withIntermediateDirectories: true)
        return (try? data.write(to: engineSettingsURL, options: .atomic)) != nil
    }

    private var engineSettings: [String: JSONValue] {
        guard let data = try? Data(contentsOf: engineSettingsURL), case .object(let saved) = try? JSONValue.decode(data)
        else { return [:] }
        return saved
    }

    /// The words the engine expects besides the user's own.
    public func automaticTerms(besides own: [SpeechVocabularyEntry]) -> [String] {
        let listed = Set(own.map { $0.term.lowercased() })
        return (engineSettings["vocabulary"]?.arrayValue ?? []).compactMap { $0["term"]?.stringValue }
            .filter { !listed.contains($0.lowercased()) }
    }

    public static func baseAppName(_ name: String) -> String {
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let open = trimmed.firstIndex(of: "("), trimmed.hasSuffix(")") else { return trimmed }
        let suffix = trimmed[trimmed.index(after: open)..<trimmed.index(before: trimmed.endIndex)]
            .trimmingCharacters(in: .whitespacesAndNewlines)
            .lowercased()
        let channels: Set<String> = ["nightly", "alpha", "beta", "dev", "canary", "preview", "insider", "insiders", "next"]
        if channels.contains(suffix) {
            let head = trimmed[..<open].trimmingCharacters(in: .whitespacesAndNewlines)
            if !head.isEmpty { return head }
        }
        return trimmed
    }

    public static func attachAliases(_ aliases: [LearnedAppAlias], to apps: [DecisionApp]) -> [DecisionApp] {
        guard !aliases.isEmpty else { return apps }
        let presentIDs = Set(apps.map(\.id))
        var baseNameCounts: [String: Int] = [:]
        for app in apps {
            baseNameCounts[baseAppName(app.name).lowercased(), default: 0] += 1
        }
        var byID: [String: [String]] = [:]
        var byUniqueBaseName: [String: [String]] = [:]
        for alias in aliases {
            if presentIDs.contains(alias.appID) {
                byID[alias.appID, default: []].append(alias.spoken)
            } else {
                let baseKey = baseAppName(alias.appName).lowercased()
                if baseNameCounts[baseKey] == 1 {
                    byUniqueBaseName[baseKey, default: []].append(alias.spoken)
                }
            }
        }
        return apps.map { app in
            var combined = app.aliases
            var seen = Set(combined.map { $0.lowercased() })
            let extra = (byID[app.id] ?? []) + (byUniqueBaseName[baseAppName(app.name).lowercased()] ?? [])
            for spoken in extra where seen.insert(spoken.lowercased()).inserted {
                combined.append(spoken)
            }
            if combined == app.aliases { return app }
            return DecisionApp(id: app.id, name: app.name, running: app.running, background: app.background, aliases: combined)
        }
    }

    /// Filters out common everyday English nouns (mostly stock macOS apps) and background helper processes
    /// so normal dictation isn't over-biased.
    public static func shouldIncludeAppTerm(_ baseName: String) -> Bool {
        let trimmed = baseName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard trimmed.count >= 3, trimmed.count <= 48 else { return false }
        let lower = trimmed.lowercased()
        if commonGenericAppNames.contains(lower) { return false }
        if lower.contains(" helper") || lower.hasSuffix("agent") || lower.hasSuffix("updater")
            || lower.hasSuffix("daemon") || lower.hasSuffix("authwarn") || lower.hasSuffix("xpc")
        {
            return false
        }
        return true
    }

    /// Extracts distinctive single-word product/brand names from open non-protected window titles
    /// (such as "Excalidraw" from "Excalidraw Whiteboard") without capturing digits, URLs, or common words.
    public static func extractWindowTerms(from titles: [String], maxTerms: Int = 24) -> [String] {
        var result: [String] = []
        var seen: Set<String> = []
        for title in titles {
            let trimmed = title.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !trimmed.isEmpty else { continue }
            for rawToken in trimmed.split(whereSeparator: { !$0.isLetter && !$0.isNumber && $0 != "-" && $0 != "." && $0 != "@" }) {
                let token = String(rawToken)
                guard token.count >= 5, token.count <= 24,
                    token.allSatisfy(\.isLetter),
                    let first = token.first, first.isUppercase,
                    token.dropFirst().contains(where: \.isLowercase)
                else { continue }
                let lower = token.lowercased()
                guard !commonGenericAppNames.contains(lower), !commonWindowTitleWords.contains(lower) else { continue }
                if seen.insert(lower).inserted {
                    result.append(token)
                    if result.count >= maxTerms { return result }
                }
            }
        }
        return result
    }

    public static func mergeVocabulary(
        own: [SpeechVocabularyEntry] = [],
        learned: [LearnedAppAlias],
        hexEntries: [SpeechVocabularyEntry],
        apps: [DecisionApp],
        windowTerms: [String] = [],
        maxEntries: Int = 120
    ) -> [SpeechVocabularyEntry] {
        var result: [SpeechVocabularyEntry] = []
        var indexByTerm: [String: Int] = [:]

        func upsert(term rawTerm: String, soundsLike: [String]) {
            let term = rawTerm.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !term.isEmpty else { return }
            let key = term.lowercased()
            let cleanSounds = soundsLike
                .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
                .filter { !$0.isEmpty && $0.caseInsensitiveCompare(term) != .orderedSame }
            if let idx = indexByTerm[key] {
                var seen = Set(result[idx].soundsLike.map { $0.lowercased() })
                for s in cleanSounds where seen.insert(s.lowercased()).inserted {
                    result[idx].soundsLike.append(s)
                }
            } else {
                guard result.count < maxEntries else { return }
                var seen: Set<String> = []
                let deduped = cleanSounds.filter { seen.insert($0.lowercased()).inserted }
                indexByTerm[key] = result.count
                result.append(SpeechVocabularyEntry(term: term, soundsLike: deduped))
            }
        }

        // 1. The user's own words, then auto-learned pronunciation aliases.
        for entry in own {
            upsert(term: entry.term, soundsLike: entry.soundsLike)
        }
        for alias in learned {
            upsert(term: baseAppName(alias.appName), soundsLike: [alias.spoken])
        }
        // 2. Existing user vocabulary from Hex (read-only import).
        for entry in hexEntries {
            upsert(term: entry.term, soundsLike: entry.soundsLike)
        }
        // 3. Running apps first, then distinctive open window titles, then installed apps.
        for app in apps where app.running && !(app.background && app.id.hasPrefix("com.apple.")) {
            let base = baseAppName(app.name)
            if shouldIncludeAppTerm(base) { upsert(term: base, soundsLike: []) }
        }
        for term in windowTerms where shouldIncludeAppTerm(term) {
            upsert(term: term, soundsLike: [])
        }
        for app in apps where !app.running && !(app.background && app.id.hasPrefix("com.apple.")) {
            let base = baseAppName(app.name)
            if shouldIncludeAppTerm(base) { upsert(term: base, soundsLike: []) }
        }
        return result
    }

    private static let commonWindowTitleWords: Set<String> = [
        "about", "account", "action", "actions", "active", "admin", "alert", "alerts", "board", "branch",
        "browser", "build", "channel", "check", "checks", "client", "close", "coding", "comment", "comments",
        "config", "create", "current", "dashboard", "debug", "default", "design", "desktop", "details",
        "device", "devices", "direct", "display", "document", "documents", "download", "downloads", "draft",
        "drafts", "editor", "email", "emails", "empty", "error", "errors", "event", "events", "feature",
        "features", "files", "filter", "focus", "folder", "folders", "general", "guide", "history", "inbox",
        "index", "input", "install", "issue", "issues", "items", "launch", "latest", "library", "links",
        "lists", "little", "local", "login", "meeting", "meetings", "message", "modal", "models", "monitor",
        "monthly", "nightly", "notes", "notice", "online", "options", "order", "output", "overview", "pages",
        "panel", "patch", "people", "personal", "phone", "photo", "photos", "plans", "player", "portal",
        "preview", "private", "profile", "project", "projects", "prompt", "prompts", "public", "pull", "queue",
        "quick", "readiness", "reading", "recent", "record", "release", "remote", "reply", "report", "reports",
        "request", "requests", "result", "results", "resume", "review", "reviews", "rules", "running", "saved",
        "screen", "script", "search", "section", "security", "select", "server", "session", "sessions", "setting",
        "share", "shared", "sheet", "sheets", "shift", "short", "sidebar", "signin", "signup", "slide", "slides",
        "source", "space", "spaces", "speech", "stage", "start", "state", "status", "steps", "store", "stream",
        "studio", "style", "summary", "support", "switch", "system", "table", "tables", "target", "tasks",
        "teams", "template", "testing", "tests", "theme", "thread", "threads", "ticket", "tickets", "title",
        "today", "toggle", "tools", "topic", "total", "track", "untitled", "update", "updates", "upload",
        "usage", "users", "value", "values", "version", "video", "videos", "views", "voice", "watch", "website",
        "weekly", "welcome", "whiteboard", "window", "windows", "worker", "workflow", "working", "workspace",
        "write",
    ]

    private static let commonGenericAppNames: Set<String> = [
        "activity monitor", "app store", "audio midi setup", "automator", "bluetooth file exchange",
        "books", "calculator", "calendar", "chess", "clock", "colorsync utility", "console", "contacts",
        "dictionary", "digital color meter", "disk utility", "facetime", "find my", "finder", "font book",
        "freeform", "games", "grapher", "home", "image capture", "image playground", "journal",
        "keychain access", "launchpad", "mail", "maps", "messages", "migration assistant", "mission control",
        "music", "news", "notes", "passwords", "phone", "photo booth", "photos", "podcasts", "preview",
        "print center", "quicktime player", "reminders", "screenshot", "script editor", "settings",
        "shortcuts", "siri", "stickies", "stocks", "system information", "system settings", "terminal",
        "textedit", "time machine", "tips", "tv", "utilities", "voice memos", "weather",
    ]
}

/// Interactive "Did you mean <App>?" confirmation shown when a spoken app name is a close phonetic match.
public struct AppConfirmation: Sendable, Equatable {
    public enum Intent: String, Sendable, Equatable {
        case open
        case quit
    }

    public enum Reply: Sendable, Equatable {
        case confirmed(DecisionApp)
        case declined
        case unrelated
    }

    public let intent: Intent
    public let force: Bool
    public let spoken: String
    public let candidates: [DecisionApp]

    public init(intent: Intent, force: Bool, spoken: String, candidates: [DecisionApp]) {
        self.intent = intent
        self.force = force
        self.spoken = spoken
        self.candidates = candidates
    }

    package static let quitHexpert = AppConfirmation(intent: .quit, force: false, spoken: "", candidates: [.hexpert])

    public func displayName(for app: DecisionApp) -> String {
        let base = SpeechVocabularyStore.baseAppName(app.name)
        let sameBase = candidates.filter { SpeechVocabularyStore.baseAppName($0.name).caseInsensitiveCompare(base) == .orderedSame }.count
        if sameBase <= 1 { return base }
        let sameFull = candidates.filter { $0.name.caseInsensitiveCompare(app.name) == .orderedSame }.count
        if sameFull <= 1 { return app.name }
        let suffix = app.id.split(separator: ".").last.map(String.init) ?? app.id
        let sameSuffix = candidates.filter {
            $0.name.caseInsensitiveCompare(app.name) == .orderedSame
                && ($0.id.split(separator: ".").last.map(String.init) ?? $0.id).caseInsensitiveCompare(suffix) == .orderedSame
        }.count
        return sameSuffix <= 1 ? "\(app.name) (\(suffix))" : "\(app.name) (\(app.id))"
    }

    public var userQuestion: UserQuestion {
        if self == .quitHexpert { return UserQuestion(question: "Quit Hexpert?", choices: ["Quit"]) }
        let verb = intent == .quit ? "Stop" : "Open"
        if candidates.count == 1, let only = candidates.first {
            let name = displayName(for: only)
            let prompt = intent == .quit ? "Did you mean to stop \(name)?" : "Did you mean \(name)?"
            return UserQuestion(question: prompt, choices: ["\(verb) \(name)"])
        }
        let names = candidates.map { displayName(for: $0) }
        let list = names.joined(separator: " or ")
        let prompt = intent == .quit ? "Did you mean to stop \(list)?" : "Did you mean \(list)?"
        return UserQuestion(question: prompt, choices: names)
    }

    public func interpret(reply raw: String) -> Reply {
        let norm = Self.normalize(raw)
        guard !norm.isEmpty else { return .unrelated }

        if Self.declinePhrases.contains(norm) {
            return .declined
        }

        let words = norm.split(separator: " ").map(String.init)
        let hasNegation = words.contains { Self.negationWords.contains($0) }
        if hasNegation {
            let mentionsCandidate = candidates.contains { candidate in
                let display = Self.normalize(displayName(for: candidate))
                let full = Self.normalize(candidate.name)
                return (!display.isEmpty && Self.containsPhrase(norm, display))
                    || (!full.isEmpty && Self.containsPhrase(norm, full))
            }
            return mentionsCandidate ? .declined : .unrelated
        }

        let verbs = intent == .quit ? ["stop", "quit"] : ["open"]
        func exactMatch(_ text: String) -> DecisionApp? {
            let matches = candidates.filter { candidate in
                let display = Self.normalize(displayName(for: candidate))
                let full = Self.normalize(candidate.name)
                return text == display || text == full || verbs.contains { text == "\($0) \(display)" || text == "\($0) \(full)" }
            }
            return matches.count == 1 ? matches[0] : nil
        }

        if let match = exactMatch(norm) {
            return .confirmed(match)
        }

        for prefix in Self.affirmativePrefixes where norm.hasPrefix(prefix) {
            let rest = String(norm.dropFirst(prefix.count))
            if let match = exactMatch(rest) {
                return .confirmed(match)
            }
        }

        if let index = userQuestion.choiceIndex(for: raw) {
            return .confirmed(candidates[index])
        }

        if candidates.count == 1, let only = candidates.first {
            let intentPhrases = intent == .quit ? Self.quitConfirmPhrases : Self.openConfirmPhrases
            if Self.confirmPhrases.contains(norm) || intentPhrases.contains(norm) {
                return .confirmed(only)
            }
        }
        return .unrelated
    }

    /// Whether a reply is only a yes or a no, or nil when it says more.
    package static func plainAnswer(_ reply: String) -> Bool? {
        let norm = normalize(reply)
        if confirmPhrases.contains(norm) { return true }
        return declinePhrases.contains(norm) ? false : nil
    }

    /// Whether a reply allows or refuses an action. Stricter than `plainAnswer`, whose "okay" and "right" also turn up in
    /// talk with other people.
    package static func plainApproval(_ reply: String) -> Bool? {
        let norm = normalize(reply)
        return approvalPhrases.contains(norm) ? true : declinePhrases.contains(norm) ? false : nil
    }

    private static func containsPhrase(_ haystack: String, _ needle: String) -> Bool {
        " \(haystack) ".contains(" \(needle) ")
    }

    static func normalize(_ text: String) -> String {
        text.folding(options: [.diacriticInsensitive, .caseInsensitive], locale: .current)
            .split { !$0.isLetter && !$0.isNumber }
            .map(String.init)
            .joined(separator: " ")
    }

    private static let affirmativePrefixes: [String] = [
        "yes ", "yeah ", "yep ", "yup ", "sure ", "ok ", "okay ", "sim ", "the ",
    ]

    private static let negationWords: Set<String> = [
        "no", "not", "nope", "nah", "don", "dont", "never", "cancel", "skip",
        "nao", "cancela", "cancelar", "nunca",
    ]

    private static let confirmPhrases: Set<String> = [
        "yes", "yeah", "yep", "yup", "sure", "ok", "okay", "right", "correct", "exactly",
        "yes please", "yeah please", "do it", "go ahead", "that one",
        "sim", "isso", "e", "eh", "pode", "esse", "essa", "exato", "correto",
    ]

    private static let approvalPhrases: Set<String> = [
        "yes", "yeah", "yep", "yes please", "yes do it", "yes go ahead", "allow", "allow it", "approve", "approved", "go ahead", "do it",
        "sim", "pode", "pode sim", "pode fazer", "permitir",
    ]

    private static let openConfirmPhrases: Set<String> = [
        "yes open it", "open it", "abre", "abre sim",
    ]

    private static let quitConfirmPhrases: Set<String> = [
        "yes stop it", "stop it", "close it", "quit it", "fecha", "para",
    ]

    private static let declinePhrases: Set<String> = [
        "no", "nope", "nah", "cancel", "skip", "never mind", "nevermind", "forget it", "no thanks",
        "nao", "cancela", "cancelar", "pula", "pular", "deixa", "deixa pra la", "esquece",
    ]
}

/// Formats a compact, deduplicated list of open non-protected windows for assistant prompts.
package enum OpenWindowsContext {
    package static func summarize(_ windows: [ComputerWindow], focusedID: UInt32?, limit: Int = 10) -> [String] {
        var result: [String] = []
        var seen: Set<String> = []
        let ordered = windows.sorted { a, b in
            let aFocused = a.id == focusedID
            let bFocused = b.id == focusedID
            if aFocused != bFocused { return aFocused }
            return false
        }
        for window in ordered {
            let app = window.app.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !app.isEmpty else { continue }
            let rawTitle = window.title.trimmingCharacters(in: .whitespacesAndNewlines)
            let title = rawTitle.count > 80 ? String(rawTitle.prefix(80)) + "…" : rawTitle
            let label: String
            if !title.isEmpty && title.caseInsensitiveCompare(app) != .orderedSame {
                label = "\(app) — \(title)"
            } else {
                label = app
            }
            let formatted = "[window_id=\(window.id)] \(label)" + (window.id == focusedID ? " [focused]" : "")
            guard seen.insert(formatted.lowercased()).inserted else { continue }
            result.append(formatted)
            if result.count >= limit { break }
        }
        return result
    }
}

/// Condenses Vision OCR lines into a compact context string that preserves both the top header and bottom composer.
public enum ScreenTextSummarizer {
    public struct PositionedLine: Sendable, Equatable {
        public let text: String
        public let midY: Double
        public let minX: Double

        public init(text: String, midY: Double, minX: Double) {
            self.text = text
            self.midY = midY
            self.minX = minX
        }
    }

    /// Orders normalized Vision bounding boxes top-to-bottom, then left-to-right within each visual row,
    /// using a strict weak order before row grouping.
    public static func orderLines(_ items: [PositionedLine], rowTolerance: Double = 0.015) -> [String] {
        guard !items.isEmpty else { return [] }
        let byY = items.sorted { a, b in
            if a.midY != b.midY { return a.midY > b.midY }
            return a.minX < b.minX
        }
        var ordered: [String] = []
        ordered.reserveCapacity(byY.count)
        var row: [PositionedLine] = [byY[0]]
        var anchorY = byY[0].midY
        for item in byY.dropFirst() {
            if anchorY - item.midY <= rowTolerance {
                row.append(item)
            } else {
                ordered.append(contentsOf: row.sorted { $0.minX < $1.minX }.map(\.text))
                row = [item]
                anchorY = item.midY
            }
        }
        ordered.append(contentsOf: row.sorted { $0.minX < $1.minX }.map(\.text))
        return ordered
    }

    public static func summarize(_ rawLines: [String], maxCharacters: Int = 600) -> String? {
        var lines: [String] = []
        var seen: Set<String> = []
        for raw in rawLines {
            let text = raw.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !text.isEmpty, text.count <= 200 else { continue }
            guard seen.insert(text.lowercased()).inserted else { continue }
            lines.append(text)
        }
        guard !lines.isEmpty else { return nil }
        let joined = lines.joined(separator: " | ")
        if joined.count <= maxCharacters { return joined }

        let separator = " | "
        let ellipsis = " … "
        let headBudget = max(80, (maxCharacters - ellipsis.count) * 42 / 100)
        let tailBudget = max(80, maxCharacters - ellipsis.count - headBudget)

        var head: [String] = []
        var headLen = 0
        var headCount = 0
        for line in lines {
            let cost = line.count + (head.isEmpty ? 0 : separator.count)
            if !head.isEmpty && headLen + cost > headBudget { break }
            head.append(line)
            headLen += cost
            headCount += 1
            if headLen >= headBudget { break }
        }

        var tail: [String] = []
        var tailLen = 0
        for line in lines.dropFirst(headCount).reversed() {
            let cost = line.count + (tail.isEmpty ? 0 : separator.count)
            if !tail.isEmpty && tailLen + cost > tailBudget { break }
            tail.append(line)
            tailLen += cost
            if tailLen >= tailBudget { break }
        }
        tail.reverse()

        if tail.isEmpty {
            return String(joined.prefix(maxCharacters))
        }
        let headText = head.joined(separator: separator)
        let tailText = tail.joined(separator: separator)
        let combined = "\(headText)\(ellipsis)\(tailText)"
        if combined.count <= maxCharacters { return combined }
        let clampedHead = String(headText.prefix(headBudget))
        let clampedTail = String(tailText.suffix(max(0, maxCharacters - clampedHead.count - ellipsis.count)))
        return "\(clampedHead)\(ellipsis)\(clampedTail)"
    }
}
