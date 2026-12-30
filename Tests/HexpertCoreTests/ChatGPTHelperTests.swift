import Foundation
import Testing
@testable import HexpertCore

struct ChatGPTHelperTests {
    private func helper(_ script: String) throws -> (helper: ChatGPTHelper, folder: URL) {
        let folder = FileManager.default.temporaryDirectory.appending(path: "hexpert-chatgpt-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        let file = folder.appending(path: "helper")
        try Data("#!/bin/sh\n\(script)\n".utf8).write(to: file)
        try FileManager.default.setAttributes([.posixPermissions: 0o700], ofItemAtPath: file.path)
        return (ChatGPTHelper(executable: file), folder)
    }

    @Test func `reports each step of a sign-in`() async throws {
        let (helper, folder) = try helper("""
            [ "$1" = sign-in ] || exit 2
            echo '{"event":"open","url":"https://auth.openai.com/authorize?state=1"}'
            echo '{"event":"open","url":"file:///etc/passwd"}'
            echo '{"event":"progress","percent":40}'
            echo '{"event":"authorized","email":"ana@example.com"}'
            echo '{"event":"status","signedIn":true,"email":"ana@example.com"}'
            """)
        defer { try? FileManager.default.removeItem(at: folder) }
        var events: [ChatGPTHelper.Event] = []
        try await helper.run(.signIn) { events.append($0) }
        let page = try #require(URL(string: "https://auth.openai.com/authorize?state=1"))
        #expect(events == [.open(page), .progress(percent: 40), .authorized, .status(signedIn: true, email: "ana@example.com")])
    }

    @Test func `passes on why it failed and stops when cancelled`() async throws {
        let (failing, folder) = try helper(#"echo '{"event":"failed","message":"You didn’t allow it."}'; exit 1"#)
        defer { try? FileManager.default.removeItem(at: folder) }
        await #expect { try await failing.run(.signIn) { _ in } } throws: { $0.localizedDescription == "You didn’t allow it." }

        let (waiting, other) = try helper(#"echo '{"event":"authorized"}'; exec cat"#)
        defer { try? FileManager.default.removeItem(at: other) }
        let (started, start) = AsyncStream<Void>.makeStream()
        let task = Task { try await waiting.run(.signIn) { _ in start.yield() } }
        for await _ in started { break }
        task.cancel()
        await #expect(throws: CancellationError.self) { try await task.value }
    }
}
