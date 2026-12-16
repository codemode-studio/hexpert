import CryptoKit
import Darwin
import Foundation
import Testing

@testable import HexpertCore

struct DecisionEngineTests {
    @Test func `parses all local router responses and falls back to delegate on incomplete payloads`() {
        let quit = DecisionResult.parse([
            "action": "quit_app", "appId": "ai.opencode.desktop", "appName": "OpenCode",
            "force": false, "source": "rules", "confidence": .number(1.0), "latencyMs": .number(0.2),
        ])
        #expect(quit.decision == .quitApp(id: "ai.opencode.desktop", name: "OpenCode", force: false))
        #expect(quit.source == "rules")

        let open = DecisionResult.parse([
            "action": "open_app", "appId": "com.spotify.client", "appName": "Spotify",
            "source": "systemone", "confidence": .number(0.94), "latencyMs": .number(148.5),
        ])
        #expect(open.decision == .openApp(id: "com.spotify.client", name: "Spotify"))

        #expect(DecisionResult.parse(["action": "start_recording"]).decision == .startRecording)
        #expect(DecisionResult.parse(["action": "stop_recording"]).decision == .stopRecording)
        #expect(DecisionResult.parse(["action": "ignore"]).decision == .ignore)
        #expect(DecisionResult.parse(["action": "quit_app"]).decision == .delegate)
        #expect(DecisionResult.parse(["action": "delegate"]).decision == .delegate)
    }

    @Test func `communicates with a stdio decision helper and falls back cleanly after stop`() async throws {
        let script = FileManager.default.temporaryDirectory.appending(path: "fake-decide-\(UUID()).sh")
        defer { try? FileManager.default.removeItem(at: script) }
        let body = #"""
            #!/bin/sh
            i=0
            while IFS= read -r line; do
              i=$((i + 1))
              case "$line" in
                *configure*) echo "{\"id\":$i,\"result\":{\"modelReady\":false}}" ;;
                *"Stop OpenCode"*) echo "{\"id\":$i,\"result\":{\"action\":\"quit_app\",\"appId\":\"ai.opencode.desktop\",\"appName\":\"OpenCode\",\"force\":false,\"source\":\"rules\",\"confidence\":1,\"latencyMs\":0.2}}" ;;
                *) echo "{\"id\":$i,\"result\":{\"action\":\"delegate\",\"source\":\"fallback\",\"confidence\":1,\"latencyMs\":0.1}}" ;;
              esac
            done
            """#
        try Data(body.utf8).write(to: script)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: script.path)

        let engine = try DecisionEngine(executable: script)
        let ready = try await engine.configure(llamaServerPath: nil, modelPath: nil)
        #expect(!ready)

        let apps = [DecisionApp(id: "ai.opencode.desktop", name: "OpenCode", running: true, background: true)]
        let hit = await engine.decide(
            text: "Stop OpenCode from running in background", apps: apps, recordingActive: false, meetingsEnabled: true)
        #expect(hit.decision == .quitApp(id: "ai.opencode.desktop", name: "OpenCode", force: false))

        let miss = await engine.decide(
            text: "Explain why this build failed", apps: apps, recordingActive: false, meetingsEnabled: true)
        #expect(miss.decision == .delegate)

        await engine.stop()
        let afterStop = await engine.decide(
            text: "Stop OpenCode", apps: apps, recordingActive: false, meetingsEnabled: true)
        #expect(afterStop == .delegateFallback)
    }

    @Test func `downloads, verifies checksums, extracts llama-server, installs model and removes cleanly`() async throws {
        let root = FileManager.default.temporaryDirectory.appending(path: "decision-store-\(UUID())")
        defer { try? FileManager.default.removeItem(at: root) }

        let archive = try makeFakeLlamaArchive(in: root)
        let modelData = Data("GGUF-fake-d1-2b-weights".utf8)
        let server = try LocalHTTPFixture(routes: [
            "/llama.tar.gz": archive,
            "/model.gguf": modelData,
        ])
        defer { server.stop() }

        let spec = DecisionModelSpec(
            name: "d1-2B",
            llamaServerURL: URL(string: "http://127.0.0.1:\(server.port)/llama.tar.gz")!,
            llamaServerSHA256: sha256Hex(archive),
            llamaServerBytes: Int64(archive.count),
            modelURL: URL(string: "http://127.0.0.1:\(server.port)/model.gguf")!,
            modelSHA256: sha256Hex(modelData),
            modelBytes: Int64(modelData.count),
            modelFilename: "d1-2B-Q4_K_M.gguf"
        )
        let store = DecisionModelStore(root: root.appending(path: "installed"), spec: spec, allowLoopbackHTTP: true)
        #expect(store.installed == nil)

        let seenStages = LockedBox<[String]>([])
        let installed = try await store.install { progress in
            switch progress {
            case .downloading(let stage, _), .verifying(let stage):
                seenStages.withLock { $0.append(stage) }
            }
        }
        #expect(FileManager.default.isExecutableFile(atPath: installed.llamaServer.path))
        #expect(try Data(contentsOf: installed.model) == modelData)
        #expect(store.installed == installed)
        #expect(seenStages.withLock { $0.contains("llama-server") && $0.contains("d1-2B") })

        try store.remove()
        #expect(store.installed == nil)
    }

    @Test func `rejects a corrupted decision model download without leaving files installed`() async throws {
        let root = FileManager.default.temporaryDirectory.appending(path: "decision-bad-\(UUID())")
        defer { try? FileManager.default.removeItem(at: root) }

        let archive = try makeFakeLlamaArchive(in: root)
        let modelData = Data("tampered-weights".utf8)
        let server = try LocalHTTPFixture(routes: [
            "/llama.tar.gz": archive,
            "/model.gguf": modelData,
        ])
        defer { server.stop() }

        let spec = DecisionModelSpec(
            name: "d1-2B",
            llamaServerURL: URL(string: "http://127.0.0.1:\(server.port)/llama.tar.gz")!,
            llamaServerSHA256: sha256Hex(archive),
            llamaServerBytes: Int64(archive.count),
            modelURL: URL(string: "http://127.0.0.1:\(server.port)/model.gguf")!,
            modelSHA256: String(repeating: "0", count: 64),
            modelBytes: Int64(modelData.count),
            modelFilename: "d1-2B-Q4_K_M.gguf"
        )
        let store = DecisionModelStore(root: root.appending(path: "installed"), spec: spec, allowLoopbackHTTP: true)
        await #expect(throws: HexEngineError.self) {
            _ = try await store.install()
        }
        #expect(store.installed == nil)
    }

    private func sha256Hex(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    private func makeFakeLlamaArchive(in root: URL) throws -> Data {
        let staging = root.appending(path: "tar-src")
        let inner = staging.appending(path: "llama-b13373")
        try FileManager.default.createDirectory(at: inner, withIntermediateDirectories: true)
        let bin = inner.appending(path: "llama-server")
        try Data("#!/bin/sh\nexit 0\n".utf8).write(to: bin)
        try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: bin.path)
        let out = root.appending(path: "llama.tar.gz")
        let tar = Process()
        tar.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
        tar.arguments = ["-czf", out.path, "-C", staging.path, "llama-b13373"]
        try tar.run()
        tar.waitUntilExit()
        #expect(tar.terminationStatus == 0)
        return try Data(contentsOf: out)
    }
}

private final class LockedBox<Value>: @unchecked Sendable {
    private let lock = NSLock()
    private var value: Value
    init(_ value: Value) { self.value = value }
    func withLock<T>(_ body: (inout Value) -> T) -> T { lock.withLock { body(&value) } }
}

/// Minimal loopback HTTP/1.1 fixture for testing `URLSession` downloads without network access.
private final class LocalHTTPFixture: @unchecked Sendable {
    let port: UInt16
    private let listenFD: Int32
    private let routes: [String: Data]
    private var thread: Thread?

    init(routes: [String: Data]) throws {
        self.routes = routes
        let fd = Darwin.socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { throw POSIXError(.EIO) }
        var reuse: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, socklen_t(MemoryLayout<Int32>.size))
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = 0
        addr.sin_addr = in_addr(s_addr: inet_addr("127.0.0.1"))
        let bound = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) }
        }
        guard bound == 0, Darwin.listen(fd, 8) == 0 else {
            Darwin.close(fd)
            throw POSIXError(.EADDRINUSE)
        }
        var actual = sockaddr_in()
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        _ = withUnsafeMutablePointer(to: &actual) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { getsockname(fd, $0, &len) }
        }
        self.listenFD = fd
        self.port = UInt16(bigEndian: actual.sin_port)
        let worker = Thread { [weak self] in self?.serve() }
        self.thread = worker
        worker.start()
    }

    func stop() {
        Darwin.shutdown(listenFD, SHUT_RDWR)
        Darwin.close(listenFD)
    }

    private func serve() {
        while true {
            let client = Darwin.accept(listenFD, nil, nil)
            if client < 0 { break }
            var buf = [UInt8](repeating: 0, count: 4096)
            let count = Darwin.read(client, &buf, buf.count)
            if count > 0, let req = String(bytes: buf[..<count], encoding: .utf8),
                let firstLine = req.split(separator: "\r\n").first
            {
                let parts = firstLine.split(separator: " ")
                let path = parts.count >= 2 ? String(parts[1]) : ""
                if let body = routes[path] {
                    let header = "HTTP/1.1 200 OK\r\nContent-Length: \(body.count)\r\nConnection: close\r\n\r\n"
                    var response = Data(header.utf8)
                    response.append(body)
                    response.withUnsafeBytes { raw in
                        guard let base = raw.baseAddress else { return }
                        var sent = 0
                        while sent < response.count {
                            let n = Darwin.write(client, base.advanced(by: sent), response.count - sent)
                            if n <= 0 { break }
                            sent += n
                        }
                    }
                } else {
                    let notFound = Data("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n".utf8)
                    _ = notFound.withUnsafeBytes { Darwin.write(client, $0.baseAddress, notFound.count) }
                }
            }
            Darwin.close(client)
        }
    }
}
