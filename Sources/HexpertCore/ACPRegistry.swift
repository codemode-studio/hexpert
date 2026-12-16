import Foundation

package struct RegistryAgent: Identifiable, Sendable {
    package let id: String
    package let name: String
    package let version: String
    package let summary: String
    package let website: URL?
    private let distribution: Distribution

    private enum Distribution: Sendable {
        case package(runner: String, package: String, arguments: [String])
        case installed(String)
        case binary(RegistryBinary)
    }

    private let arguments: [String]
    private let environment: [String]

    private static let presets = [
        "claude-acp": "claude", "codex-acp": "codex", "grok-build": "grok", "antigravity-acp": "antigravity",
        "github-copilot-cli": "copilot", "gemini": "gemini",
    ]

    package var providerID: String { Self.presets[id] ?? "acp-\(id)" }

    package var source: String {
        switch distribution {
        case .package(let runner, let package, _): "\(runner == "npx" ? "npm" : "PyPI") · \(package)"
        case .installed(let executable): "Requires \(executable) on this Mac"
        case .binary(let binary): "macOS · \(binary.source)"
        }
    }

    package var usesInstalledCopy: Bool {
        if case .installed = distribution { true } else { false }
    }

    private static let base = "https://cdn.agentclientprotocol.com/registry/v1/latest/"

    @concurrent package func iconData() async throws -> Data {
        guard let url = URL(string: Self.base + id + ".svg") else { throw URLError(.badURL) }
        return try await RegistryDownload.data(from: url, limit: 128 * 1024)
    }

    @concurrent package static func fetch() async throws -> [Self] {
        guard let url = URL(string: base + "registry.json") else { throw URLError(.badURL) }
        let data = try await RegistryDownload.data(from: url, limit: 2_000_000)
        return try decode(data)
    }

    static func decode(_ data: Data) throws -> [Self] {
        let catalog = try JSONValue.decode(data)
        var seen = Set<String>()
        let agents = (catalog["agents"]?.arrayValue ?? []).compactMap { entry -> Self? in
            guard let agent = Self(entry), seen.insert(agent.providerID).inserted else { return nil }
            return agent
        }
        guard !agents.isEmpty else { throw ToolError("The ACP Registry returned no compatible agents.") }
        return agents.sorted { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
    }

    package static func search(_ query: String, in catalog: [Self]) -> [Self] {
        let term = query.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !term.isEmpty else { return catalog.filter { presets[$0.id] == nil } }
        var direct = [Self]()
        var other = [Self]()
        for agent in catalog {
            if agent.name.localizedStandardContains(term) || agent.id.localizedStandardContains(term) {
                direct.append(agent)
            } else if agent.summary.localizedStandardContains(term) {
                other.append(agent)
            }
        }
        return direct + other
    }

    private init?(_ item: JSONValue) {
        guard let id = item["id"]?.stringValue, id.wholeMatch(of: /[a-z0-9][a-z0-9-]{0,63}/) != nil,
            id != "opencode-v2",
            let name = item["name"]?.stringValue, !name.isEmpty, name.count <= 100,
            let version = item["version"]?.stringValue, version.wholeMatch(of: /[0-9][a-zA-Z0-9.+_-]{0,79}/) != nil,
            let formats = item["distribution"]
        else { return nil }
        self.id = id
        self.name = name
        self.version = version
        summary = String((item["description"]?.stringValue ?? "").prefix(300))
        website = (item["website"] ?? item["repository"])?.stringValue.flatMap { URL(string: $0) }.flatMap {
            $0.scheme == "https" && $0.host() != nil && $0.user == nil && $0.password == nil ? $0 : nil
        }

        let target: JSONValue
        if let node = formats["npx"], let package = node["package"]?.stringValue,
            package.hasSuffix("@\(version)"), package.wholeMatch(of: #/(?:@[a-zA-Z0-9_-]+/)?[a-zA-Z0-9][a-zA-Z0-9._-]*@[0-9][a-zA-Z0-9.+_-]*/#) != nil {
            distribution = .package(runner: "npx", package: package, arguments: ["-y", package])
            target = node
        } else if let python = formats["uvx"], let package = python["package"]?.stringValue,
            let match = package.wholeMatch(of: /([a-zA-Z0-9][a-zA-Z0-9._-]*)(?:==|@)([0-9][a-zA-Z0-9.+_-]*)/), match.2 == version {
            distribution = .package(runner: "uvx", package: package, arguments: ["\(match.1)@\(version)"])
            target = python
        } else if let mac = formats["binary"]?["darwin-aarch64"] {
            if let archive = RegistryBinary(mac) {
                distribution = .binary(archive)
            } else {
                let installed = [
                    "cursor": "cursor-agent", "cortex-code": "cortex", "devin": "devin", "corust-agent": "corust-agent-acp",
                    "junie": "junie", "stakpak": "stakpak", "vtcode": "vtcode",
                ]
                guard mac["sha256"] == nil, let tool = installed[id], mac["cmd"]?.stringValue?.hasSuffix("/" + tool) == true else { return nil }
                distribution = .installed(tool)
            }
            target = mac
        } else {
            return nil
        }
        guard target["args"] == nil || target["args"]?.arrayValue != nil else { return nil }
        let args = target["args"]?.arrayValue ?? []
        arguments = args.compactMap(\.stringValue)
        guard arguments.count == args.count, arguments.allSatisfy({ !$0.contains("\0") }) else { return nil }
        let accepted = [
            "AUGMENT_DISABLE_AUTO_UPDATE": "1", "DROID_DISABLE_AUTO_UPDATE": "true", "FACTORY_DROID_AUTO_UPDATE_ENABLED": "false",
            "FAST_AGENT_MODEL": "codexplan", "MUSE_EXPERIMENTAL_ACP": "on", "VT_ACP_ENABLED": "1", "VT_ACP_ZED_ENABLED": "1",
        ]
        environment = accepted.compactMap { key, value in target["env"]?[key]?.stringValue == value ? "\(key)=\(value)" : nil }.sorted()
    }

    @concurrent package func prepare(in directory: URL, path: String) async throws -> AgentSpec {
        try Task.checkCancellation()
        let command: String
        var args = arguments
        switch distribution {
        case .package(let runner, _, let prefix):
            command = runner
            args = prefix + args
        case .installed(let tool):
            command = tool
        case .binary(let binary):
            command = try await binary.install(in: directory.appending(path: id)).path
        }
        if !command.hasPrefix("/") {
            let available = path.split(separator: ":").contains {
                $0.hasPrefix("/") && FileManager.default.isExecutableFile(atPath: "\($0)/\(command)")
            }
            guard available else { throw ToolError("Install \(command) to connect \(name), then try again.") }
        }
        try Task.checkCancellation()
        if !environment.isEmpty { args = environment + [command] + args }
        return AgentSpec(id: providerID, name: name, command: environment.isEmpty ? command : "/usr/bin/env", args: args, enabled: false)
    }
}
