import Foundation

/// ACP keeps each MCP server alive across prompts. Scope its tools to the latest user instruction.
package struct AssistantMCP: MCPStdioServer {
    struct Check: Codable { let request: String }
    @TaskLocal static var checkRequest: (@Sendable () async throws -> Void)?
    let server: any MCPStdioServer
    let path: String

    package init(_ server: any MCPStdioServer, path: String) {
        self.server = server
        self.path = path
    }

    package var name: String { server.name }
    package var title: String { server.title }
    package var version: String { server.version }
    package var instructions: String { server.instructions }
    package var tools: [JSONValue] {
        server.tools.compactMap { tool in
            guard case .object(var definition) = tool, case .object(var schema) = definition["inputSchema"],
                case .object(var properties) = schema["properties"]
            else { return nil }
            properties["request"] = ["type": "string", "description": "Copy the request ID from the latest user prompt."]
            schema["properties"] = .object(properties)
            schema["required"] = .array((schema["required"]?.arrayValue ?? []) + ["request"])
            definition["inputSchema"] = .object(schema)
            return .object(definition)
        }
    }

    package func call(_ name: String, arguments: JSONValue) async throws -> JSONValue? {
        let check: @Sendable () async throws -> Void = {
            try Task.checkCancellation()
            guard let request = arguments["request"]?.stringValue, !request.isEmpty,
                try await LocalListener.request(Check(request: request), at: path, timeout: 2)["active"] == true
            else { throw ToolError("This request is no longer active. If they just said something else, carry on from that with its request ID. Otherwise stop here.") }
        }
        try await check()
        return try await Self.$checkRequest.withValue(check) {
            try await server.call(name, arguments: arguments)
        }
    }

    package func content(for name: String, output: JSONValue) -> JSONValue {
        server.content(for: name, output: output)
    }
}
