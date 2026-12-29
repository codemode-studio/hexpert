import Foundation
import OSLog

public struct MCPServer: Sendable {
    public var name: String
    public var command: String
    public var args: [String]
    public var env: [String: String]

    public init(name: String, command: String, args: [String], env: [String: String] = [:]) {
        self.name = name
        self.command = command
        self.args = args
        self.env = env
    }

    var json: JSONValue {
        [
            "name": .string(name), "command": .string(command), "args": .array(args.map(JSONValue.string)),
            "env": .array(env.sorted { $0.key < $1.key }.map { ["name": .string($0.key), "value": .string($0.value)] }),
        ]
    }
}

/// One of an agent's session config options, such as its model or reasoning effort.
public struct SessionOption: Codable, Sendable, Hashable, Identifiable {
    public struct Choice: Codable, Sendable, Hashable {
        public let value: String
        public let name: String
    }

    public let id: String
    public let name: String
    public let category: String?
    public var currentValue: String
    public let choices: [Choice]

    static func values(_ options: [SessionOption]) -> [String: String] {
        Dictionary(options.map { ($0.id, $0.currentValue) }) { first, _ in first }
    }

    static func list(from result: JSONValue) -> [SessionOption] {
        (result["configOptions"]?.arrayValue ?? []).compactMap { option in
            guard option["type"]?.stringValue == "select", let id = option["id"]?.stringValue,
                let current = option["currentValue"]?.stringValue
            else { return nil }
            let entries = option["options"]?.arrayValue ?? []
            let flattened = entries.flatMap { $0["options"]?.arrayValue ?? [$0] }
            let choices = flattened.compactMap { choice in
                choice["value"]?.stringValue.map { Choice(value: $0, name: choice["name"]?.stringValue ?? $0) }
            }
            return SessionOption(
                id: id, name: option["name"]?.stringValue ?? id, category: option["category"]?.stringValue,
                currentValue: current, choices: choices)
        }
    }

    private static func effortRank(_ value: String) -> Int? {
        switch value.lowercased() {
        case "none", "off": 0
        case "minimal": 1
        case "low": 2
        case "medium", "med", "default", "auto": 3
        case "high": 4
        case "xhigh", "very_high", "very-high": 5
        case "max", "ultra", "ultrathink", "persistent": 6
        default: nil
        }
    }

    /// Resolves a desktop effort override while preventing low-effort downgrades on complex desktop tasks.
    public func resolvedDesktopEffort(custom: String?, savedFallback: String?, preserveEffort: Bool) -> String? {
        let validFallback: String? =
            if let savedFallback, choices.contains(where: { $0.value == savedFallback }) {
                savedFallback
            } else if let savedFallback, let savedRank = Self.effortRank(savedFallback),
                let nearest = choices.compactMap({ choice in Self.effortRank(choice.value).map { (choice.value, $0) } })
                    .min(by: { lhs, rhs in
                        let ld = abs(lhs.1 - savedRank), rd = abs(rhs.1 - savedRank)
                        return ld != rd ? ld < rd : lhs.1 < rhs.1
                    })?.0
            {
                nearest
            } else if choices.contains(where: { $0.value == currentValue }) {
                currentValue
            } else {
                choices.first?.value
            }
        guard let custom, choices.contains(where: { $0.value == custom }) else { return validFallback }
        guard preserveEffort, let validFallback else { return custom }
        if let customRank = Self.effortRank(custom), let fallbackRank = Self.effortRank(validFallback) {
            return customRank < fallbackRank ? validFallback : custom
        }
        if let customRank = Self.effortRank(custom), customRank <= 2 {
            return validFallback
        }
        return custom
    }
}

package enum ProviderSignIn {
    /// Whether an agent's error text says its own sign-in is missing or over.
    package static func isNeeded(for message: String) -> Bool {
        let text = message.lowercased()
        return text.contains(/\b(unauthenticated|unauthorized|not (authenticated|authorized|logged in|signed in))\b/)
            || text.contains(/\b(authentication|authorization|auth|login|log in|sign in|sign-in) (required|failed|needed|expired|missing|invalid|again)\b/)
            || text.contains(/\b(please|must|need to) (log ?in|sign ?in|authenticate|run \/?login)\b/)
            || text.contains(/\b(session|token|credentials?) (has |have )?expired\b/)
            || text.contains(/\b(claude auth login|codex login|(http|status) ?401)\b/)
    }
}

public enum AgentError: Error, LocalizedError {
    case exited(String)
    case rpc(String)
    case usageLimit(String, canRetry: Bool)
    case busy
    case notStarted
    case cancelled

    public var errorDescription: String? {
        switch self {
        case .exited(let detail): "The agent stopped. \(detail)"
        case .rpc(let message), .usageLimit(let message, _): message
        case .busy: "The agent is still answering."
        case .notStarted: "The agent hasn't started."
        case .cancelled: "The agent stopped before finishing."
        }
    }
}

/// One agent process with one ACP session, driven over JSON-RPC on stdio.
/// One prompt runs at a time; `cancelTurn()` ends the current one before the next starts.
public actor AgentSession {
    public enum Update: Equatable, Sendable {
        case text(String)
        case activity(String?)
    }

    public struct PromptImage: Equatable, Sendable {
        public let data: Data
        public let mimeType: String

        public init(data: Data, mimeType: String = "image/jpeg") {
            self.data = data
            self.mimeType = mimeType
        }
    }

    public nonisolated let spec: AgentSpec
    private let process: Process
    private let input: FileHandle
    private let output: FileHandle
    private let logURL: URL
    private let allowedTools: [String]
    package typealias ConnectorReview = @MainActor @Sendable (String) async -> Bool
    private var review: ConnectorReview?
    private var connectors: [String: ConnectorCall] = [:]
    private var reviewed: Set<String> = []
    private var reviewing: [String: (id: JSONValue, task: Task<Void, Never>)] = [:]
    private var mcpCalls: [String: (tool: String, input: JSONValue?)] = [:]
    private var activity = ToolActivity()
    private let preconfiguredServers: Set<String>

    private var nextID = 1
    private var pending: [Int: CheckedContinuation<JSONValue, any Error>] = [:]
    private var sessionID: String?
    private var canSteer = false
    package func needsCancelBeforeRedirect(hasReview: Bool) -> Bool {
        turnRequestID != nil && (!canSteer || turn == nil || hasReview || self.review != nil || modelChanged)
    }
    private var modelChanged: Bool {
        modelOptionID.map { turnOptions[$0] != optionValues[$0] } ?? false
    }
    public private(set) var supportsImage = false
    private var steeringID: Int?
    private var turnRequestID: Int?
    private var producedOutput = false
    /// The message the reply is being read from, and one a correction cut off, whose remaining text still arrives.
    private var messageID: String?
    private var cutOffMessageID: String?
    private var requestLimit = Duration.seconds(60)
    private enum ReplyPosition { case start, text, afterTool }
    private var replyPosition = ReplyPosition.start
    private var turn: AsyncThrowingStream<Update, any Error>.Continuation? {
        didSet {
            replyPosition = .start
            unsettledText = ""
            replying = false
        }
    }
    private let repliesOnly: Bool
    /// Text that is narration if a tool call follows it, and the reply if the turn ends.
    private var unsettledText = ""
    private var replying = false
    /// Agents narrate in a line or two, so longer text is a reply worth showing while it's written.
    private static let longestNarration = 280
    private var idleWaiters: [CheckedContinuation<Void, Never>] = []
    private var cancellationTimeout: Task<Void, Never>?
    private var exitError: AgentError?
    /// The session's option values, as the agent last accepted them.
    public private(set) var optionValues: [String: String] = [:]
    /// The option values the latest turn started with. Agents keep them until it ends, whatever is set meanwhile.
    package private(set) var turnOptions: [String: String] = [:]
    private var modelOptionID: String?
    /// Options reported by the agent for each probed or selected model value.
    public private(set) var modelOptions: [String: [SessionOption]] = [:]
    public var hasStopped: Bool { exitError != nil }

    /// The agent may use the listed Hexpert tools without an ACP permission prompt.
    /// Hexpert enforces its own limits and approvals on `ownServers`, so an agent that supports it skips its own review of them.
    /// With `repliesOnly`, what the agent says about its next step is dropped and only its reply is delivered.
    public init(
        spec: AgentSpec, environment: [String: String], logURL: URL, allowedTools: [String] = PermissionPolicy.hexTools,
        ownServers: [MCPServer] = [], repliesOnly: Bool = false
    ) throws {
        self.spec = spec
        self.repliesOnly = repliesOnly
        let codexConfig = spec.runsCodex
            ? try Self.codexConfig(approving: ownServers, extending: environment["CODEX_CONFIG"]) : nil
        preconfiguredServers = codexConfig == nil ? [] : Set(ownServers.map(\.name))
        self.logURL = logURL
        self.allowedTools = allowedTools
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/bin/env")
        process.arguments = [spec.isChatGPT ? ChatGPTHelper.executable.path : spec.command] + spec.args
        process.environment = environment.merging(codexConfig.map { ["CODEX_CONFIG": $0] } ?? [:]) { _, new in new }
        // Claude holds its first reply for every MCP server the user set up, 30 seconds for one that never answers.
        if spec.args.contains(where: { $0.contains("claude-agent-acp") }), environment["MCP_TIMEOUT"] == nil {
            process.environment?["MCP_TIMEOUT"] = "10000"
        }
        let stdin = Pipe()
        let stdout = Pipe()
        process.standardInput = stdin
        process.standardOutput = stdout
        try FileManager.default.createDirectory(at: logURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        FileManager.default.createFile(atPath: logURL.path, contents: nil)
        process.standardError = try FileHandle(forWritingTo: logURL)
        try process.run()
        self.process = process
        self.input = stdin.fileHandleForWriting
        self.output = stdout.fileHandleForReading
    }

    /// The adapter drops approval settings from servers sent over ACP and skips servers its config already defines,
    /// so the only way to set them is to define the servers there.
    static func codexConfig(approving servers: [MCPServer], extending existing: String?) throws -> String? {
        guard !servers.isEmpty else { return nil }
        var config: [String: JSONValue] = [:]
        if let existing {
            guard case .object(let object)? = try? JSONValue.decode(Data(existing.utf8)) else { return nil }
            config = object
        }
        var all: [String: JSONValue] = [:]
        if case .object(let object)? = config["mcp_servers"] { all = object }
        for server in servers {
            all[server.name] = [
                "command": .string(server.command), "args": .array(server.args.map(JSONValue.string)),
                "env": .object(server.env.mapValues(JSONValue.string)), "default_tools_approval_mode": "approve",
            ]
        }
        config["mcp_servers"] = .object(all)
        return String(decoding: try JSONValue.object(config).encoded(), as: UTF8.self)
    }

    /// Opens the session and applies the spec's option values the agent offers. Returns the session's options.
    /// Fails when the agent takes longer than `limit` to answer any step.
    public func start(
        cwd: URL, mcpServers: [MCPServer], probeModels: Bool = false, limit: Duration = .seconds(60)
    ) async throws -> [SessionOption] {
        let usualLimit = requestLimit
        requestLimit = limit
        defer { requestLimit = usualLimit }
        Task { await self.readLoop() }
        let initialized = try await request(
            "initialize",
            [
                "protocolVersion": 1,
                "clientCapabilities": ["fs": ["readTextFile": false, "writeTextFile": false], "terminal": false],
                "clientInfo": ["name": "hexpert", "version": "0.1.0"],
            ]
        )
        canSteer = initialized["_meta"]?["steering"]?["supported"] == true
        supportsImage = initialized["agentCapabilities"]?["promptCapabilities"]?["image"] == true
        let session = try await request(
            "session/new", ["cwd": .string(cwd.path), "mcpServers": .array(mcpServers.filter { !preconfiguredServers.contains($0.name) }.map(\.json))]
        )
        guard let id = session["sessionId"]?.stringValue, !id.isEmpty else { throw AgentError.rpc("session/new returned no session id") }
        sessionID = id
        var options = SessionOption.list(from: session)
        optionValues = SessionOption.values(options)
        modelOptions = [:]

        if let modelOption = options.first(where: { $0.category == "model" }) {
            modelOptionID = modelOption.id
            var currentModel = modelOption.currentValue
            modelOptions[currentModel] = options
            let targetModel = spec.defaultModelValue(in: modelOption)
            if probeModels {
                for choice in spec.selectableModelChoices(in: modelOption)
                where choice.value != currentModel && choice.value != targetModel {
                    do {
                        let reported = try await setOption(modelOption.id, to: choice.value)
                        currentModel = choice.value
                        guard !reported.isEmpty else { break }
                        modelOptions[choice.value] = reported
                        options = reported
                    } catch AgentError.rpc {
                        continue
                    }
                }
            }
            if targetModel != currentModel, modelOption.choices.contains(where: { $0.value == targetModel }) {
                let reported = try await setOption(modelOption.id, to: targetModel)
                currentModel = targetModel
                if !reported.isEmpty {
                    options = reported
                } else if let idx = options.firstIndex(where: { $0.id == modelOption.id }) {
                    options[idx].currentValue = targetModel
                }
            }
            modelOptions[currentModel] = options
        }

        let remainingIDs = options.filter { $0.category != "model" }.map(\.id)
        for optionID in remainingIDs {
            guard let idx = options.firstIndex(where: { $0.id == optionID }),
                let wanted = spec.options[optionID],
                wanted != options[idx].currentValue,
                options[idx].choices.contains(where: { $0.value == wanted })
            else { continue }
            do {
                let reported = try await setOption(optionID, to: wanted)
                if !reported.isEmpty {
                    options = reported
                } else {
                    options[idx].currentValue = wanted
                }
            } catch AgentError.rpc {
                continue
            }
        }
        if let activeModel = options.first(where: { $0.category == "model" })?.currentValue {
            modelOptions[activeModel] = options
        }
        return options
    }

    @discardableResult
    public func setOption(_ id: String, to value: String) async throws -> [SessionOption] {
        guard let sessionID else { throw AgentError.notStarted }
        let result = try await request(
            "session/set_config_option", ["sessionId": .string(sessionID), "configId": .string(id), "value": .string(value)])
        let reported = SessionOption.list(from: result)
        if reported.isEmpty { optionValues[id] = value } else { optionValues = SessionOption.values(reported) }
        return reported
    }

    package func testConnection() async throws -> Duration {
        guard let latency = try await prime("Reply with exactly: ok") else {
            throw AgentError.rpc("The provider finished without replying.")
        }
        return latency
    }

    @discardableResult package func prime(_ text: String) async throws -> Duration? {
        let asked = ContinuousClock.now
        let updates = try prompt(text)
        let id = turnRequestID
        let timeout = Task {
            try? await Task.sleep(for: .seconds(60))
            guard !Task.isCancelled, turnRequestID == id else { return }
            stop(with: .exited("The provider didn’t respond during setup."))
        }
        defer { timeout.cancel() }
        var latency: Duration?
        for try await case .text(let chunk) in updates where latency == nil && !chunk.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            latency = .now - asked
        }
        try Task.checkCancellation()
        return latency
    }

    /// Streams reply text and changes to the current tool activity in order, throwing
    /// `AgentError.cancelled` when `cancelTurn()` cut it short.
    public func prompt(_ text: String, image: PromptImage? = nil) throws -> AsyncThrowingStream<Update, any Error> {
        try prompt(text, image: image, review: nil)
    }

    package func prompt(_ text: String, image: PromptImage? = nil, review: ConnectorReview?) throws -> AsyncThrowingStream<Update, any Error> {
        try Task.checkCancellation()
        if let exitError { throw exitError }
        guard let sessionID else { throw AgentError.notStarted }
        guard turnRequestID == nil else { throw AgentError.busy }
        let (stream, continuation) = AsyncThrowingStream.makeStream(of: Update.self, throwing: (any Error).self)
        let id = takeID()
        turn = continuation
        turnRequestID = id
        turnOptions = optionValues
        self.review = review
        producedOutput = false
        do {
            try send(["jsonrpc": "2.0", "id": .number(Double(id)), "method": "session/prompt",
                      "params": ["sessionId": .string(sessionID), "prompt": .array(promptBlocks(text, image: image))]])
        } catch {
            endTurn(throwing: error)
        }
        return stream
    }

    private func promptBlocks(_ text: String, image: PromptImage?) -> [JSONValue] {
        guard supportsImage, let image, !image.data.isEmpty, image.data.count <= 3_000_000 else {
            return [["type": "text", "text": .string(text)]]
        }
        let dimensions = WindowPixels.dimensions(of: image.data).map { "\nAttached image is \($0)." } ?? ""
        return [
            ["type": "text", "text": .string(text + dimensions)],
            ["type": "image", "data": .string(image.data.base64EncodedString()), "mimeType": .string(image.mimeType)],
        ]
    }

    package struct UnsentCorrection: Error {
        package init() {}
    }

    /// A correction owns the remaining output of the running prompt. Only a proven non-delivery
    /// may be retried as a new prompt, since retrying an accepted instruction could run it twice.
    package func redirect(_ text: String, image: PromptImage? = nil, review: ConnectorReview? = nil) async throws -> AsyncThrowingStream<Update, any Error> {
        try Task.checkCancellation()
        guard exitError == nil else { throw UnsentCorrection() }
        guard turnRequestID != nil else { return try prompt(text, image: image, review: review) }
        guard let sessionID, !needsCancelBeforeRedirect(hasReview: review != nil) else {
            return try await replaceTurn(with: text, image: image, review: review)
        }
        guard steeringID == nil else { throw AgentError.busy }
        let (stream, continuation) = AsyncThrowingStream.makeStream(of: Update.self, throwing: (any Error).self)
        do {
            let result = try await request("_session/steering", [
                "sessionId": .string(sessionID), "prompt": .array(promptBlocks(text, image: image)),
                "_meta": ["steering": ["idleBehavior": "promptRequired"]],
            ]) {
                turn?.finish(throwing: AgentError.cancelled)
                turn = continuation
                activity = ToolActivity()
                mcpCalls.removeAll()
                cutOffMessageID = messageID
            }
            try Task.checkCancellation()
            switch result["outcome"] {
            case "injected": return stream
            case "promptRequired" where result["reason"] == "noRunningTurn":
                return try await replaceTurn(with: text, image: image)
            default:
                throw AgentError.rpc(result["message"]?.stringValue ?? "The provider didn’t confirm the correction. Check the result before retrying.")
            }
        } catch is CancellationError {
            throw AgentError.cancelled
        } catch {
            stop()
            throw error
        }
    }

    private func replaceTurn(with text: String, image: PromptImage? = nil, review: ConnectorReview? = nil) async throws -> AsyncThrowingStream<Update, any Error> {
        guard await cancelTurn() else { throw UnsentCorrection() }
        return try prompt(text, image: image, review: review)
    }

    /// Ends the reply immediately, then waits for the agent to be ready for another prompt.
    /// Returns false if the session needs to be replaced.
    @discardableResult public func cancelTurn() async -> Bool {
        if let steeringID {
            pending.removeValue(forKey: steeringID)?.resume(throwing: CancellationError())
            self.steeringID = nil
        }
        guard let id = turnRequestID, let sessionID else { return exitError == nil }
        if let turn {
            cancelReviews()
            turn.finish(throwing: AgentError.cancelled)
            self.turn = nil
            try? send(["jsonrpc": "2.0", "method": "session/cancel", "params": ["sessionId": .string(sessionID)]])
            cancellationTimeout = Task {
                try? await Task.sleep(for: .seconds(2))
                guard !Task.isCancelled, turnRequestID == id else { return }
                stop(with: .exited("The agent didn't respond to Stop."))
            }
        }
        await withCheckedContinuation { idleWaiters.append($0) }
        return exitError == nil
    }

    public func stop() {
        stop(with: .cancelled)
    }

    private func stop(with error: AgentError) {
        disconnect(error)
        try? input.close()
        if process.isRunning { process.terminate() }
    }

    // MARK: - JSON-RPC

    private func takeID() -> Int {
        defer { nextID += 1 }
        return nextID
    }

    private func request(_ method: String, _ params: JSONValue, onSent: () -> Void = {}) async throws -> JSONValue {
        if let exitError { throw exitError }
        let id = takeID()
        let steering = method == "_session/steering"
        let limit = requestLimit
        if steering { steeringID = id }
        let timeout = Task {
            try? await Task.sleep(for: steering ? .seconds(3) : limit)
            guard !Task.isCancelled, pending[id] != nil else { return }
            stop(with: .exited(steering ? "The correction wasn’t confirmed. Check the result before retrying." : "The provider didn’t respond to \(method)."))
        }
        defer {
            timeout.cancel()
            if steeringID == id { steeringID = nil }
        }
        return try await withTaskCancellationHandler {
            try Task.checkCancellation()
            return try await withCheckedThrowingContinuation { continuation in
                pending[id] = continuation
                do {
                    try send(["jsonrpc": "2.0", "id": .number(Double(id)), "method": .string(method), "params": params])
                    onSent()
                } catch {
                    pending[id] = nil
                    continuation.resume(throwing: error)
                }
            }
        } onCancel: {
            Task { await self.cancelRequest(id) }
        }
    }

    private func cancelRequest(_ id: Int) async {
        guard pending[id] != nil else { return }
        if steeringID == id { await cancelTurn() } else { stop() }
    }

    private func send(_ message: JSONValue) throws {
        var data = try message.encoded()
        data.append(0x0A)
        try input.write(contentsOf: data)
    }

    private func readLoop() async {
        // FileHandle.bytes holds pipe output back until its buffer fills, so replies arrive late or never.
        let chunks = AsyncStream<Data> { continuation in
            output.readabilityHandler = { handle in
                let data = handle.availableData
                if data.isEmpty {
                    handle.readabilityHandler = nil
                    continuation.finish()
                } else {
                    continuation.yield(data)
                }
            }
        }
        var buffer = Data()
        for await chunk in chunks {
            buffer.append(chunk)
            while let newline = buffer.firstIndex(of: 0x0A) {
                receive(String(decoding: buffer[buffer.startIndex..<newline], as: UTF8.self))
                buffer.removeSubrange(buffer.startIndex...newline)
            }
        }
        didExit()
    }

    private func receive(_ line: String) {
        guard let message = try? JSONValue.decode(Data(line.utf8)) else { return }
        let method = message["method"]?.stringValue
        let id = message["id"]

        if let method, let id {
            respond(to: method, id: id, params: message["params"] ?? .null)
        } else if let method {
            if method == "session/update" {
                let source = message["params"]?["sessionId"]?.stringValue
                guard source == sessionID || (source == nil && review == nil && spec.id != "antigravity") else { return }
                handleUpdate(message["params"]?["update"])
            } else if method == "$/cancel_request", let request = message["params"]?["requestId"],
                let call = reviewing.first(where: { $0.value.id == request })?.key
            {
                cancelReview(call)
            }
        } else if case .number(let number)? = id, let requestID = Int(exactly: number) {
            handleResponse(requestID, message)
        }
    }

    private func cancelReview(_ call: String) {
        guard let pending = reviewing.removeValue(forKey: call) else { return }
        pending.task.cancel()
        try? send(["jsonrpc": "2.0", "id": pending.id, "result": ["outcome": ["outcome": "cancelled"]]])
    }

    private func cancelReviews() {
        for call in reviewing.keys { cancelReview(call) }
        connectors.removeAll()
        reviewed.removeAll()
        review = nil
    }

    private func requestReview(id: JSONValue, call: String, params: JSONValue, review: @escaping ConnectorReview) -> Bool {
        let announcement = connectors.removeValue(forKey: call)
        guard !call.isEmpty, let active = turnRequestID, params["sessionId"]?.stringValue == sessionID,
            let connector = ConnectorCall.requested(params, announced: announcement),
            let allow = ConnectorCall.once(params, allow: true),
            let reject = ConnectorCall.once(params, allow: false),
            reviewed.insert(call).inserted else { return false }
        let task = Task {
            guard !Task.isCancelled else { return }
            let approved = await review(connector.summary)
            guard !Task.isCancelled, active == turnRequestID, reviewing.removeValue(forKey: call)?.id == id else { return }
            try? send(["jsonrpc": "2.0", "id": id, "result": approved ? allow : reject])
        }
        reviewing[call] = (id, task)
        return true
    }

    private func antigravityTool(_ call: JSONValue) -> String? {
        guard call["name"] == "call_mcp_tool", call["kind"] == "execute",
            let input = call["rawInput"], call["args"] == input, case .object = input["Arguments"],
            let tool = input["ToolName"]?.stringValue, allowedTools.contains(tool),
            input["ServerName"]?.stringValue == PermissionPolicy.server(for: tool) else { return nil }
        return tool
    }

    private func respond(to method: String, id: JSONValue, params: JSONValue) {
        if method == "session/request_permission" { producedOutput = true }
        let callID = params["toolCall"]?["toolCallId"]?.stringValue
        let reply: JSONValue
        if method == "session/request_permission", turn == nil {
            reply = ["jsonrpc": "2.0", "id": id, "result": ["outcome": ["outcome": "cancelled"]]]
        } else if method == "session/request_permission", let review {
            if let callID, requestReview(id: id, call: callID, params: params, review: review) { return }
            let decision = ConnectorCall.once(params, allow: false) ?? ["outcome": ["outcome": "cancelled"]]
            reply = ["jsonrpc": "2.0", "id": id, "result": decision]
        } else if method == "session/request_permission" {
            let announced = callID.flatMap { mcpCalls.removeValue(forKey: $0) }
            let decision: JSONValue
            if spec.id == "antigravity" {
                let call = params["toolCall"] ?? .null
                let valid = params["sessionId"]?.stringValue == sessionID && announced != nil
                    && antigravityTool(call) == announced?.tool && call["rawInput"] == announced?.input
                decision = ConnectorCall.once(params, allow: valid) ?? ["outcome": ["outcome": "cancelled"]]
            } else {
                decision = PermissionPolicy.response(to: params, allowing: allowedTools, announcedTool: announced?.tool)
            }
            let chosen = decision["outcome"]?["optionId"]?.stringValue ?? decision["outcome"]?["outcome"]?.stringValue ?? "none"
            let toolLabel = params["toolCall"]?["title"]?.stringValue ?? params["toolCall"]?["name"]?.stringValue ?? "nil"
            let toolKind = params["toolCall"]?["kind"]?.stringValue ?? "nil"
            Logger(subsystem: "dev.donnes.hexpert", category: "acp")
                .info("Permission \(self.spec.id, privacy: .public) announced=\(announced?.tool ?? "nil", privacy: .public) title=\(toolLabel, privacy: .public) kind=\(toolKind, privacy: .public) -> \(chosen, privacy: .public)")
            reply = ["jsonrpc": "2.0", "id": id, "result": decision]
        } else {
            reply = ["jsonrpc": "2.0", "id": id, "error": ["code": -32601, "message": .string("\(method) isn't supported")]]
        }
        try? send(reply)
    }

    private func handleUpdate(_ update: JSONValue?) {
        guard turn != nil, let update else { return }
        switch update["sessionUpdate"]?.stringValue {
        case "agent_message_chunk":
            let id = update["messageId"]?.stringValue
            if let id, id == cutOffMessageID { return }
            messageID = id
            producedOutput = true
            if update["content"]?["type"] == "text", let text = update["content"]?["text"]?.stringValue, !text.isEmpty {
                guard repliesOnly, !replying else { return deliver(text) }
                unsettledText += text
                if unsettledText.count > Self.longestNarration { deliverUnsettledText() }
            }
        case "tool_call", "tool_call_update":
            producedOutput = true
            guard let id = update["toolCallId"]?.stringValue else { return }
            if update["sessionUpdate"] == "tool_call" {
                unsettledText = ""
                replying = false
            }
            if replyPosition == .text, update["sessionUpdate"] == "tool_call" { replyPosition = .afterTool }
            let previous = activity.current
            let status = update["status"]?.stringValue
            if review != nil {
                if update["sessionUpdate"] == "tool_call", !["completed", "failed", "cancelled"].contains(status) {
                    cancelReview(id)
                    connectors[id] = ConnectorCall(announcement: update)
                } else if update["rawInput"] != nil || update["name"] != nil || ["completed", "failed", "cancelled"].contains(status) {
                    connectors[id] = nil
                    cancelReview(id)
                }
            }
            if status == "completed" || status == "failed" || status == "cancelled" {
                mcpCalls[id] = nil
                activity.finish(id)
            } else {
                let start = update["sessionUpdate"] == "tool_call"
                if start {
                    mcpCalls[id] = nil
                    if spec.id == "antigravity" {
                        if !id.isEmpty, let tool = antigravityTool(update) {
                            mcpCalls[id] = (tool, update["rawInput"])
                        }
                    } else if update["_meta"]?["is_mcp_tool_call"] == true, let tool = update["rawInput"]?["tool"]?.stringValue,
                        update["rawInput"]?["server"]?.stringValue == PermissionPolicy.server(for: tool), allowedTools.contains(tool)
                    {
                        mcpCalls[id] = (tool, nil)
                    }
                }
                let tool = mcpCalls[id]?.tool ?? PermissionPolicy.namedTool(in: update, allowing: allowedTools)
                if start || tool != nil { activity.track(id, tool: tool) }
            }
            if activity.current != previous { turn?.yield(.activity(activity.current)) }
        default: break
        }
    }

    private func deliver(_ text: String) {
        let separate = replyPosition == .afterTool && text.first?.isWhitespace == false
        turn?.yield(.text(separate ? "\n\n" + text : text))
        replyPosition = text.last?.isWhitespace == true ? .start : .text
    }

    private func deliverUnsettledText() {
        guard !unsettledText.isEmpty else { return }
        replying = true
        deliver(unsettledText)
        unsettledText = ""
    }

    private static func isUsageLimit(_ reason: String) -> Bool {
        let text = reason.lowercased().replacingOccurrences(of: "_", with: " ").replacingOccurrences(of: "-", with: " ")
        return text.contains(/\b(rate|usage|weekly|daily|monthly|hourly|session|spending|credit)\s+limit\b/)
            || text.contains(/\b(hit|reached|exceeded)\b.*\blimit\b/)
            || text.contains(/\bout\s+of\b.*\bcredits?\b/)
            || text.contains(/\bquota\b.*\b(exceeded|exhausted|reached|limit)\b/)
            || text.contains(/\b(insufficient|exceeded)\b.*\b(quota|credits?)\b/)
            || text.contains("too many requests")
            || text.contains("credit balance is too low")
    }

    private static func strings(in value: JSONValue?) -> [String] {
        switch value {
        case .string(let s): [s]
        case .array(let items): items.flatMap { strings(in: $0) }
        case .object(let fields): fields.values.flatMap { strings(in: $0) }
        default: []
        }
    }

    private func handleResponse(_ id: Int, _ message: JSONValue) {
        let error = message["error"].map { error -> AgentError in
            let data = error["data"]
            let message = error["message"]?.stringValue ?? "The agent returned an error."
            let detail = data?["message"]?.stringValue ?? data?.stringValue
            let reasons = [message] + Self.strings(in: data)
            if error["code"] == 429 || data?["status"] == 429 || data?["code"] == 429 || reasons.contains(where: Self.isUsageLimit) {
                return .usageLimit(detail ?? message, canRetry: id != turnRequestID || !producedOutput)
            }
            return .rpc(detail ?? message)
        }
        if id == turnRequestID {
            let cancelled = message["result"]?["stopReason"]?.stringValue == "cancelled"
            endTurn(throwing: error ?? (cancelled ? AgentError.cancelled : nil))
        } else if let continuation = pending.removeValue(forKey: id) {
            if let error { continuation.resume(throwing: error) } else { continuation.resume(returning: message["result"] ?? .null) }
        }
    }

    private func endTurn(throwing error: (any Error)?) {
        cancelReviews()
        cancellationTimeout?.cancel()
        cancellationTimeout = nil
        mcpCalls.removeAll()
        activity = ToolActivity()
        if error == nil { deliverUnsettledText() }
        turn?.finish(throwing: error)
        turn = nil
        turnRequestID = nil
        let waiters = idleWaiters
        idleWaiters = []
        for waiter in waiters { waiter.resume() }
    }

    private func didExit() {
        guard exitError == nil else { return }
        let tail = (try? String(contentsOf: logURL, encoding: .utf8))?
            .split(whereSeparator: \.isNewline).suffix(3).joined(separator: " ") ?? ""
        disconnect(.exited(tail.isEmpty ? "See \(logURL.path)." : String(tail.prefix(300))))
    }

    private func disconnect(_ error: AgentError) {
        guard exitError == nil else { return }
        exitError = error
        for continuation in pending.values { continuation.resume(throwing: error) }
        pending = [:]
        endTurn(throwing: error)
    }
}
