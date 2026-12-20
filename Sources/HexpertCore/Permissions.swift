import Foundation

/// Answers an agent's `session/request_permission`. Agents may use Hexpert's own MCP tools: Hex's read-only meeting
/// tools, and for the assistant the Mac actions, which ask the user themselves before anything risky. Everything
/// else is refused, including the agent's own shell and file edits, even when they mention one of those tools.
public enum PermissionPolicy {
    public static let hexTools = ["list_meetings", "search_transcripts", "get_transcript", "get_meeting_notes", "get_chapters"]
    public static func actionTools(for config: OverlayConfig) -> [String] {
        ActionsMCP.Tool.enabled(in: config).map(\.rawValue)
    }

    static let agentOwnKinds: Set<String> = ["execute", "edit", "delete", "move"]

    static func server(for tool: String) -> String {
        if ComputerMCP.Tool(rawValue: tool) != nil { return ComputerMCP.serverName }
        if MeetingMCP.controlTools.contains(tool) { return "hexpert-meetings" }
        return hexTools.contains(tool) ? "hex" : "hexpert-actions"
    }

    static func namedTool(in call: JSONValue, allowing tools: [String]) -> String? {
        guard !agentOwnKinds.contains(call["kind"]?.stringValue ?? ""),
            let name = call["name"]?.stringValue ?? call["title"]?.stringValue
        else { return nil }
        return tools.first { tool in
            let server = server(for: tool)
            return [
                "mcp__\(server)__\(tool)", "\(server)__\(tool)", "mcp.\(server).\(tool)", "\(server): \(tool)",
            ].contains(name)
        }
    }

    public static func response(to params: JSONValue, allowing tools: [String] = hexTools, announcedTool: String? = nil) -> JSONValue {
        let call = params["toolCall"] ?? .null
        let allowed: Bool
        if params["_meta"]?["is_mcp_tool_approval"] == true {
            allowed = call["kind"] == "execute" && announcedTool.map(tools.contains) == true
        } else {
            allowed = namedTool(in: call, allowing: tools) != nil
        }
        let wanted = allowed ? ["allow_once", "allow_always"] : ["reject_once", "reject_always"]
        let options = params["options"]?.arrayValue ?? []
        let choice = wanted.lazy.compactMap { kind in options.first { $0["kind"]?.stringValue == kind } }.first
        guard let optionID = choice?["optionId"] else { return ["outcome": ["outcome": "cancelled"]] }
        return ["outcome": ["outcome": "selected", "optionId": optionID]]
    }
}
