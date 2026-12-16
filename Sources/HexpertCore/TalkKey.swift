import Foundation

/// A speech shortcut, stored by key name so people and agents can read and write it.
public struct TalkKey: Codable, Sendable, Hashable {
    public enum Modifier: String, Codable, Sendable, CaseIterable, Comparable {
        case control, option, shift, command

        public var symbol: String {
            switch self {
            case .control: "⌃"
            case .option: "⌥"
            case .shift: "⇧"
            case .command: "⌘"
            }
        }

        public static func < (a: Self, b: Self) -> Bool { allCases.firstIndex(of: a)! < allCases.firstIndex(of: b)! }
    }

    /// A letter, a digit, Space or F1 to F12. Every key but F1 to F12 needs ⌃, ⌥ or ⌘, so typing never triggers it.
    public var key: String
    public var modifiers: [Modifier]

    public init?(key: String, modifiers: [Modifier]) {
        guard let key = Self.keyCodes.keys.first(where: { $0.caseInsensitiveCompare(key) == .orderedSame }) else { return nil }
        let functionKey = key.count > 1 && key.hasPrefix("F")
        guard functionKey || modifiers.contains(where: { $0 != .shift }) else { return nil }
        self.key = key
        self.modifiers = Array(Set(modifiers)).sorted()
    }

    public init(from decoder: any Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        let key = try container.decode(String.self, forKey: .key)
        let modifiers = try container.decodeIfPresent([Modifier].self, forKey: .modifiers) ?? []
        guard let valid = TalkKey(key: key, modifiers: modifiers) else {
            throw DecodingError.dataCorruptedError(forKey: .key, in: container, debugDescription: "No talk key \(key)")
        }
        self = valid
    }

    public static let standard = TalkKey(key: "D", modifiers: [.control, .option])!
    public static let dictation = TalkKey(key: "V", modifiers: [.control, .option])!

    /// Shortcuts Hexpert already uses for something else.
    public static let taken: Set<TalkKey> = [TalkKey(key: "Space", modifiers: [.control, .option])!, TalkKey(key: "O", modifiers: [.control, .option])!]

    /// The key's virtual key code on the ANSI layout, which Carbon's hot keys take.
    public var keyCode: Int { Self.keyCodes[key] ?? 0 }

    public var symbols: [String] { modifiers.map(\.symbol) + [key] }

    public static func key(forCode code: Int) -> String? { keyCodes.first { $0.value == code }?.key }

    static let keyCodes: [String: Int] = {
        let keys = Array("ASDFHGZXCVBQWERYTOUIPLJKNM1234567890").map(String.init) + (1...12).map { "F\($0)" } + ["Space"]
        let codes = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 14, 15, 16, 17, 31, 32, 34, 35, 37, 38, 40, 45, 46]
            + [18, 19, 20, 21, 23, 22, 26, 28, 25, 29] + [122, 120, 99, 118, 96, 97, 98, 100, 101, 109, 103, 111] + [49]
        return Dictionary(uniqueKeysWithValues: zip(keys, codes))
    }()
}

public enum TalkMode: String, Codable, Sendable, CaseIterable {
    /// Talk while the key is held down.
    case hold
    /// Press once to start and again to stop.
    case toggle
}
