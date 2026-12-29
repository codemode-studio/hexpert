import Foundation

/// The bundled `hexpert-chatgpt`, which signs in with ChatGPT and runs Codex on the user's plan.
package struct ChatGPTHelper: Sendable {
    package enum Command: String, Sendable {
        case status, signIn = "sign-in", signOut = "sign-out", remove
    }

    package enum Event: Equatable, Sendable {
        case open(URL)
        case progress(percent: Int)
        case authorized
        case status(signedIn: Bool, email: String?)

        init?(_ line: String) throws {
            let message = try JSONValue.decode(Data(line.utf8))
            switch message["event"]?.stringValue {
            case "open":
                guard let url = message["url"]?.stringValue.flatMap({ URL(string: $0) }), url.scheme == "https" else { return nil }
                self = .open(url)
            case "progress":
                guard case .number(let percent)? = message["percent"] else { return nil }
                self = .progress(percent: Int(percent))
            case "authorized": self = .authorized
            case "status": self = .status(signedIn: message["signedIn"] == true, email: message["email"]?.stringValue)
            case "failed": throw ToolError(message["message"]?.stringValue ?? "ChatGPT sign-in failed.")
            default: return nil
            }
        }
    }

    package static let executable = Bundle.main.bundleURL.appending(path: "Contents/Helpers/\(AgentSpec.chatGPT.command)")

    private let executable: URL

    package init(executable: URL = Self.executable) {
        self.executable = executable
    }

    /// Runs one command to its end, handing over what it reports. Cancelling the task stops it.
    package func run(_ command: Command, receive: (Event) -> Void) async throws {
        let process = Process()
        let input = Pipe()
        let output = Pipe()
        process.executableURL = executable
        process.arguments = [command.rawValue]
        process.standardInput = input
        process.standardOutput = output
        process.standardError = FileHandle.nullDevice
        // FileHandle.bytes holds pipe output back until its buffer fills, so read via readabilityHandler.
        let chunks = AsyncStream<Data> { continuation in
            output.fileHandleForReading.readabilityHandler = { handle in
                let data = handle.availableData
                if data.isEmpty {
                    handle.readabilityHandler = nil
                    continuation.finish()
                } else {
                    continuation.yield(data)
                }
            }
        }
        // The helper stops when its input closes, so it can't outlive the app.
        defer { try? input.fileHandleForWriting.close() }
        try process.run()
        try await withTaskCancellationHandler {
            var buffer = Data()
            for await chunk in chunks {
                buffer.append(chunk)
                while let newline = buffer.firstIndex(of: 0x0A) {
                    let line = String(decoding: buffer[buffer.startIndex..<newline], as: UTF8.self)
                    buffer.removeSubrange(buffer.startIndex...newline)
                    if let event = try Event(line) { receive(event) }
                }
            }
        } onCancel: {
            process.terminate()
        }
        try Task.checkCancellation()
    }
}
