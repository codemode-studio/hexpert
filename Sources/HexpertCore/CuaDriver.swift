import Foundation

@MainActor protocol WindowDriver {
    var isRunning: Bool { get }
    func start(window: ComputerWindow, inputs: [String], showCursor: Bool) async throws
    func call(_ tool: String, arguments: [String: JSONValue]) async throws -> JSONValue
    func stop()
}

extension WindowDriver {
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
            throw ToolError("The Computer Use helper is missing. Reinstall Hexpert.")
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
        if result["isError"] == true {
            let structured = result["structuredContent"]
            let reason = structured?["refusal"]?["message"]?.stringValue
                ?? structured?["message"]?.stringValue
                ?? result["content"]?.arrayValue?.first?["text"]?.stringValue
            throw ToolError(reason ?? "That control is unavailable. Read the window again.")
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
