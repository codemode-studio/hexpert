import Foundation

/// A global shortcut, stored by key name so people and agents can read and write it.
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

    public var key: String
    public var modifiers: [Modifier]

    public init?(key: String, modifiers: [Modifier]) {
        if key.lowercased() == "modifiers", !modifiers.isEmpty {
            self.key = "Modifiers"
        } else {
            guard let name = Self.keyCodes.keys.first(where: { $0.caseInsensitiveCompare(key) == .orderedSame }) else { return nil }
            self.key = name
        }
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
    public static let overlay = TalkKey(key: "O", modifiers: [.control, .option])!
    public static let suggest = TalkKey(key: "Space", modifiers: [.control, .option])!
    public static let record = TalkKey(key: "R", modifiers: [.control, .option])!
    public static let annotation = TalkKey(key: "A", modifiers: [.control, .option])!

    /// Shortcuts Hexpert reserves and cannot reassign.
    public static let taken: Set<TalkKey> = [TalkKey(key: "Escape", modifiers: [])!]

    /// The key's virtual key code on the ANSI layout, which Carbon's hot keys take.
    public var keyCode: Int? { Self.keyCodes[key] }

    /// Whether binding this shortcut globally is likely to interfere with ordinary typing or system shortcuts.
    package var replacesTyping: Bool {
        if keyCode == nil { return modifiers.count == 1 }
        return modifiers.allSatisfy { $0 == .shift } && !(key.first == "F" && Int(key.dropFirst()) != nil)
    }

    public var symbols: [String] { modifiers.map(\.symbol) + (keyCode == nil ? [] : [key]) }

    public static func key(forCode code: Int) -> String? { keyCodes.first { $0.value == code }?.key }

    static let keyCodes: [String: Int] = {
        let keys = Array("ASDFHGZXCVBQWERYTOUIPLJKNM1234567890").map(String.init) + (1...12).map { "F\($0)" } + ["Space"]
        let codes = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 14, 15, 16, 17, 31, 32, 34, 35, 37, 38, 40, 45, 46]
            + [18, 19, 20, 21, 23, 22, 26, 28, 25, 29] + [122, 120, 99, 118, 96, 97, 98, 100, 101, 109, 103, 111] + [49]
        let extra: [String: Int] = [
            "Return": 36, "Tab": 48, "Delete": 51, "Escape": 53, "Forward Delete": 117,
            "Left": 123, "Right": 124, "Down": 125, "Up": 126, "Home": 115, "End": 119, "Page Up": 116, "Page Down": 121,
            "F13": 105, "F14": 107, "F15": 113, "F16": 106, "F17": 64, "F18": 79, "F19": 80, "F20": 90,
            "=": 24, "-": 27, "]": 30, "[": 33, "'": 39, ";": 41, "\\": 42, ",": 43, "/": 44, ".": 47, "`": 50,
            "Pad 0": 82, "Pad 1": 83, "Pad 2": 84, "Pad 3": 85, "Pad 4": 86, "Pad 5": 87, "Pad 6": 88,
            "Pad 7": 89, "Pad 8": 91, "Pad 9": 92, "Pad .": 65, "Pad *": 67, "Pad +": 69, "Pad Clear": 71,
            "Pad /": 75, "Pad Enter": 76, "Pad -": 78, "Pad =": 81,
        ]
        return Dictionary(uniqueKeysWithValues: zip(keys, codes)).merging(extra) { existing, _ in existing }
    }()
}

public enum TalkMode: String, Codable, Sendable, CaseIterable {
    /// Talk while the key is held down.
    case hold
    /// Press once to start and again to stop.
    case toggle
}

/// Tracks a modifier-only shortcut chord (such as ⌃⌘) without misfiring on combos like ⌃⌘F, ⌃⌘Space or ⌃⌘⇧4.
package struct ModifierChord {
    private let required: Set<TalkKey.Modifier>
    private var previous: Set<TalkKey.Modifier> = []
    private var armed = false
    private var active = false
    private var tainted = false

    package init(_ modifiers: [TalkKey.Modifier]) {
        required = Set(modifiers)
    }

    package enum Change: Equatable { case pressed, released, cancelled, toggled }

    package mutating func reset() {
        previous = []
        armed = false
        active = false
        tainted = false
    }

    /// Suppresses or cancels the chord when a non-modifier key is pressed while modifiers are down.
    package mutating func keyPressed(mode: TalkMode) -> Change? {
        guard !previous.isEmpty || active || armed else { return nil }
        tainted = true
        armed = false
        if mode == .hold, active {
            active = false
            return .cancelled
        }
        return nil
    }

    package mutating func update(_ held: [TalkKey.Modifier], mode: TalkMode) -> Change? {
        let current = Set(held)
        defer {
            previous = current
            if current.isEmpty { tainted = false }
        }
        switch mode {
        case .hold:
            if active {
                if current == required { return nil }
                active = false
                if current.isSuperset(of: required) {
                    tainted = true
                    return .cancelled
                }
                return .released
            }
            if !tainted, current == required, previous.isStrictSubset(of: required) {
                active = true
                return .pressed
            }
            return nil
        case .toggle:
            if armed {
                if current == required { return nil }
                armed = false
                if current.isStrictSubset(of: required) {
                    return .toggled
                }
                tainted = true
                return nil
            }
            if !tainted, current == required, previous.isStrictSubset(of: required) {
                armed = true
            }
            return nil
        }
    }
}
