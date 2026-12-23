import Foundation

package struct AssistantConversation {
    package struct Request {
        package let id: UUID
        package fileprivate(set) var agent: String
        /// What the user asked, and the requests this one arrived on top of, which the provider hasn't finished.
        fileprivate let text: String
        package let unfinished: [String]
        /// Off for work Hexpert starts itself, where nobody asked for an action.
        fileprivate let usesTools: Bool
        package fileprivate(set) var started = false
        package fileprivate(set) var suspended = false
        package fileprivate(set) var activity: String?
        fileprivate var outcome: String?
        package fileprivate(set) var activeChannel: ToolChannel?
        package fileprivate(set) var lastSubmitted: String?

        package let toolID = String(UUID().uuidString.replacingOccurrences(of: "-", with: "").prefix(16))
        package fileprivate(set) var usedTools = false
    }

    package private(set) var current: Request?
    private var lastCompleted: UUID?
    private var waiting: [(text: String, voice: HistoryEvent.Attempt.Speech?)] = []
    package var queuedCount: Int { waiting.count }
    private var turns = 0
    private var lastTurn: ContinuousClock.Instant?
    /// The session still knows requests the user erased.
    package private(set) var knowsErased = false

    package init() {}

    @discardableResult package mutating func enqueue(_ text: String, voice: HistoryEvent.Attempt.Speech?, after id: UUID) -> Bool {
        if let current {
            guard current.id == id, !current.suspended else { return false }
        } else {
            guard lastCompleted == id else { return false }
        }
        waiting.append((text, voice))
        return true
    }

    package mutating func nextQueued() -> (text: String, voice: HistoryEvent.Attempt.Speech?)? {
        guard current == nil, !waiting.isEmpty else { return nil }
        return waiting.removeFirst()
    }

    /// Returns the requests that were waiting and now won't start.
    @discardableResult package mutating func clearQueue() -> [String] {
        defer { waiting.removeAll() }
        lastCompleted = nil
        return waiting.map(\.text)
    }

    package mutating func begin(_ id: UUID, agent: String, text: String = "", usesTools: Bool = true, replacing prior: Request? = nil) -> Request {
        let unfinished = prior.map { ($0.unfinished + [$0.text]).filter { !$0.isEmpty }.suffix(4) } ?? []
        let request = Request(id: id, agent: agent, text: text, unfinished: Array(unfinished), usesTools: usesTools, lastSubmitted: prior?.agent == agent ? prior?.lastSubmitted : nil)
        current = request
        return request
    }

    package mutating func start(_ id: UUID) {
        guard current?.id == id else { return }
        current?.started = true
    }

    package mutating func reassign(_ id: UUID, to agent: String) {
        guard current?.id == id else { return }
        current?.agent = agent
    }

    package mutating func submitted(_ text: String, for id: UUID) {
        guard current?.id == id else { return }
        current?.lastSubmitted = text
    }

    package mutating func showActivity(_ label: String?, for id: UUID) {
        guard let request = current, request.id == id else { return }
        current?.activity = label ?? request.outcome
        if let channel = ToolActivity.channel(forActivity: label) {
            current?.activeChannel = channel
        } else if label == nil {
            current?.activeChannel = nil
        }
    }

    /// Keeps a finished step on screen whenever no later tool is running.
    package mutating func showOutcome(_ label: String, for id: UUID) {
        guard current?.id == id else { return }
        current?.outcome = label
        current?.activity = label
    }

    package mutating func suspend() { current?.suspended = true }

    package mutating func authorizeTool(_ id: String?) -> Bool {
        guard allowsTools(id) else { return false }
        current?.usedTools = true
        return true
    }

    package func allowsTools(_ id: String?) -> Bool {
        guard let current else { return false }
        return current.usesTools && current.started && !current.suspended && current.toolID == id
    }

    /// Requests queued behind this one stay queued when it completed or a correction replaced it. Otherwise they
    /// are dropped and returned.
    @discardableResult package mutating func finish(
        _ id: UUID, at time: ContinuousClock.Instant, completed: Bool = false, replaced: Bool = false
    ) -> [String] {
        guard let current, current.id == id else { return [] }
        var dropped: [String] = []
        if completed { lastCompleted = id } else if !replaced { dropped = clearQueue() }
        if current.started {
            turns += 1
            lastTurn = time
        }
        self.current = nil
        return dropped
    }

    package func needsRefresh(at now: ContinuousClock.Instant, computerBytes: Int) -> Bool {
        guard current == nil, let lastTurn, now - lastTurn >= .seconds(300) else { return false }
        return turns >= 32 || computerBytes >= 4_000_000
    }

    package mutating func erased() { knowsErased = true }

    package mutating func resetBudget() {
        knowsErased = false
        turns = 0
        lastTurn = nil
    }
}
