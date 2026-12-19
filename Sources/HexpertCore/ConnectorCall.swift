import Foundation

struct ConnectorCall: Sendable {
    let summary: String

    private init?(server: String, tool: String, input: JSONValue?) {
        guard server.wholeMatch(of: /[a-zA-Z0-9_.-]{1,80}/) != nil, tool.wholeMatch(of: /[a-zA-Z0-9_.-]{1,100}/) != nil,
            case .object = input, let input else { return nil }
        let name = server.lowercased().replacingOccurrences(of: "_", with: "-")
        guard name != "hex", !name.hasPrefix("hexpert"), !name.contains("computer-use"),
            !["terminal", "shell", "cua", "cua-driver", "cua-repl"].contains(name),
            ComputerMCP.Tool(rawValue: tool) == nil else { return nil }
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys, .withoutEscapingSlashes]
        guard let data = try? encoder.encode(input), data.count <= 600 else { return nil }
        let arguments = String(decoding: data, as: UTF8.self)
        guard !arguments.unicodeScalars.contains(where: { $0.properties.isBidiControl }) else { return nil }
        summary = "Allow \(server) to run \(tool) once?" + (arguments == "{}" ? "" : "\n\(arguments)")
    }

    init?(announcement: JSONValue) {
        guard announcement["_meta"]?["is_mcp_tool_call"] == true, announcement["kind"] == "execute",
            let raw = announcement["rawInput"], let server = raw["server"]?.stringValue,
            let tool = raw["tool"]?.stringValue else { return nil }
        self.init(server: server, tool: tool, input: raw["arguments"])
    }

    static func requested(_ params: JSONValue, announced: Self?) -> Self? {
        guard let call = params["toolCall"] else { return nil }
        if params["_meta"]?["is_mcp_tool_approval"] == true {
            guard call["kind"] == "execute", call["name"] == nil, call["rawInput"] == nil else { return nil }
            return announced
        }
        guard !PermissionPolicy.agentOwnKinds.contains(call["kind"]?.stringValue ?? ""),
            let name = call["name"]?.stringValue else { return nil }
        let parts = name.components(separatedBy: "__")
        guard parts.count == 3, parts[0] == "mcp" else { return nil }
        return Self(server: parts[1], tool: parts[2], input: call["rawInput"])
    }

    static func once(_ params: JSONValue, allow: Bool) -> JSONValue? {
        let kind: JSONValue = allow ? "allow_once" : "reject_once"
        guard let options = params["options"]?.arrayValue,
            let option = options.first(where: { $0["kind"] == kind })?["optionId"], option.stringValue?.isEmpty == false,
            options.count(where: { $0["optionId"] == option }) == 1 else { return nil }
        return ["outcome": ["outcome": "selected", "optionId": option]]
    }
}
