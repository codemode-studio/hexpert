import CryptoKit
import Foundation

public struct DecisionModelSpec: Sendable, Equatable {
    public let name: String
    public let llamaServerURL: URL
    public let llamaServerSHA256: String
    public let llamaServerBytes: Int64
    public let modelURL: URL
    public let modelSHA256: String
    public let modelBytes: Int64
    public let modelFilename: String

    public var totalBytes: Int64 { llamaServerBytes + modelBytes }

    public init(
        name: String,
        llamaServerURL: URL,
        llamaServerSHA256: String,
        llamaServerBytes: Int64,
        modelURL: URL,
        modelSHA256: String,
        modelBytes: Int64,
        modelFilename: String
    ) {
        self.name = name
        self.llamaServerURL = llamaServerURL
        self.llamaServerSHA256 = llamaServerSHA256
        self.llamaServerBytes = llamaServerBytes
        self.modelURL = modelURL
        self.modelSHA256 = modelSHA256
        self.modelBytes = modelBytes
        self.modelFilename = modelFilename
    }

    public static let d1_2B = DecisionModelSpec(
        name: "d1-2B",
        llamaServerURL: URL(string: "https://github.com/ggml-org/llama.cpp/releases/download/b13373/llama-b13373-bin-macos-arm64.tar.gz")!,
        llamaServerSHA256: "0791281e1631eda5a27f6ee864ed05a8ae0054629e354d25465a200816d9e410",
        llamaServerBytes: 17_660_052,
        modelURL: URL(string: "https://huggingface.co/LiquidAI/d1-2B-GGUF/resolve/4a181094d1b6addfaa3a0956f78e7ab2aa406a0c/d1-2B-Q4_K_M.gguf")!,
        modelSHA256: "adca5789ad30ae6027e8e936749bb9f19673097492ab26fa1c5b69643ca50b4b",
        modelBytes: 1_099_629_888,
        modelFilename: "d1-2B-Q4_K_M.gguf"
    )
}

/// Manages downloading, verifying, extracting and removing the local `llama-server` and `d1-2B` GGUF
/// used by `hexpert-decide` for Tier 1 semantic routing.
public struct DecisionModelStore: Sendable {
    public enum Progress: Sendable, Equatable {
        case downloading(stage: String, fraction: Double)
        case verifying(stage: String)
    }

    public struct Installed: Sendable, Equatable {
        public let llamaServer: URL
        public let model: URL
    }

    public let root: URL
    public let spec: DecisionModelSpec
    private let allowLoopbackHTTP: Bool

    public init(root: URL, spec: DecisionModelSpec = .d1_2B, allowLoopbackHTTP: Bool = false) {
        self.root = root
        self.spec = spec
        self.allowLoopbackHTTP = allowLoopbackHTTP
    }

    public var llamaDirectory: URL { root.appending(path: "llama") }
    public var llamaServerURL: URL { llamaDirectory.appending(path: "llama-server") }
    public var modelsDirectory: URL { root.appending(path: "models") }
    public var modelURL: URL { modelsDirectory.appending(path: spec.modelFilename) }

    public var installed: Installed? {
        let files = FileManager.default
        guard files.isExecutableFile(atPath: llamaServerURL.path),
            let size = try? modelURL.resourceValues(forKeys: [.fileSizeKey]).fileSize,
            size > 0
        else { return nil }
        return Installed(llamaServer: llamaServerURL, model: modelURL)
    }

    public func install(progress: @escaping @Sendable (Progress) -> Void = { _ in }) async throws -> Installed {
        let files = FileManager.default
        try files.createDirectory(at: root, withIntermediateDirectories: true)

        if !files.isExecutableFile(atPath: llamaServerURL.path) {
            let archive = try await downloadFile(
                from: spec.llamaServerURL,
                limit: max(spec.llamaServerBytes * 2, 128 * 1024 * 1024),
                stage: "llama-server",
                weightStart: 0.0,
                weightSpan: 0.06,
                progress: progress
            )
            defer { try? files.removeItem(at: archive) }
            progress(.verifying(stage: "llama-server"))
            try verifySHA256(of: archive, expected: spec.llamaServerSHA256, label: "llama-server")
            try extractLlamaArchive(archive)
        }

        let modelSize = (try? modelURL.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 0
        if modelSize == 0 {
            let downloaded = try await downloadFile(
                from: spec.modelURL,
                limit: max(spec.modelBytes + 128 * 1024 * 1024, 2 * 1024 * 1024 * 1024),
                stage: spec.name,
                weightStart: 0.06,
                weightSpan: 0.94,
                progress: progress
            )
            defer { try? files.removeItem(at: downloaded) }
            progress(.verifying(stage: spec.name))
            try verifySHA256(of: downloaded, expected: spec.modelSHA256, label: spec.name)
            try files.createDirectory(at: modelsDirectory, withIntermediateDirectories: true)
            let staging = modelsDirectory.appending(path: ".\(spec.modelFilename).\(UUID().uuidString)")
            try files.moveItem(at: downloaded, to: staging)
            if files.fileExists(atPath: modelURL.path) { try files.removeItem(at: modelURL) }
            try files.moveItem(at: staging, to: modelURL)
        }

        guard let installed else {
            throw HexEngineError(message: "The local decision model did not finish installing.")
        }
        return installed
    }

    public func remove() throws {
        let files = FileManager.default
        for item in [llamaDirectory, modelsDirectory] where files.fileExists(atPath: item.path) {
            try files.removeItem(at: item)
        }
    }

    private func extractLlamaArchive(_ archive: URL) throws {
        let files = FileManager.default
        let staging = root.appending(path: ".llama-\(UUID().uuidString)")
        try files.createDirectory(at: staging, withIntermediateDirectories: true)
        defer { try? files.removeItem(at: staging) }

        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
        process.arguments = ["-xzf", archive.path, "-C", staging.path, "--strip-components=1"]
        process.standardInput = FileHandle.nullDevice
        process.standardOutput = FileHandle.nullDevice
        process.standardError = FileHandle.nullDevice
        try process.run()
        process.waitUntilExit()
        try Task.checkCancellation()
        guard process.terminationStatus == 0 else {
            throw HexEngineError(message: "Couldn’t unpack llama-server.")
        }

        let extractedServer = staging.appending(path: "llama-server")
        guard files.fileExists(atPath: extractedServer.path) else {
            throw HexEngineError(message: "The llama-server archive didn’t contain a usable llama-server executable.")
        }
        try files.setAttributes([.posixPermissions: 0o755], ofItemAtPath: extractedServer.path)
        if files.fileExists(atPath: llamaDirectory.path) {
            try files.removeItem(at: llamaDirectory)
        }
        try files.moveItem(at: staging, to: llamaDirectory)
    }

    private func verifySHA256(of file: URL, expected: String, label: String) throws {
        let wanted = expected.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        guard !wanted.isEmpty else { return }
        let handle = try FileHandle(forReadingFrom: file)
        defer { try? handle.close() }
        var hasher = SHA256()
        while let chunk = try handle.read(upToCount: 1024 * 1024), !chunk.isEmpty {
            try Task.checkCancellation()
            hasher.update(data: chunk)
        }
        let actual = hasher.finalize().map { String(format: "%02x", $0) }.joined()
        guard actual == wanted else {
            throw HexEngineError(message: "\(label) didn’t match its expected checksum.")
        }
    }

    private func downloadFile(
        from url: URL,
        limit: Int64,
        stage: String,
        weightStart: Double,
        weightSpan: Double,
        progress: @escaping @Sendable (Progress) -> Void
    ) async throws -> URL {
        let allowHTTP = allowLoopbackHTTP
        let delegate = StreamingDownloadDelegate(limit: limit, allowLoopbackHTTP: allowHTTP) { fraction in
            let overall = min(1, max(0, weightStart + fraction * weightSpan))
            progress(.downloading(stage: stage, fraction: overall))
        }
        let session = URLSession(configuration: .ephemeral, delegate: delegate, delegateQueue: nil)
        defer { session.finishTasksAndInvalidate() }
        var request = URLRequest(url: url, timeoutInterval: 600)
        request.cachePolicy = .reloadIgnoringLocalCacheData
        try Task.checkCancellation()
        let task = session.downloadTask(with: request)
        return try await withTaskCancellationHandler {
            try await delegate.start(task: task, destinationRoot: root, label: stage)
        } onCancel: {
            delegate.cancel(task)
        }
    }
}

private final class StreamingDownloadDelegate: NSObject, URLSessionDownloadDelegate, @unchecked Sendable {
    private let limit: Int64
    private let allowLoopbackHTTP: Bool
    private let onProgress: @Sendable (Double) -> Void
    private let lock = NSLock()
    private var continuation: CheckedContinuation<URL, any Error>?
    private var destinationRoot: URL?
    private var label = ""
    private var savedURL: URL?
    private var lastFraction: Double = -1
    private var cancelled = false

    init(limit: Int64, allowLoopbackHTTP: Bool, onProgress: @escaping @Sendable (Double) -> Void) {
        self.limit = limit
        self.allowLoopbackHTTP = allowLoopbackHTTP
        self.onProgress = onProgress
    }

    func start(task: URLSessionDownloadTask, destinationRoot: URL, label: String) async throws -> URL {
        try await withCheckedThrowingContinuation { continuation in
            let alreadyCancelled = lock.withLock { () -> Bool in
                if cancelled { return true }
                self.continuation = continuation
                self.destinationRoot = destinationRoot
                self.label = label
                return false
            }
            if alreadyCancelled {
                continuation.resume(throwing: CancellationError())
            } else {
                task.resume()
            }
        }
    }

    func cancel(_ task: URLSessionDownloadTask) {
        let cont = lock.withLock { () -> CheckedContinuation<URL, any Error>? in
            cancelled = true
            let current = continuation
            continuation = nil
            return current
        }
        task.cancel()
        cont?.resume(throwing: CancellationError())
    }

    private func isAllowed(_ url: URL?) -> Bool {
        guard let url else { return false }
        if url.scheme == "https" { return true }
        return allowLoopbackHTTP && url.scheme == "http" && (url.host() == "127.0.0.1" || url.host() == "localhost")
    }

    func urlSession(
        _ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
        newRequest request: URLRequest, completionHandler: @escaping @Sendable (URLRequest?) -> Void
    ) {
        completionHandler(isAllowed(request.url) ? request : nil)
    }

    func urlSession(
        _ session: URLSession, downloadTask: URLSessionDownloadTask, didWriteData bytesWritten: Int64,
        totalBytesWritten: Int64, totalBytesExpectedToWrite: Int64
    ) {
        if totalBytesWritten > limit || totalBytesExpectedToWrite > limit {
            downloadTask.cancel()
            return
        }
        guard totalBytesExpectedToWrite > 0 else { return }
        let fraction = min(1, max(0, Double(totalBytesWritten) / Double(totalBytesExpectedToWrite)))
        let shouldReport = lock.withLock { () -> Bool in
            guard fraction - lastFraction >= 0.005 || fraction >= 1 else { return false }
            lastFraction = fraction
            return true
        }
        if shouldReport { onProgress(fraction) }
    }

    func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didFinishDownloadingTo location: URL) {
        let root = lock.withLock { destinationRoot }
        guard let root else { return }
        let temp = root.appending(path: ".download-\(UUID().uuidString)")
        do {
            try FileManager.default.moveItem(at: location, to: temp)
            lock.withLock { savedURL = temp }
        } catch {
            finish(.failure(error))
        }
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: (any Error)?) {
        let (file, name) = lock.withLock { (savedURL, label) }
        if let error {
            if let file { try? FileManager.default.removeItem(at: file) }
            finish(.failure(error))
            return
        }
        guard let response = task.response as? HTTPURLResponse, (200..<300).contains(response.statusCode),
            isAllowed(response.url), let file
        else {
            if let file { try? FileManager.default.removeItem(at: file) }
            finish(.failure(HexEngineError(message: "Couldn’t download \(name).")))
            return
        }
        finish(.success(file))
    }

    private func finish(_ result: Result<URL, any Error>) {
        let cont = lock.withLock { () -> CheckedContinuation<URL, any Error>? in
            let current = continuation
            continuation = nil
            return current
        }
        cont?.resume(with: result)
    }
}
