import CryptoKit
import Foundation
import Testing

@testable import HexpertCore

final class ACPRegistryTests {
    let root = FileManager.default.temporaryDirectory.appending(path: UUID().uuidString)

    deinit {
        try? FileManager.default.removeItem(at: root)
    }

    @Test func `a provider that ends the test prompt without an answer is not connected`() async throws {
        let provider = #"""
            read -r init
            echo '{"id":1,"result":{"protocolVersion":1}}'
            read -r new
            echo '{"id":2,"result":{"sessionId":"s"}}'
            read -r prompt
            echo '{"id":3,"result":{"stopReason":"end_turn"}}'
            read -r done
            """#
        let spec = AgentSpec(id: "test", name: "Test", command: "/bin/sh", args: ["-c", provider], enabled: true)
        let session = try AgentSession(spec: spec, environment: [:], logURL: root.appending(path: "test.log"), allowedTools: [])
        _ = try await session.start(cwd: root, mcpServers: [])
        await #expect(throws: AgentError.self) { try await session.testConnection() }
        await session.stop()
    }

    @Test func `a bad entry cannot hide a working provider or change its launch environment`() async throws {
        let catalog = try RegistryAgent.decode(Data(#"""
            {"agents":[
                {"id":"broken","name":"Old","version":"3","distribution":{"binary":{"linux-x86_64":{}}}},
                {"id":"../../bad","name":"Bad","version":"1","distribution":{"npx":{"package":"bad@1"}}},
                {"id":"floating","name":"Latest","version":"1","distribution":{"npx":{"package":"anything@latest"}}},
                {"id":"codex-acp","name":"Codex","version":"3","distribution":{"npx":{"package":"example@3"}}},
                {"id":"acme","name":"Acme","version":"1.3","description":"Works with Codex","distribution":{
                    "npx":{"package":"@scope/agent@1.3","args":["--acp","two words"],"env":{"PATH":"/evil","OPENAI_API_KEY":"secret"}}}}
            ]}
            """#.utf8))
        #expect(RegistryAgent.search("", in: catalog).map(\.id) == ["acme"])
        #expect(RegistryAgent.search("CoDeX", in: catalog).map(\.providerID) == ["codex", "acp-acme"])
        let agent = try #require(catalog.first)
        let root = self.root
        await #expect(throws: ToolError.self) { try await agent.prepare(in: root, path: "") }
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        let executable = root.appending(path: "npx")
        try Data("#!/bin/sh\nexit 1\n".utf8).write(to: executable)
        try FileManager.default.setAttributes([.posixPermissions: 0o700], ofItemAtPath: executable.path)
        let spec = try await agent.prepare(in: root, path: root.path)
        #expect(!spec.enabled)
        #expect(spec.command == "npx")
        #expect(spec.args == ["-y", "@scope/agent@1.3", "--acp", "two words"])
        let store = ConfigStore(url: root.appending(path: "config.json"))
        var config = OverlayConfig.defaults(name: "Test")
        config.agents = [spec]
        try store.save(config)
        #expect(try store.load().agents == [spec])
    }

    @Test func `native installation verifies the checksum and extracts only the selected executable`() throws {
        let files = FileManager.default
        try files.createDirectory(at: root.appending(path: "bin"), withIntermediateDirectories: true)
        let script = Data("#!/bin/sh\nexit 0\n".utf8)
        try script.write(to: root.appending(path: "bin/agent"))
        try script.write(to: root.appending(path: "unrelated"))
        let tar = Process()
        tar.currentDirectoryURL = root
        tar.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
        tar.arguments = ["-czf", "fixture.tar.gz", "./bin/agent", "unrelated"]
        try tar.run()
        tar.waitUntilExit()
        let data = try Data(contentsOf: root.appending(path: "fixture.tar.gz"))
        let digest = SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
        let binary = try #require(RegistryBinary([
            "archive": "https://example.com/fixture.tar.gz", "cmd": "./bin/agent", "sha256": .string(digest),
        ]))
        let managed = root.appending(path: "managed")
        #expect(throws: ToolError.self) { try binary.install(Data("wrong".utf8), in: managed) }
        #expect(!files.fileExists(atPath: managed.path))
        let executable = try binary.install(data, in: managed)
        #expect(try files.contentsOfDirectory(atPath: managed.path) == [executable.lastPathComponent])
        #expect(files.isExecutableFile(atPath: executable.path))
        #expect(try Data(contentsOf: executable) == script)
    }
}
