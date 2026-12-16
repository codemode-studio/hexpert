import CryptoKit
import Foundation

final class RegistryDownload: NSObject, URLSessionDownloadDelegate {
    private static let session = URLSession(configuration: .ephemeral)
    private let limit: Int64

    init(limit: Int64) {
        self.limit = limit
    }

    static func data(from url: URL, limit: Int64) async throws -> Data {
        let request = URLRequest(url: url, timeoutInterval: limit > 2_000_000 ? 90 : 15)
        let (file, response) = try await session.download(for: request, delegate: RegistryDownload(limit: limit))
        defer { try? FileManager.default.removeItem(at: file) }
        guard (response as? HTTPURLResponse)?.statusCode == 200, response.url?.scheme == "https",
            let bytes = try file.resourceValues(forKeys: [.fileSizeKey]).fileSize, bytes > 0, bytes <= limit
        else { throw ToolError("Couldn’t download \(url.lastPathComponent).") }
        return try Data(contentsOf: file, options: .mappedIfSafe)
    }

    func urlSession(
        _ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse, newRequest request: URLRequest,
        completionHandler: @escaping @Sendable (URLRequest?) -> Void
    ) {
        completionHandler(request.url?.scheme == "https" ? request : nil)
    }

    func urlSession(
        _ session: URLSession, downloadTask: URLSessionDownloadTask, didWriteData bytesWritten: Int64,
        totalBytesWritten: Int64, totalBytesExpectedToWrite: Int64
    ) {
        if totalBytesWritten > limit || totalBytesExpectedToWrite > limit { downloadTask.cancel() }
    }

    func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didFinishDownloadingTo location: URL) {}
}

struct RegistryBinary: Sendable {
    private let url: URL
    private let member: String
    private let digest: String

    var source: String {
        let host = url.host() ?? url.absoluteString
        if host == "github.com" {
            return ([host] + url.pathComponents.dropFirst().prefix(2)).joined(separator: "/")
        }
        return host
    }

    init?(_ target: JSONValue) {
        guard let archive = target["archive"]?.stringValue, let url = URL(string: archive),
            url.scheme == "https", url.host() != nil, url.user == nil, url.password == nil,
            let digest = target["sha256"]?.stringValue, digest.wholeMatch(of: /[a-fA-F0-9]{64}/) != nil,
            let command = target["cmd"]?.stringValue, command.hasPrefix("./")
        else { return nil }
        member = String(command.dropFirst(2))
        guard member.components(separatedBy: "/").allSatisfy({ $0.wholeMatch(of: /[a-zA-Z0-9_][a-zA-Z0-9._+-]*/) != nil }) else { return nil }
        self.url = url
        self.digest = digest.lowercased()
    }

    func install(in directory: URL) async throws -> URL {
        let executable = directory.appending(path: digest)
        if FileManager.default.isExecutableFile(atPath: executable.path) { return executable }
        let data = try await RegistryDownload.data(from: url, limit: 512 * 1024 * 1024)
        return try install(data, in: directory)
    }

    func install(_ data: Data, in directory: URL) throws -> URL {
        let actual = SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
        guard actual == digest else { throw ToolError("The download didn’t match the ACP Registry checksum.") }
        try Task.checkCancellation()
        let files = FileManager.default
        let staging = directory.appending(path: UUID().uuidString)
        try files.createDirectory(at: staging, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        defer { try? files.removeItem(at: staging) }
        let binary = staging.appending(path: "agent")
        if ["zip", "gz", "bz2", "xz", "tgz"].contains(url.pathExtension) {
            let archive = staging.appending(path: "archive")
            try data.write(to: archive)
            try extract(from: archive, to: binary)
        } else {
            try data.write(to: binary)
        }
        try Task.checkCancellation()
        try files.setAttributes([.posixPermissions: 0o700], ofItemAtPath: binary.path)
        let executable = directory.appending(path: digest)
        try files.moveItem(at: binary, to: executable)
        return executable
    }

    private func extract(from archive: URL, to file: URL) throws {
        let error = ToolError("The archive didn’t contain a usable \(member) executable.")
        let process = Process()
        let pipe = Pipe()
        // Stream just the requested member. No archive paths or links are created on disk.
        process.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
        process.arguments = ["-xOf", archive.path, "--", member]
        process.standardOutput = pipe
        process.standardError = FileHandle.nullDevice
        process.standardInput = FileHandle.nullDevice
        guard FileManager.default.createFile(atPath: file.path, contents: nil) else { throw error }
        let output = try FileHandle(forWritingTo: file)
        defer { try? output.close() }
        try process.run()
        defer { if process.isRunning { process.terminate() } }
        var count = 0
        while let chunk = try pipe.fileHandleForReading.read(upToCount: 256 * 1024), !chunk.isEmpty {
            try Task.checkCancellation()
            count += chunk.count
            guard count <= 1024 * 1024 * 1024 else { throw error }
            try output.write(contentsOf: chunk)
        }
        process.waitUntilExit()
        guard process.terminationStatus == 0, count > 0 else { throw error }
    }
}
