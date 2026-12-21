import Foundation

package enum InputDelivery: String {
    case background, foreground

    package enum Requirement { case window, foreground, activate, ask }
    package typealias Prepare = @MainActor (ComputerWindow, Requirement) async throws -> InputDelivery

    package static let windowScoped: Prepare = { _, requirement in
        switch requirement {
        case .window: .background
        case .foreground, .activate: .foreground
        case .ask: throw DesktopBlock.needsForeground
        }
    }

    static func requirement(_ tool: String, _ input: [String: JSONValue], in window: ComputerWindow) -> Requirement {
        switch tool {
        case "bring_to_front": return .activate
        case "drag": return .foreground
        case "click": return input["modifier"] != nil ? .foreground : .window
        case "type_text": return window.isElectron ? .foreground : .window
        case "hotkey":
            let keys = input["keys"]?.arrayValue?.compactMap { $0.stringValue?.lowercased() } ?? []
            return keys.contains("cmd") && ["n", "o", "c", "x", "v"].contains(keys.last ?? "") ? .foreground : .window
        default: return .window
        }
    }
}

enum InputRefusal: LocalizedError {
    case backgroundUnavailable(String)
    case keyboardFocus(String)

    var errorDescription: String? {
        switch self {
        case .backgroundUnavailable(let message), .keyboardFocus(let message): message
        }
    }
}

@MainActor protocol WindowDriver: Sendable {
    var isRunning: Bool { get }
    func start(window: ComputerWindow, inputs: [String], showCursor: Bool) async throws
    func call(_ tool: String, arguments: [String: JSONValue]) async throws -> JSONValue
    func stop()
}

extension WindowDriver {
    func read(
        _ window: ComputerWindow, query: String?, maxElements: Int = 400, since: String? = nil, previous: WindowSnapshot? = nil
    ) async throws -> WindowSnapshot {
        var arguments = window.target
        arguments["include_screenshot"] = false
        arguments["tree_format"] = "both"
        arguments["max_elements"] = .number(Double(maxElements))
        if let query, !query.isEmpty { arguments["query"] = .string(query) }
        if let since, previous != nil { arguments["since"] = .string(since) }
        let result = try await call("get_window_state", arguments: arguments)
        return try WindowSnapshot(window: window, query: query, state: result["structuredContent"], previous: previous)
    }

    func send(
        _ tool: String, arguments: [String: JSONValue], to window: ComputerWindow, matching action: WindowSnapshot.Action? = nil,
        prepare: InputDelivery.Prepare, validate: () async throws -> Void
    ) async throws -> JSONValue {
        func dispatch(_ delivery: InputDelivery, retrying: Bool = false) async throws -> JSONValue {
            try await validate()
            var input = arguments
            if retrying { input["capture_id"] = nil }
            if let action, delivery == .foreground {
                let fresh = try await read(window, query: action.query)
                let checked = try action.input(in: fresh)
                input["element_token"] = checked["element_token"]
                input["ui_tree_revision"] = checked["ui_tree_revision"]
                try await validate()
            }
            if !["set_value", "bring_to_front", "move_cursor", "set_window_frame", "zoom"].contains(tool) {
                input["delivery_mode"] = .string(delivery.rawValue)
            }
            try Task.checkCancellation()
            return try await call(tool, arguments: input)
        }
        try Task.checkCancellation()
        let delivery = try await prepare(window, InputDelivery.requirement(tool, arguments, in: window))
        do {
            return try await dispatch(delivery)
        } catch InputRefusal.backgroundUnavailable where delivery == .background {
            guard tool != "set_value",
                action != nil || ["hotkey", "press_key", "scroll", "drag", "invoke_menu", "click"].contains(tool)
            else {
                throw DesktopBlock.needsForeground
            }
            try await validate()
            guard try await prepare(window, .ask) == .foreground else { throw DesktopBlock.needsForeground }
            return try await dispatch(.foreground, retrying: true)
        }
    }

    func start(window: ComputerWindow, input: String?, showCursor: Bool) async throws {
        try await start(window: window, inputs: [input].compactMap { $0 }, showCursor: showCursor)
    }
}

/// An embedded Cua process restricted to one window and at most one approved input.
@MainActor final class CuaDriver: WindowDriver {
    private let executable: URL
    private var process: Process?
    private var lifetime: Pipe?
    private var socket: String?

    init(executable: URL) { self.executable = executable }

    var isRunning: Bool { process?.isRunning == true }

    func start(window: ComputerWindow, inputs: [String], showCursor: Bool) async throws {
        try Task.checkCancellation()
        let files = FileManager.default
        guard files.isExecutableFile(atPath: executable.path) else {
            throw DesktopBlock.missingHelper
        }
        let folder = files.temporaryDirectory.appending(path: "cua-\(UUID().uuidString.prefix(12))")
        let path = folder.appending(path: "driver.sock").path
        let manifest = folder.appending(path: "access.json")
        let tools = ["get_window_state"] + inputs
        let policy: JSONValue = [
            "version": 3, "expires_after": "2m", "idle_timeout": "1m",
            "allow": ["tools": .array(tools.map(JSONValue.string))],
            "resources": ["desktop": ["display": false, "windows": [.object(window.target)]]],
        ]
        try files.createDirectory(at: folder, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        let child = Process()
        let pipe = Pipe()
        child.executableURL = executable
        child.currentDirectoryURL = folder
        child.arguments = [
            "serve", "--embedded", "--socket", path, "--pid-file", folder.appending(path: "driver.pid").path,
            "--permission-mode", "bounded", "--capability-manifest", manifest.path, "--approve-capability-manifest",
            "--no-automation-prompts",
        ] + (showCursor && !inputs.isEmpty ? [] : ["--no-overlay"])
        child.environment = [
            "HOME": folder.path, "CFFIXED_USER_HOME": folder.path, "TMPDIR": folder.path, "PATH": "/usr/bin:/bin",
            "CUA_DRIVER_RS_HOME": folder.path, "CUA_DRIVER_EMBEDDED": "1", "CUA_DRIVER_PARENT_LIVENESS_STDIN": "1",
            "CUA_DRIVER_HOST_BUNDLE_ID": Bundle.main.bundleIdentifier ?? "dev.donnes.hexpert",
            "CUA_DRIVER_RS_TELEMETRY_ENABLED": "false", "DO_NOT_TRACK": "1", "CUA_DRIVER_DISABLE_SCREENCAPTURE": "1",
        ]
        child.standardInput = pipe
        child.standardOutput = FileHandle.nullDevice
        child.standardError = FileHandle.nullDevice
        child.terminationHandler = { _ in try? FileManager.default.removeItem(at: folder) }
        do {
            try policy.encoded().write(to: manifest, options: .atomic)
            try child.run()
        } catch {
            try? files.removeItem(at: folder)
            throw error
        }
        process = child
        lifetime = pipe
        socket = path
        let deadline = ContinuousClock.now + .seconds(5)
        do {
            while child.isRunning && process === child && ContinuousClock.now < deadline {
                try Task.checkCancellation()
                if files.fileExists(atPath: path) { return }
                try await Task.sleep(for: .milliseconds(15))
            }
            throw ToolError("The Computer Use helper couldn't start.")
        } catch {
            if process === child { stop() }
            throw error
        }
    }

    func call(_ tool: String, arguments: [String: JSONValue]) async throws -> JSONValue {
        try Task.checkCancellation()
        guard let socket, let child = process, child.isRunning else { throw ToolError("Computer Use has stopped.") }
        // Cua's local transport accepts a single newline-delimited request per connection.
        let request: JSONValue = ["method": "call", "name": .string(tool), "args": .object(arguments), "session_id": "hexpert"]
        let reply: JSONValue
        do {
            reply = try await withTaskCancellationHandler {
                try await LocalListener.request(request, at: socket, timeout: 12, maxReplyBytes: 8_388_608)
            } onCancel: {
                Task { @MainActor [weak self] in
                    if self?.process === child { self?.stop() }
                }
            }
        } catch {
            try Task.checkCancellation()
            throw ToolError("The Computer Use helper didn't respond. Check the window before trying again.")
        }
        try Task.checkCancellation()
        guard process === child, reply["ok"] == true, let result = reply["result"] else {
            throw ToolError("Computer Use couldn't reach that window.")
        }
        return try Self.checkedResult(result, tool: tool)
    }

    static func checkedResult(_ result: JSONValue, tool: String) throws -> JSONValue {
        let structured = result["structuredContent"]
        let effect = structured?["effect"]
        if result["isError"] == true || effect == "refused" || effect == "partial" {
            let refusal = structured?["refusal"]
            let reason = refusal?["message"]?.stringValue
                ?? structured?["message"]?.stringValue
                ?? result["content"]?.arrayValue?.first?["text"]?.stringValue
                ?? "That control is unavailable. Read the window again."
            if effect == nil || effect == "refused" {
                if (refusal?["code"] ?? structured?["code"]) == "background_unavailable" {
                    throw InputRefusal.backgroundUnavailable(reason)
                }
                if tool == "type_text", refusal != nil || effect == "refused",
                    reason.contains("did not acquire keyboard focus"), reason.hasSuffix("no key was dispatched") {
                    throw InputRefusal.keyboardFocus(reason)
                }
            }
            throw ToolError(reason)
        }
        return result
    }

    func stop() {
        try? lifetime?.fileHandleForWriting.close()
        if let process, process.isRunning { process.terminate() }
        lifetime = nil
        process = nil
        socket = nil
    }
}
