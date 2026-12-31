import Foundation

package struct RepliesRequest: Codable, Sendable, Equatable {
    package enum Keep: String, Codable, Sendable, CaseIterable { case previous, all, none }

    package let keep: Keep?
    package let erase: [Int]
    package let repliesRequest: String
}

/// The replies on screen, oldest first. Each stays until the user closes it or their next request replaces it, unless it's kept.
package struct ReplyBoard: Equatable, Sendable {
    package static let limit = 8

    private struct Entry: Equatable {
        let id: UUID
        var kept: Bool
    }

    private var entries: [Entry] = []
    private var keepsAll = false

    package init() {}

    package var ids: [UUID] { entries.map(\.id) }

    /// News nobody asked for leaves the last answer up, because the user may not have read it yet.
    package mutating func show(_ id: UUID, asked: Bool) {
        guard !ids.contains(id) else { return }
        if asked { moveOn() }
        entries.append(Entry(id: id, kept: keepsAll))
        entries.removeFirst(max(0, entries.count - Self.limit))
    }

    /// The user went on to something else.
    package mutating func moveOn() { entries.removeAll { !$0.kept } }

    package mutating func close(_ id: UUID) { entries.removeAll { $0.id == id } }

    package mutating func clear() { entries = [] }

    /// Numbers count from 1, oldest first.
    package mutating func apply(_ change: RepliesRequest) throws {
        guard change.keep != nil || !change.erase.isEmpty else { throw ToolError("Pass keep, erase or both.") }
        guard change.erase.allSatisfy({ entries.indices.contains($0 - 1) }) else {
            throw ToolError("There are \(entries.count) replies on screen, numbered from 1.")
        }
        let erased = Set(change.erase.map { entries[$0 - 1].id })
        entries.removeAll { erased.contains($0.id) }
        switch change.keep {
        case .previous, .all:
            for index in entries.indices { entries[index].kept = true }
            if change.keep == .all { keepsAll = true }
        case .some(.none):
            entries = []
            keepsAll = false
        case nil: break
        }
    }
}
