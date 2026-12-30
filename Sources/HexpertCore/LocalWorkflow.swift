import Foundation

extension LocalStep {
    var operation: JSONValue {
        switch self {
        case .openApp(let app, _): ["action": "open", "app": .string(app)]
        case .hotkey(let key, let modifiers, _): ["action": "key", "key": .string(key), "modifiers": .array(modifiers.map(JSONValue.string))]
        case .clickControl(let target): ["action": "click", "query": .string(target)]
        case .typeText(let target, let text, let submit):
            ["action": "type", "query": target.map(JSONValue.string) ?? .null, "text": .string(text), "submit": .bool(submit)]
        case .scroll(let direction): ["action": "scroll", "direction": .string(direction)]
        }
    }
}

extension LocalDecision {
    package var workflow: (steps: [LocalStep], cloudTask: String?)? {
        func open(_ id: String?, _ name: String?) -> [LocalStep] {
            id.map { [.openApp(id: $0, name: name ?? $0)] } ?? []
        }
        switch self {
        case .plan(let steps, let cloudTask): return (steps, cloudTask)
        case .typeInApp(let id, let name, let target, let text, let submit):
            var steps = open(id, name)
            if let target { steps.append(.clickControl(target: target)) }
            steps.append(.typeText(target: nil, text: text, submit: submit))
            return (steps, nil)
        case .scrollWindow(let id, let name, let direction):
            return (open(id, name) + [.scroll(direction: direction)], nil)
        default: return nil
        }
    }

    package var onlyScrolls: Bool {
        if case .scrollWindow = self { true } else { false }
    }
}

extension ComputerWindow {
    var workflowWindow: JSONValue {
        ["app": .string(bundleID), "pid": .number(Double(pid)), "id": .number(Double(id)), "title": .string(title)]
    }
}

@MainActor final class LocalWorkflow {
    private enum Directive: String {
        case prepare, approve, execute, submit, complete, handoff, partial, stop, blocked, stale, verify
    }

    private let engine: DecisionEngine
    private let id = UUID().uuidString
    private let settings: ComputerUseSettings
    private var directive: Directive?
    private var index = 0
    private var scope: JSONValue = .null

    init(engine: DecisionEngine, settings: ComputerUseSettings) {
        self.engine = engine
        self.settings = settings
    }

    var next: Int? { directive == .prepare ? index : nil }
    var finished: Bool { directive == .complete || directive == .handoff }
    var handoff: Bool { directive == .handoff }

    func start(_ steps: [JSONValue], handoff: Bool = false) async throws {
        try await event("start", ["steps": .array(steps), "mode": .string(settings.autonomy.rawValue), "handoff": .bool(handoff)])
        guard next == 0 else { throw Self.stopped }
    }

    func open(_ app: String) async throws {
        scope = ["app": .string(app)]
        try await event("observe", ["allowed": .bool(settings.allows(app) && settings.allowInteraction)])
        guard directive == .execute else { throw Self.stopped }
    }

    func authorize(
        window: ComputerWindow, target: JSONValue, empty: Bool = false, destination: Bool = false,
        current: () async throws -> Bool,
        review: () async throws -> Bool
    ) async throws -> Bool {
        scope = ["window": window.workflowWindow, "target": target, "empty": .bool(empty), "destination": .bool(destination),
                 "sensitive": .bool(window.isTerminal || window.isSystemSettings)]
        func allowed() async throws -> Bool {
            guard settings.allows(window.bundleID), settings.allowInteraction else { return false }
            return try await current()
        }
        try await event("observe", ["allowed": .bool(try await allowed())])
        if directive == .approve {
            guard try await review() else {
                try await event("denied")
                return false
            }
            try await event("approved", ["allowed": .bool(try await allowed())])
        }
        guard directive == .execute else { throw Self.stopped }
        return true
    }

    func readback(value: String?, focused: Bool, allowed: Bool) async throws {
        try await event("readback", [
            "value": value.map(JSONValue.string) ?? .null, "focused": .bool(focused), "allowed": .bool(allowed),
        ])
        guard directive == .submit else { throw ToolError("I couldn’t verify the draft and its destination. I didn’t press Return.") }
    }

    func confirm(_ window: ComputerWindow, receipt: Bool = false) async throws {
        let previous = index
        try await event(receipt ? "receipt" : "confirmed", [
            "window": window.workflowWindow, "allowed": .bool(settings.allows(window.bundleID) && settings.allowInteraction),
        ])
        guard index == previous + 1, next != nil || finished else { throw Self.unverified }
    }

    func unavailable() async throws {
        try await event("unavailable")
        guard directive == .partial else { throw Self.unverified }
    }

    func end() {
        guard !finished, directive != .partial, directive != .stop else { return }
        let interrupted = Task.isCancelled
        let uncertain = directive == .execute || directive == .submit
        let params: JSONValue = [
            "workflowId": .string(id), "index": .number(Double(index)),
            "event": .string(uncertain && !interrupted ? "uncertain" : "cancel"),
        ]
        Task { [engine] in _ = try? await engine.workflow(params) }
    }

    static let stopped = ToolError("The window or permission changed. I stopped before sending more input.")
    static let unverified = ToolError("I couldn’t confirm the result. Check the window before trying again.")

    private func event(_ name: String, _ fields: [String: JSONValue] = [:]) async throws {
        try Task.checkCancellation()
        var params = fields
        params["workflowId"] = .string(id)
        params["index"] = .number(Double(index))
        params["event"] = .string(name)
        params["scope"] = scope
        let reply = try await engine.workflow(.object(params))
        try Task.checkCancellation()
        guard let raw = reply["directive"]?.stringValue, let result = Directive(rawValue: raw),
            case .number(let number) = reply["index"], let position = Int(exactly: number), position >= 0
        else { throw Self.stopped }
        directive = result
        index = position
    }
}
