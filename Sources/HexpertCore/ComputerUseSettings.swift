import Foundation

public struct ComputerUseSettings: Codable, Equatable, Sendable {
    public var enabled = false
    public var allowedApps: [String] = []
    public var allowInteraction = true
    public var showCursor = true

    public init() {}

    public init(from decoder: any Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        enabled = try values.decodeIfPresent(Bool.self, forKey: .enabled) ?? enabled
        allowInteraction = try values.decodeIfPresent(Bool.self, forKey: .allowInteraction) ?? allowInteraction
        showCursor = try values.decodeIfPresent(Bool.self, forKey: .showCursor) ?? showCursor
        let saved = try values.decodeIfPresent([String].self, forKey: .allowedApps) ?? []
        for app in saved where Self.canAdd(app) && !allowedApps.contains(app) { allowedApps.append(app) }
    }

    public static func canAdd(_ id: String) -> Bool {
        guard id.utf8.count <= 255, id.wholeMatch(of: /[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)+/) != nil else { return false }
        let protected = [
            "dev.donnes.hexpert", "com.apple.systempreferences", "com.apple.securityagent",
            "com.apple.passwords", "com.apple.keychainaccess", "com.apple.terminal", "com.apple.scripteditor2",
            "com.apple.ichat", "com.trycua.driver",
        ]
        return !protected.contains(id.lowercased()) && !MacIntegration.allCases.contains {
            $0.bundleIdentifier.caseInsensitiveCompare(id) == .orderedSame
        }
    }

    mutating func update(_ value: JSONValue) throws {
        guard case .object(let changes) = value else { throw ToolError("Pass computerUse as an object.") }
        for (key, value) in changes {
            switch (key, value) {
            case ("enabled", .bool(let enabled)): self.enabled = enabled
            case ("allowInteraction", .bool(let allow)): allowInteraction = allow
            case ("showCursor", .bool(let show)): showCursor = show
            case ("allowedApps", .array(let apps)):
                var ids: [String] = []
                for app in apps {
                    guard let id = app.stringValue, Self.canAdd(id) else {
                        throw ToolError("Use exact app bundle IDs. Protected apps and Mac Integrations are unavailable.")
                    }
                    if !ids.contains(id) { ids.append(id) }
                }
                allowedApps = ids
            default: throw ToolError("Invalid Computer Use setting “\(key)”.")
            }
        }
    }
}
