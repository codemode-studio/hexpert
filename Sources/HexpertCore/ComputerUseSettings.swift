import Foundation

public struct ComputerUseSettings: Codable, Equatable, Sendable {
    public enum Autonomy: String, Codable, Equatable, Sendable, CaseIterable {
        case supervised
        case autonomous
    }

    public var enabled = false
    public var autonomy: Autonomy = .supervised
    package var isAutonomous: Bool { hasAccess && autonomy == .autonomous }
    public var allowedApps: [String] = []
    public var allowInteraction = true
    public var showCursor = true
    public var model: String? = nil
    public var effort: String? = nil
    public var fastMode = true

    public init() {}

    public init(from decoder: any Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        enabled = try values.decodeIfPresent(Bool.self, forKey: .enabled) ?? enabled
        autonomy = (try? values.decodeIfPresent(Autonomy.self, forKey: .autonomy)) ?? autonomy
        allowInteraction = try values.decodeIfPresent(Bool.self, forKey: .allowInteraction) ?? allowInteraction
        showCursor = try values.decodeIfPresent(Bool.self, forKey: .showCursor) ?? showCursor
        model = try values.decodeIfPresent(String.self, forKey: .model)
        effort = try values.decodeIfPresent(String.self, forKey: .effort)
        fastMode = try values.decodeIfPresent(Bool.self, forKey: .fastMode) ?? fastMode
        let saved = try values.decodeIfPresent([String].self, forKey: .allowedApps) ?? []
        for app in saved where Self.canAdd(app) && !allowedApps.contains(app) { allowedApps.append(app) }
    }

    /// Whether Computer Use may access `bundleID` under the current mode while keeping protected security apps blocked.
    public func allows(_ bundleID: String) -> Bool {
        guard enabled, Self.canAdd(bundleID) else { return false }
        return autonomy == .autonomous || allowedApps.contains(bundleID)
    }

    public var hasAccess: Bool {
        enabled && (autonomy == .autonomous || allowedApps.contains(where: Self.canAdd))
    }

    public static func canAdd(_ id: String) -> Bool {
        guard id.utf8.count <= 255, id.wholeMatch(of: /[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)+/) != nil else { return false }
        let protected = [
            "dev.donnes.hexpert", "com.apple.securityagent", "com.apple.passwords", "com.apple.keychainaccess",
            "com.apple.scripteditor2", "com.trycua.driver",
        ]
        let passwordManagers = ["proton.pass", "1password", "onepassword", "bitwarden", "keepass", "dashlane", "enpass", "lastpass"]
        let id = id.lowercased()
        return !protected.contains(id) && !passwordManagers.contains(where: id.contains)
    }

    /// Whether an annotation may show an app. One run straight from a build has no bundle ID, so its name is checked instead.
    package static func canRecord(_ bundleID: String?, name: String) -> Bool {
        if let bundleID, canAdd(bundleID) { return true }
        let known = "\(bundleID ?? "") \(name)".lowercased()
        let blocked = [
            "hexpert", "securityagent", "password", "keychain", "scripteditor", "script editor", "trycua", "cua-driver", "pinentry",
            "proton pass", "proton.pass", "1password", "onepassword", "bitwarden", "keepass", "dashlane", "enpass", "lastpass",
        ]
        return !name.isEmpty && !blocked.contains(where: known.contains)
    }

    mutating func update(_ value: JSONValue) throws {
        guard case .object(let changes) = value else { throw ToolError("Pass computerUse as an object.") }
        for (key, value) in changes {
            switch (key, value) {
            case ("enabled", .bool(let enabled)): self.enabled = enabled
            case ("autonomy", .string(let raw)):
                guard let parsed = Autonomy(rawValue: raw) else {
                    throw ToolError("autonomy takes supervised or autonomous.")
                }
                autonomy = parsed
            case ("allowInteraction", .bool(let allow)): allowInteraction = allow
            case ("showCursor", .bool(let show)): showCursor = show
            case ("model", .string(let raw)):
                let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
                model = trimmed.isEmpty ? nil : trimmed
            case ("model", .null): model = nil
            case ("effort", .string(let raw)):
                let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
                effort = trimmed.isEmpty ? nil : trimmed
            case ("effort", .null): effort = nil
            case ("fastMode", .bool(let fast)): fastMode = fast
            case ("allowedApps", .array(let apps)):
                var ids: [String] = []
                for app in apps {
                    guard let id = app.stringValue, Self.canAdd(id) else {
                        throw ToolError("Use exact app bundle IDs. Passwords, Keychain Access and other protected apps are unavailable.")
                    }
                    if !ids.contains(id) { ids.append(id) }
                }
                allowedApps = ids
            default: throw ToolError("Invalid Computer Use setting “\(key)”.")
            }
        }
    }
}
