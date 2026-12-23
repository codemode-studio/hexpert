import Foundation

/// One thing the assistant learned about how the user likes work done.
public struct Habit: Codable, Sendable, Equatable, Identifiable {
    public let id: String
    public let text: String
    /// What the user said that taught it.
    public let said: String
    public let at: Date
}

/// A habit the assistant wants to save, or the ID of one to drop. Both together replace the old one.
package struct HabitChange: Codable, Sendable, Equatable {
    package let habit: String?
    package let forgets: String?
    package let habitRequest: String

    package init(habit: String?, forgets: String?, habitRequest: String) {
        self.habit = habit
        self.forgets = forgets
        self.habitRequest = habitRequest
    }
}

/// Habits kept on this Mac, oldest first.
package struct HabitStore: Sendable {
    private static let maxHabits = 40
    private static let maxCharacters = 200

    private let url: URL

    package init(url: URL) { self.url = url }

    package func load() -> [Habit] { (try? read()) ?? [] }

    /// When a habit was last learned, changed or erased.
    package var changedAt: Date? {
        try? FileManager.default.attributesOfItem(atPath: url.path)[.modificationDate] as? Date
    }

    /// Throws when the file can't be read, so saving never replaces habits it couldn't see.
    private func read() throws -> [Habit] {
        guard FileManager.default.fileExists(atPath: url.path) else { return [] }
        do {
            return try Self.decoder.decode([Habit].self, from: Data(contentsOf: url))
        } catch {
            throw ToolError("Couldn't read the saved habits in \(url.path).")
        }
    }

    /// Returns the saved habit, or nil when the change only dropped one.
    @discardableResult
    package func apply(_ change: HabitChange, said: String, at date: Date = .now) throws -> Habit? {
        var habits = try read()
        let old = try change.forgets.map { named in
            guard let habit = habits.first(where: { $0.id == named || $0.text.localizedCaseInsensitiveCompare(named) == .orderedSame })
            else { throw ToolError("There's no habit \(named). Pass its ID: \(habits.map(\.id).joined(separator: ", ")).") }
            return habit.id
        }
        let next = (habits.compactMap { Int($0.id.dropFirst()) }.max() ?? 0) + 1
        habits.removeAll { $0.id == old }
        guard let habit = change.habit else {
            try save(habits)
            return nil
        }
        let text = habit.split(whereSeparator: \.isWhitespace).joined(separator: " ")
        guard !text.isEmpty, text.count <= Self.maxCharacters else {
            throw ToolError("Write the habit as one sentence of at most \(Self.maxCharacters) characters.")
        }
        guard !Self.namesAddress(text) else {
            throw ToolError("A habit can't hold a link, an email address or a long number. Describe it in general words.")
        }
        habits.removeAll { $0.text.localizedCaseInsensitiveCompare(text) == .orderedSame }
        guard habits.count < Self.maxHabits else { throw ToolError("There are already \(habits.count) habits. Replace one instead.") }
        let learned = Habit(id: "h\(next)", text: text, said: String(said.prefix(300)), at: date)
        try save(habits + [learned])
        return learned
    }

    package func erase(_ id: Habit.ID) throws { try save(read().filter { $0.id != id }) }

    /// Window text can try to talk the assistant into a habit that sends things somewhere, so none may name a place.
    private static func namesAddress(_ text: String) -> Bool {
        text.contains(/(?i)@\S+\.|[a-z]+:\/\/|[a-z0-9-]\.[a-z]{2,}|\d(?:[\s().-]*\d){8,}/)
    }

    private func save(_ habits: [Habit]) throws {
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Self.encoder.encode(habits).write(to: url, options: .atomic)
    }

    private static var encoder: JSONEncoder {
        let encoder = JSONEncoder()
        encoder.dateEncodingStrategy = .iso8601
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        return encoder
    }

    private static var decoder: JSONDecoder {
        let decoder = JSONDecoder()
        decoder.dateDecodingStrategy = .iso8601
        return decoder
    }
}
