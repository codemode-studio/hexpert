import Foundation

public struct DesktopPlan: Equatable, Sendable {
    private static let roles = [
        "com.apple.TextEdit": "editor", "com.apple.calculator": "calculator",
        "com.apple.Preview": "viewer", "com.apple.Safari": "zoom",
    ]

    static let stepLimit = 11

    static func capabilities(in apps: [DecisionApp]) -> JSONValue {
        .array(apps.compactMap { app in
            guard let role = roles[app.id] else { return nil }
            return ["id": .string(app.id), "role": .string(role)]
        })
    }

    package let app: String
    let destination: String?
    let steps: [JSONValue]
    let summary: String

    init?(_ value: JSONValue) {
        guard let app = value["appId"]?.stringValue, let role = Self.roles[app],
            let intent = value["intent"]?.stringValue, let argument = value["argument"]?.stringValue,
            value["destination"] == nil || intent == "transfer"
        else { return nil }

        self.app = app
        destination = value["destination"]?.stringValue
        switch intent {
        case "document":
            guard role == "editor", !argument.isEmpty, argument.utf8.count <= 900,
                argument.trimmingCharacters(in: .whitespacesAndNewlines) == argument,
                !argument.unicodeScalars.contains(where: CharacterSet.controlCharacters.contains)
            else { return nil }
            steps = Self.newDocument(argument)
            summary = "Wrote the text in a new document."
        case "calculate", "transfer":
            guard role == "calculator", argument.utf8.count <= (intent == "transfer" ? 3 : 7),
                let match = argument.wholeMatch(of: /([0-9]+)([-+*\/])([0-9]+)/),
                let a = Int(match.1), let b = Int(match.3)
            else { return nil }
            let result: Int
            switch match.2 {
            case "+": result = a + b
            case "-": result = a - b
            case "*": result = a * b
            case "/" where b != 0 && a % b == 0: result = a / b
            default: return nil
            }
            let allClear = ["escape", "escape"]
            let keys = allClear + argument.map(String.init) + ["="]
            var plan: [JSONValue] = [
                ["action": "keys", "keys": .array(keys.map(JSONValue.string))],
                ["action": "verify", "text": .string(String(result))],
            ]
            if intent == "transfer" {
                guard let destination, Self.roles[destination] == "editor" else { return nil }
                plan.append(["action": "focus", "app": .string(destination)])
                plan += Self.newDocument(String(result))
                summary = "Wrote \(result) in a new document."
            } else {
                summary = String(result)
            }
            steps = plan
        case "zoom_in", "zoom_out", "rotate_left", "rotate_right":
            guard let count = Int(argument), (1...4).contains(count),
                role == "viewer" || (role == "zoom" && intent.hasPrefix("zoom_"))
            else { return nil }
            let key = switch intent {
            case "zoom_in": "="
            case "zoom_out": "-"
            case "rotate_left": "l"
            default: "r"
            }
            steps = Array(repeating: Self.shortcut(key), count: count)
            summary = "Pressed ⌘\(key.uppercased())" + (count == 1 ? "." : " \(count) times.")
        default: return nil
        }
    }

    private static func shortcut(_ key: String) -> JSONValue {
        ["action": "key", "key": .string(key), "modifiers": ["cmd"]]
    }

    private static func newDocument(_ text: String) -> [JSONValue] {
        [shortcut("n"), ["action": "type", "text": .string(text)], ["action": "verify"]]
    }
}
