import Foundation

/// Carries approval requests from the actions server, which runs under an agent, to the Hexpert app that shows
/// them: one JSON line each way over a Unix socket that only this user can open.
public final class ApprovalListener: Sendable {
    public static let environmentKey = "HEXPERT_APPROVALS"

    private let listener: LocalListener
    public var path: String { listener.path }

    /// Starts answering requests on `path` with `decide`, replacing a stale socket file left there.
    package init(
        path: String, isActive: @escaping @Sendable (String) async -> Bool = { _ in false },
        ask: @escaping @Sendable (UserQuestion) async -> Bool = { _ in false },
        learn: @escaping @Sendable (HabitChange) async throws -> Habit? = { _ in throw ToolError("Hexpert can't save habits here.") },
        monitor: @escaping @Sendable (MonitorRequest) async throws -> String = { _ in throw ToolError("Hexpert can't monitor anything here.") },
        goIdle: @escaping @Sendable (IdleRequest) async throws -> Void = { _ in throw ToolError("Hexpert isn't listening here.") },
        annotate: @escaping @Sendable (AnnotationRequest) async throws -> Void = { _ in throw ToolError("Hexpert can't record here.") },
        arrange: @escaping @Sendable (RepliesRequest) async throws -> String = { _ in throw ToolError("Hexpert has no replies on screen.") },
        decide: @escaping @Sendable (ApprovalRequest) async throws -> Bool
    ) throws {
        listener = try LocalListener(path: path) { data in
            if let check = try? JSONDecoder().decode(AssistantMCP.Check.self, from: data) {
                return ["active": .bool(await isActive(check.request))]
            }
            if let question = try? JSONDecoder().decode(UserQuestion.self, from: data) {
                return ["asked": .bool(await ask(question))]
            }
            if let change = try? JSONDecoder().decode(HabitChange.self, from: data) {
                return ["learned": try await learn(change).map { .string($0.id) } ?? .null]
            }
            if let request = try? JSONDecoder().decode(MonitorRequest.self, from: data) {
                return ["monitor": .string(try await monitor(request))]
            }
            if let request = try? JSONDecoder().decode(IdleRequest.self, from: data) {
                try await goIdle(request)
                return ["idle": true]
            }
            if let request = try? JSONDecoder().decode(AnnotationRequest.self, from: data) {
                try await annotate(request)
                return ["annotating": true]
            }
            if let request = try? JSONDecoder().decode(RepliesRequest.self, from: data) {
                return ["replies": .string(try await arrange(request))]
            }
            let request = try JSONDecoder().decode(ApprovalRequest.self, from: data)
            return ["approved": .bool(try await decide(request))]
        }
    }

    public func stop() { listener.stop() }
}

final class LocalListener: Sendable {
    let path: String
    private let socket: Int32

    init(path: String, handle: @escaping @Sendable (Data) async throws -> JSONValue) throws {
        if let attributes = try? FileManager.default.attributesOfItem(atPath: path),
            attributes[.type] as? FileAttributeType == .typeSocket {
            if let active = try? Self.socket(path, Darwin.connect) {
                close(active)
                throw ToolError("Another instance of Hexpert is already listening.")
            }
            unlink(path)
        }
        let socket = try Self.socket(path, Darwin.bind)
        chmod(path, 0o600)
        guard listen(socket, 8) == 0 else {
            close(socket)
            unlink(path)
            throw ToolError("Couldn't listen for requests: \(String(cString: strerror(errno))).")
        }
        self.path = path
        self.socket = socket
        Thread.detachNewThread {
            while true {
                let connection = accept(socket, nil, nil)
                guard connection >= 0 else { return }
                Self.configure(connection, timeout: 5)
                DispatchQueue.global(qos: .userInitiated).async {
                    var user = uid_t()
                    var group = gid_t()
                    guard getpeereid(connection, &user, &group) == 0, user == geteuid(), let line = Self.readLine(connection) else {
                        close(connection)
                        return
                    }
                    Task {
                        let reply: JSONValue
                        do { reply = try await handle(line) }
                        catch { reply = ["error": .string(error.localizedDescription)] }
                        DispatchQueue.global(qos: .userInitiated).async {
                            Self.writeLine(connection, reply)
                            close(connection)
                        }
                    }
                }
            }
        }
    }

    func stop() {
        shutdown(socket, SHUT_RDWR)
        close(socket)
        unlink(path)
    }

    static func request(
        _ request: some Encodable & Sendable, at path: String, timeout: Int = 150, maxReplyBytes: Int = 65_536
    ) async throws -> JSONValue {
        try Task.checkCancellation()
        return try await withCheckedThrowingContinuation { continuation in
            DispatchQueue.global(qos: .userInitiated).async {
                continuation.resume(with: Result {
                    try exchange(request, at: path, timeout: timeout, maxReplyBytes: maxReplyBytes)
                })
            }
        }
    }

    private static func exchange(_ request: some Encodable, at path: String, timeout: Int, maxReplyBytes: Int) throws -> JSONValue {
        let fd = try socket(path, Darwin.connect, timeout: timeout)
        defer { close(fd) }
        writeLine(fd, request)
        guard let line = readLine(fd, limit: maxReplyBytes) else { throw ToolError("Hexpert didn't respond.") }
        let reply = try JSONValue.decode(line)
        if let message = reply["error"]?.stringValue { throw ToolError(message) }
        return reply
    }

    private static func configure(_ fd: Int32, timeout: Int) {
        var one: Int32 = 1
        var time = timeval(tv_sec: timeout, tv_usec: 0)
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, socklen_t(MemoryLayout.size(ofValue: one)))
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &time, socklen_t(MemoryLayout.size(ofValue: time)))
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &time, socklen_t(MemoryLayout.size(ofValue: time)))
        _ = fcntl(fd, F_SETFD, FD_CLOEXEC)
    }

    private static func socket(
        _ path: String, _ connect: (Int32, UnsafePointer<sockaddr>, socklen_t) -> Int32, timeout: Int = 150
    ) throws -> Int32 {
        var address = sockaddr_un()
        address.sun_family = sa_family_t(AF_UNIX)
        let bytes = Array(path.utf8)
        guard bytes.count < MemoryLayout.size(ofValue: address.sun_path) else { throw ToolError("The socket path is too long: \(path).") }
        withUnsafeMutableBytes(of: &address.sun_path) { $0.copyBytes(from: bytes + [0]) }
        let fd = Darwin.socket(AF_UNIX, SOCK_STREAM, 0)
        guard fd >= 0 else { throw ToolError("Couldn't open a socket: \(String(cString: strerror(errno))).") }
        configure(fd, timeout: timeout)
        let result = withUnsafePointer(to: &address) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { connect(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) }
        }
        guard result == 0 else {
            close(fd)
            throw ToolError("Couldn't reach Hexpert. Open the app and try again.")
        }
        return fd
    }

    private static func readLine(_ fd: Int32, limit: Int = 65_536) -> Data? {
        var data = Data()
        var buffer = [UInt8](repeating: 0, count: 16_384)
        while data.count < limit {
            let count = read(fd, &buffer, min(buffer.count, limit - data.count))
            if count < 0 && errno == EINTR { continue }
            guard count > 0 else { return nil }
            let chunk = buffer.prefix(count)
            if let end = chunk.firstIndex(of: 0x0A) {
                data.append(contentsOf: chunk[..<end])
                return data
            }
            data.append(contentsOf: chunk)
        }
        return nil
    }

    private static func writeLine(_ fd: Int32, _ value: some Encodable) {
        guard var data = try? JSONEncoder().encode(value) else { return }
        data.append(0x0A)
        data.withUnsafeBytes { bytes in
            guard let base = bytes.baseAddress else { return }
            var offset = 0
            while offset < bytes.count {
                let count = write(fd, base.advanced(by: offset), bytes.count - offset)
                if count < 0 && errno == EINTR { continue }
                guard count > 0 else { return }
                offset += count
            }
        }
    }
}

/// Asks the Hexpert app listening at `path`, and waits for the user's answer.
public struct SocketApprover: Approver, HabitLearner, MonitorKeeper, Idler, ScreenAnnotator, ReplyKeeper {
    let path: String

    public init(path: String) {
        self.path = path
    }

    @concurrent public func approve(_ request: ApprovalRequest) async throws -> Bool {
        try await LocalListener.request(request, at: path)["approved"]?.boolValue == true
    }

    @concurrent public func ask(_ question: UserQuestion) async throws -> Bool {
        try await LocalListener.request(question, at: path)["asked"]?.boolValue == true
    }

    @concurrent package func learn(_ change: HabitChange) async throws -> String? {
        try await LocalListener.request(change, at: path)["learned"]?.stringValue
    }

    @concurrent package func goIdle(_ request: IdleRequest) async throws {
        _ = try await LocalListener.request(request, at: path)
    }

    @concurrent package func annotate(_ request: AnnotationRequest) async throws {
        _ = try await LocalListener.request(request, at: path)
    }

    @concurrent package func arrange(_ request: RepliesRequest) async throws -> String {
        guard let reply = try await LocalListener.request(request, at: path)["replies"]?.stringValue else { throw ToolError("Hexpert didn't respond.") }
        return reply
    }

    @concurrent package func monitor(_ request: MonitorRequest) async throws -> String {
        guard let reply = try await LocalListener.request(request, at: path)["monitor"]?.stringValue else { throw ToolError("Hexpert didn't respond.") }
        return reply
    }
}
