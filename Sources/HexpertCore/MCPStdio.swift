import Foundation

/// A Model Context Protocol server on stdio: newline-delimited JSON-RPC, and the methods every Hexpert server
/// answers the same way. Each server supplies its tools.
public protocol MCPStdioServer: Sendable {
    var name: String { get }
    var title: String { get }
    var version: String { get }
    var instructions: String { get }
    var tools: [JSONValue] { get }
    /// Runs a tool, or returns nil when there's no tool by that name. A thrown error reaches the agent as the tool's result.
    func call(_ name: String, arguments: JSONValue) async throws -> JSONValue?
    func content(for name: String, output: JSONValue) -> JSONValue
}

struct ToolError: LocalizedError {
    let errorDescription: String?

    init(_ message: String) { errorDescription = message }
}

struct RPCError: Error {
    let code: Int
    let message: String
}

private let protocolVersions = ["2024-11-05", "2025-03-26", "2025-06-18", "2025-11-25"]

extension MCPStdioServer {
    public func content(for name: String, output: JSONValue) -> JSONValue {
        [["type": "text", "text": .string(Self.text(output))]]
    }

    /// Answers messages on stdin until it closes.
    public func run() async {
        var line = Data()
        do {
            for try await byte in FileHandle.standardInput.bytes {
                guard byte == UInt8(ascii: "\n") else {
                    line.append(byte)
                    continue
                }
                if let reply = await reply(to: line), let data = try? reply.encoded() {
                    FileHandle.standardOutput.write(data + Data("\n".utf8))
                }
                line.removeAll(keepingCapacity: true)
            }
        } catch {}
    }

    func reply(to line: Data) async -> JSONValue? {
        guard !line.allSatisfy({ $0 == UInt8(ascii: " ") || $0 == UInt8(ascii: "\r") }) else { return nil }
        guard let message = try? JSONValue.decode(line) else {
            return ["jsonrpc": "2.0", "id": nil, "error": ["code": -32700, "message": "Parse error"]]
        }
        guard let method = message["method"]?.stringValue, let id = message["id"] else { return nil }
        do {
            return ["jsonrpc": "2.0", "id": id, "result": try await result(for: method, params: message["params"] ?? [:])]
        } catch {
            return ["jsonrpc": "2.0", "id": id, "error": ["code": .number(Double(error.code)), "message": .string(error.message)]]
        }
    }

    func result(for method: String, params: JSONValue) async throws(RPCError) -> JSONValue {
        switch method {
        case "initialize":
            let requested = params["protocolVersion"]?.stringValue ?? ""
            let version = protocolVersions.contains(requested) ? requested : protocolVersions[protocolVersions.count - 1]
            return [
                "protocolVersion": .string(version),
                "capabilities": ["tools": [:]],
                "serverInfo": ["name": .string(name), "title": .string(title), "version": .string(self.version)],
                "instructions": .string(instructions),
            ]
        case "ping":
            return [:]
        case "tools/list":
            return ["tools": .array(tools)]
        case "tools/call":
            let name = params["name"]?.stringValue ?? ""
            do {
                guard let output = try await call(name, arguments: params["arguments"] ?? [:]) else {
                    throw RPCError(code: -32602, message: "Unknown tool \(name)")
                }
                return ["content": content(for: name, output: output)]
            } catch let error as RPCError {
                throw error
            } catch {
                return ["content": [["type": "text", "text": .string(error.localizedDescription)]], "isError": true]
            }
        default:
            throw RPCError(code: -32601, message: "Method not found: \(method)")
        }
    }

    static func text(_ value: JSONValue) -> String {
        if case .string(let text) = value { return text }
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes]
        return (try? encoder.encode(value)).map { String(decoding: $0, as: UTF8.self) } ?? ""
    }
}
