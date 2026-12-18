import Foundation

public enum LocalIntegration: Sendable, Equatable {
    case contact(String)
    case files(String)
    case message(to: String, text: String, send: Bool)
    case listShortcuts
    case runShortcut(String)

    init?(_ result: JSONValue, source: String) {
        let target = result["target"]?.stringValue?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        guard let name = result["tool"]?.stringValue, let tool = ActionsMCP.Tool(rawValue: name),
            source == "rules" || (source == "systemone" && (tool == .findContact || tool == .findFiles)),
            !target.isEmpty || tool == .listShortcuts, !target.hasPrefix("-")
        else { return nil }
        switch tool {
        case .findContact: self = .contact(target)
        case .findFiles: self = .files(target)
        case .listShortcuts: self = .listShortcuts
        case .runShortcut: self = .runShortcut(target)
        case .draftMessage, .sendMessage:
            guard let text = result["text"]?.stringValue, !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else { return nil }
            self = .message(to: target, text: text, send: tool == .sendMessage)
        default: return nil
        }
    }

    @concurrent package func run(
        with actions: ActionsMCP, requestID: String,
        activity: @MainActor @Sendable (String) throws -> Void
    ) async throws -> String {
        func call(_ tool: ActionsMCP.Tool, _ arguments: [String: JSONValue]) async throws -> JSONValue {
            try Task.checkCancellation()
            try await activity(ToolActivity.label(for: tool.rawValue))
            try Task.checkCancellation()
            var args = arguments
            args["request"] = .string(requestID)
            guard let result = try await actions.call(tool.rawValue, arguments: .object(args)) else {
                throw ToolError("This action isn't available.")
            }
            return result
        }

        switch self {
        case .files(let name):
            let result = try await call(.findFiles, ["query": .string(name), "names_only": true, "limit": 5])
            let paths = result.arrayValue?.compactMap { $0["path"]?.stringValue } ?? []
            return paths.isEmpty ? "No files found for “\(name)”." : paths.joined(separator: "\n")
        case .contact(let name):
            let result = try await call(.findContact, ["name": .string(name)])
            let lines = (result.arrayValue ?? []).map { contact in
                let fields = [contact["name"], contact["organization"]].compactMap { $0?.stringValue }
                let details = (contact["phones"]?.arrayValue ?? []) + (contact["emails"]?.arrayValue ?? [])
                return (fields + details.compactMap(\.stringValue)).filter { !$0.isEmpty }.joined(separator: " · ")
            }
            return lines.isEmpty ? "No contacts found for “\(name)”." : lines.joined(separator: "\n")
        case .listShortcuts:
            let result = try await call(.listShortcuts, [:])
            let names = result.arrayValue?.compactMap(\.stringValue) ?? []
            return names.isEmpty ? "No shortcuts found." : names.joined(separator: "\n")
        case .runShortcut(let name):
            let result = try await call(.runShortcut, ["name": .string(name)])
            return result.stringValue ?? "Done."
        case .message(let to, let text, let send):
            try actions.requireEnabled(.messages)
            let recipient: String
            if Self.isAddress(to) {
                recipient = to
            } else {
                let contacts = try await call(.findContact, ["name": .string(to)])
                recipient = try Self.recipient(named: to, in: contacts.arrayValue ?? [])
            }
            let result = try await call(send ? .sendMessage : .draftMessage, ["to": .string(recipient), "text": .string(text)])
            return result.stringValue ?? "Done."
        }
    }

    static func isAddress(_ value: String) -> Bool {
        value.wholeMatch(of: /[\w.+-]+@[\w.-]+\.[A-Za-z]{2,}/) != nil
            || (value.wholeMatch(of: /\+?[0-9 ()-]+/) != nil && value.filter(\.isNumber).count >= 7)
    }

    static func recipient(named name: String, in contacts: [JSONValue]) throws -> String {
        guard let contact = contacts.first else { throw ToolError("No contact found for “\(name)”.") }
        let fullName = contact["name"]?.stringValue ?? ""
        let names = [fullName, contact["organization"]?.stringValue ?? ""] + fullName.split(separator: " ").map(String.init)
        guard contacts.count == 1, names.contains(where: { $0.compare(name, options: [.caseInsensitive, .diacriticInsensitive]) == .orderedSame }) else {
            throw ToolError("I couldn’t identify one contact for “\(name)”. Use a full name or phone number.")
        }
        let phones = contact["phones"]?.arrayValue ?? []
        let addresses = phones.isEmpty ? contact["emails"]?.arrayValue ?? [] : phones
        guard addresses.count == 1, let address = addresses.first?.stringValue, isAddress(address) else {
            throw ToolError("Which number or email should I use for \(name)?")
        }
        return address
    }
}
