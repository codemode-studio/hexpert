import Foundation

package struct AssistantConversation {
    package struct Request {
        package let id: UUID
        package let agent: String
        package fileprivate(set) var started = false
        package fileprivate(set) var suspended = false
        package fileprivate(set) var activity: String?
        package fileprivate(set) var activeChannel: ToolChannel?
        package fileprivate(set) var lastSubmitted: String?

        package let toolID = String(UUID().uuidString.replacingOccurrences(of: "-", with: "").prefix(16))
        package fileprivate(set) var usedTools = false
    }

    package private(set) var current: Request?
    private var turns = 0
    private var lastTurn: ContinuousClock.Instant?

    package init() {}

    package mutating func begin(_ id: UUID, agent: String, replacing prior: Request? = nil) -> Request {
        let request = Request(id: id, agent: agent, lastSubmitted: prior?.agent == agent ? prior?.lastSubmitted : nil)
        current = request
        return request
    }

    package mutating func start(_ id: UUID) {
        guard current?.id == id else { return }
        current?.started = true
    }

    package mutating func submitted(_ text: String, for id: UUID) {
        guard current?.id == id else { return }
        current?.lastSubmitted = text
    }

    package mutating func showActivity(_ label: String?, for id: UUID) {
        guard current?.id == id else { return }
        current?.activity = label
        if let channel = ToolActivity.channel(forActivity: label) {
            current?.activeChannel = channel
        } else if label == nil {
            current?.activeChannel = nil
        }
    }

    package mutating func suspend() { current?.suspended = true }

    package mutating func authorizeTool(_ id: String?) -> Bool {
        guard allowsTools(id) else { return false }
        current?.usedTools = true
        return true
    }

    package func allowsTools(_ id: String?) -> Bool {
        guard let current else { return false }
        return current.started && !current.suspended && current.toolID == id
    }

    package mutating func finish(_ id: UUID, at time: ContinuousClock.Instant) {
        guard let current, current.id == id else { return }
        if current.started {
            turns += 1
            lastTurn = time
        }
        self.current = nil
    }

    package func needsRefresh(at now: ContinuousClock.Instant, computerBytes: Int) -> Bool {
        guard current == nil, let lastTurn, now - lastTurn >= .seconds(300) else { return false }
        return turns >= 32 || computerBytes >= 4_000_000
    }

    package mutating func resetBudget() {
        turns = 0
        lastTurn = nil
    }
}
