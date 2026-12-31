import Foundation

/// An ACP agent the overlay can run: a command that speaks the Agent Client Protocol over stdio.
public struct AgentSpec: Codable, Sendable, Hashable, Identifiable {
    public var id: String
    public var name: String
    public var command: String
    public var args: [String]
    public var enabled: Bool
    /// Values for the agent's session config options (such as "model"), keyed by option id.
    public var options: [String: String]
    /// Model option values hidden from model pickers in Assistant and Computer Use.
    public var disabledModels: [String]

    public init(
        id: String, name: String, command: String, args: [String] = [], enabled: Bool,
        options: [String: String] = [:], disabledModels: [String] = []
    ) {
        self.id = id
        self.name = name
        self.command = command
        self.args = args
        self.enabled = enabled
        self.options = options
        self.disabledModels = disabledModels
    }

    public init(from decoder: any Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        id = try values.decode(String.self, forKey: .id)
        name = try values.decode(String.self, forKey: .name)
        command = try values.decode(String.self, forKey: .command)
        args = try values.decodeIfPresent([String].self, forKey: .args) ?? []
        enabled = try values.decode(Bool.self, forKey: .enabled)
        options = try values.decodeIfPresent([String: String].self, forKey: .options) ?? [:]
        disabledModels = try values.decodeIfPresent([String].self, forKey: .disabledModels) ?? []
    }

    public func isModelEnabled(_ value: String) -> Bool {
        !disabledModels.contains(value)
    }

    /// The fastest that got Hexpert's spoken questions and desktop tasks right. Linux has the same list in `markModels`.
    private var recommendedModel: String? {
        switch id {
        case "claude": "fable"
        case "codex": "gpt-6.2-sol"
        case "grok": "grok-4.6"
        case "antigravity": "gemini-4-hydrogen"
        default: nil
        }
    }

    public func modelTitle(_ choice: SessionOption.Choice) -> String {
        choice.value == recommendedModel ? "\(choice.name) (Recommended)" : choice.name
    }

    /// Model choices offered for this provider (omits Claude's ambiguous `"default"` placeholder when concrete models exist).
    public func selectableModelChoices(in option: SessionOption) -> [SessionOption.Choice] {
        guard id == "claude", option.category == "model" else { return option.choices }
        let concrete = option.choices.filter { $0.value.lowercased() != "default" }
        return concrete.isEmpty ? option.choices : concrete
    }

    /// Choices visible in model pickers: hides `disabledModels` while preserving `current` so an active selection stays valid.
    public func visibleModelChoices(in option: SessionOption, preserving current: String? = nil) -> [SessionOption.Choice] {
        let selectable = selectableModelChoices(in: option)
        let filtered = selectable.filter { isModelEnabled($0.value) || $0.value == current }
        return filtered.isEmpty ? selectable : filtered
    }

    /// The resolved default model value for this provider, falling back to the first enabled selectable model when unset or hidden.
    public func defaultModelValue(in option: SessionOption) -> String {
        let selectable = selectableModelChoices(in: option)
        if let saved = options[option.id], selectable.contains(where: { $0.value == saved }) {
            return saved
        }
        if selectable.contains(where: { $0.value == option.currentValue && isModelEnabled($0.value) }) {
            return option.currentValue
        }
        if let firstEnabled = selectable.first(where: { isModelEnabled($0.value) }) {
            return firstEnabled.value
        }
        return selectable.first?.value ?? option.currentValue
    }

    /// Whether a built-in provider's own command-line tool is in one of these folders.
    package func isInstalled(in path: String) -> Bool {
        let tool = id == "antigravity" ? "agy" : id
        return Set([tool, command]).allSatisfy { name in
            path.split(separator: ":").contains { FileManager.default.isExecutableFile(atPath: "\($0)/\(name)") }
        }
    }

    public var commandLine: String { ([command] + args).joined(separator: " ") }

    /// What a running session depends on. Options and hidden models can change while it stays connected.
    public var launch: [String] { [id, command] + args }

    public static let claude = AgentSpec(
        id: "claude", name: "Claude", command: "npx", args: ["-y", "@agentclientprotocol/claude-agent-acp@0.113.0"], enabled: true)
    public static let codex = AgentSpec(
        id: "codex", name: "Codex", command: "npx", args: ["-y", "@agentclientprotocol/codex-acp@2.12.1"], enabled: true)

    /// Agents offered under Add Provider, with the launch commands from the ACP registry.
    public static let presets = [
        claude,
        codex,
        AgentSpec(id: "grok", name: "Grok Build", command: "grok", args: ["agent", "stdio"], enabled: true),
        AgentSpec(id: "antigravity", name: "Antigravity", command: "agy", args: ["acp"], enabled: true),
        AgentSpec(id: "gemini", name: "Gemini CLI", command: "npx", args: ["-y", "@google/gemini-cli@0.61.0", "--acp"], enabled: true),
        AgentSpec(id: "copilot", name: "GitHub Copilot", command: "npx", args: ["-y", "@github/copilot@1.0.88", "--acp"], enabled: true),
    ]
}

/// A file or folder whose text goes into every provider's context.
public struct KnowledgeSource: Codable, Sendable, Hashable, Identifiable {
    public var id: UUID
    public var path: String
    public var enabled: Bool

    public init(id: UUID = UUID(), path: String, enabled: Bool = true) {
        self.id = id
        self.path = path
        self.enabled = enabled
    }
}

/// Preset positions for the launcher. A free drag can place it between presets.
public enum OverlayPosition: String, Codable, Sendable, CaseIterable {
    case topLeft, topCenter, topRight, bottomLeft, bottomCenter, bottomRight

    public enum Column: Sendable { case left, center, right }

    public var column: Column {
        switch self {
        case .topLeft, .bottomLeft: .left
        case .topCenter, .bottomCenter: .center
        case .topRight, .bottomRight: .right
        }
    }

    public var isTop: Bool { [.topLeft, .topCenter, .topRight].contains(self) }
}

public struct OverlayConfig: Codable, Sendable, Equatable {
    /// The user's name, as the other side would say it. Used in prompts and to spot questions addressed to them.
    public var name: String
    public var about: String
    public var facts: String
    /// The id of the chosen `InstructionPreset`, if any.
    public var preset: String?
    /// The user's own instructions, sent after the preset's.
    public var instructions: String
    public var knowledge: [KnowledgeSource]
    public var meetingsEnabled: Bool
    public var meetingReminders: Bool
    public var followHexMeetings: Bool
    public var searchMeetings: Bool
    /// Give each new assistant session the recent requests saved in History, so it can pick up earlier work.
    public var rememberWork: Bool
    public var autoSuggest: Bool
    public var privateMode: Bool
    public var hideFromSharing: Bool
    public var openAtLogin: Bool
    public var allSpaces: Bool
    public var position: OverlayPosition
    public var hexPath: String
    public var agents: [AgentSpec]
    /// The id of the provider that carries out spoken requests, or nil for Automatic.
    public var assistant: String?
    /// The provider Automatic tries first before falling back to another enabled provider, or nil for the first enabled one.
    public var preferredAssistant: String?
    /// Handle clear local actions (open/quit apps, start/stop recording) in Rust before calling an ACP provider.
    public var localRouting: Bool
    /// Append every local routing decision to a daily JSON Lines file on this Mac, for benchmarking the router.
    public var routingLog: Bool
    /// Also keep the audio behind each logged request, to check what the speech model misheard.
    public var routingAudio: Bool
    /// Offer recordings of the screen that turn into notes about what the user pointed at.
    public var annotations: Bool
    /// Move replies to an empty part of the screen near where they belong.
    public var repliesAvoidContent: Bool
    /// Optional path to a local System One GGUF model (such as d1-2B) for `hexpert-decide`.
    public var decisionModelPath: String?
    /// Optional path to a `llama-server` executable that supports `/v1/systemone`.
    public var llamaServerPath: String?
    public var macIntegrations: [MacIntegration: Bool]
    public var computerUse: ComputerUseSettings
    /// The speech model Hex's engine transcribes with, by its id in the engine's catalog.
    public var speechModel: String
    /// The language spoken to Hexpert, as a code like "en", or "auto" for a model that detects it.
    public var speechLanguage: String
    /// The user's own words for the speech engine, ahead of the app and window names Hexpert adds itself.
    public var vocabulary: [SpeechVocabularyEntry]
    public var talkKey: TalkKey
    public var dictationKey: TalkKey
    public var overlayKey: TalkKey
    public var suggestKey: TalkKey
    public var recordKey: TalkKey
    public var annotationKey: TalkKey
    public var talkMode: TalkMode
    public var dictationStyle: DictationStyle
    /// The microphone's Core Audio unique id, or nil for the system's default input.
    public var microphone: String?
    /// When true, close the microphone completely whenever not dictating or listening (may clip the opening moment).
    public var turnOffMicWhenIdle: Bool
    /// When true, other apps play quietly while the user talks to Hexpert.
    public var lowerOtherSound: Bool
    /// When true, continuous assistant listening stops automatically after `autoSleepSeconds` of silence.
    public var autoSleepListening: Bool
    /// Seconds of silence before continuous listening stops automatically when `autoSleepListening` is on.
    public var autoSleepSeconds: Int
    /// Whether the user finished Set Up Hexpert.
    public var setupComplete: Bool

    public static let autoSleepRange = 10...3600
    public static let defaultAutoSleepSeconds = 60

    public static func clampedAutoSleepSeconds(_ seconds: Int) -> Int {
        min(autoSleepRange.upperBound, max(autoSleepRange.lowerBound, seconds))
    }

    public static func defaults(name: String) -> OverlayConfig {
        OverlayConfig(
            name: name,
            about: "",
            facts: "",
            preset: nil,
            instructions: "",
            knowledge: [],
            meetingsEnabled: true,
            meetingReminders: false,
            followHexMeetings: false,
            searchMeetings: true,
            rememberWork: true,
            autoSuggest: true,
            privateMode: false,
            hideFromSharing: true,
            openAtLogin: false,
            allSpaces: true,
            position: .topCenter,
            hexPath: "/Applications/Hex.app/Contents/MacOS/hex",
            agents: [.claude, .codex],
            assistant: nil,
            preferredAssistant: nil,
            localRouting: true,
            routingLog: false,
            routingAudio: false,
            annotations: false,
            repliesAvoidContent: false,
            decisionModelPath: nil,
            llamaServerPath: nil,
            macIntegrations: MacIntegration.defaults,
            computerUse: ComputerUseSettings(),
            speechModel: HexEngine.defaultModel,
            speechLanguage: "auto",
            vocabulary: [],
            talkKey: .standard,
            dictationKey: .dictation,
            overlayKey: .overlay,
            suggestKey: .suggest,
            recordKey: .record,
            annotationKey: .annotation,
            talkMode: .hold,
            dictationStyle: .polished,
            microphone: nil,
            turnOffMicWhenIdle: false,
            lowerOtherSound: true,
            autoSleepListening: false,
            autoSleepSeconds: Self.defaultAutoSleepSeconds,
            setupComplete: false
        )
    }

    /// The preset's instructions followed by the user's own.
    public var allInstructions: String {
        [InstructionPreset.named(preset)?.instructions ?? "", instructions]
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
            .joined(separator: "\n\n")
    }

    /// The provider Automatic tries first: `preferredAssistant` while enabled, else the first enabled one.
    public var preferredAssistantAgent: AgentSpec? {
        if let preferred = agents.first(where: { $0.id == preferredAssistant && $0.enabled }) { return preferred }
        return agents.first(where: \.enabled)
    }

    /// Enabled providers in the order they answer. One pinned with `assistant` comes first and is the only one that does.
    public var orderedEnabledAgents: [AgentSpec] {
        let enabled = agents.filter(\.enabled)
        guard let first = enabled.first(where: { $0.id == assistant }) ?? preferredAssistantAgent else { return enabled }
        let rest = preferredAssistantAgent.map { preferred in [preferred] + enabled.filter { $0.id != preferred.id } } ?? enabled
        return [first] + rest.filter { $0.id != first.id }
    }

    /// Keeps the order in the agents list itself, so versions without an ordered page still follow it.
    package mutating func setAnswerOrder(_ ids: [String]) {
        let enabled = ids.compactMap { id in agents.first { $0.id == id && $0.enabled } }
        guard let first = enabled.first, enabled.count == agents.count(where: \.enabled) else { return }
        agents = enabled + agents.filter { !$0.enabled }
        preferredAssistant = nil
        if assistant != nil { assistant = first.id }
    }

    /// Turns a provider on as the last one to answer, adding it when it's new.
    package mutating func connect(_ spec: AgentSpec) {
        guard agents.first(where: { $0.id == spec.id })?.enabled != true else { return }
        let order = orderedEnabledAgents.map(\.id) + [spec.id]
        if !agents.contains(where: { $0.id == spec.id }) { agents.append(spec) }
        for index in agents.indices where agents[index].id == spec.id { agents[index].enabled = true }
        setAnswerOrder(order)
    }

    package mutating func disconnect(_ id: String) {
        for index in agents.indices where agents[index].id == id { agents[index].enabled = false }
        if assistant == id { assistant = nil }
        if preferredAssistant == id { preferredAssistant = nil }
    }

    /// The provider that carries out spoken requests: the chosen one while it's enabled, else the preferred or first enabled one.
    public var assistantAgent: AgentSpec? {
        assistantAgent(skipping: [])
    }

    package func assistantAgent(skipping limited: Set<String>) -> AgentSpec? {
        if let chosen = agents.first(where: { $0.id == assistant && $0.enabled }) { return chosen }
        if let preferred = agents.first(where: { $0.id == preferredAssistant && $0.enabled && !limited.contains($0.id) }) {
            return preferred
        }
        return agents.first { $0.enabled && !limited.contains($0.id) }
    }

    public var myNames: [String] {
        name.split(separator: " ").first.map { [String($0)] } ?? []
    }
}

extension OverlayConfig {
    /// Settings missing from the file, such as ones added in a later version, take their default values.
    /// A config from before setup existed counts as set up.
    public init(from decoder: any Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        let defaults = Self.defaults(name: "")
        func value<T: Decodable>(_ key: CodingKeys, _ fallback: T) throws -> T {
            try container.decodeIfPresent(T.self, forKey: key) ?? fallback
        }
        name = try value(.name, defaults.name)
        about = try value(.about, defaults.about)
        facts = try value(.facts, defaults.facts)
        preset = try container.decodeIfPresent(String.self, forKey: .preset)
        instructions = try value(.instructions, defaults.instructions)
        knowledge = try value(.knowledge, defaults.knowledge)
        meetingsEnabled = try value(.meetingsEnabled, defaults.meetingsEnabled)
        meetingReminders = try value(.meetingReminders, defaults.meetingReminders)
        followHexMeetings = try value(.followHexMeetings, container.contains(.hexPath))
        searchMeetings = try value(.searchMeetings, defaults.searchMeetings)
        rememberWork = try value(.rememberWork, defaults.rememberWork)
        autoSuggest = try value(.autoSuggest, defaults.autoSuggest)
        privateMode = try value(.privateMode, defaults.privateMode)
        hideFromSharing = try value(.hideFromSharing, defaults.hideFromSharing)
        openAtLogin = try value(.openAtLogin, defaults.openAtLogin)
        allSpaces = try value(.allSpaces, defaults.allSpaces)
        position = try value(.position, defaults.position)
        hexPath = try value(.hexPath, defaults.hexPath)
        agents = try value(.agents, defaults.agents)
        assistant = try container.decodeIfPresent(String.self, forKey: .assistant)
        preferredAssistant = try container.decodeIfPresent(String.self, forKey: .preferredAssistant)
        localRouting = try value(.localRouting, defaults.localRouting)
        routingLog = try value(.routingLog, defaults.routingLog)
        routingAudio = try value(.routingAudio, defaults.routingAudio)
        annotations = try value(.annotations, defaults.annotations)
        repliesAvoidContent = try value(.repliesAvoidContent, defaults.repliesAvoidContent)
        decisionModelPath = try container.decodeIfPresent(String.self, forKey: .decisionModelPath)
        llamaServerPath = try container.decodeIfPresent(String.self, forKey: .llamaServerPath)
        macIntegrations = try defaults.macIntegrations.merging(value(.macIntegrations, [:])) { _, saved in saved }
        computerUse = try value(.computerUse, defaults.computerUse)
        speechModel = try value(.speechModel, defaults.speechModel)
        speechLanguage = try value(.speechLanguage, defaults.speechLanguage)
        vocabulary = try value(.vocabulary, defaults.vocabulary)
        func shortcut(_ key: CodingKeys, excluding used: Set<TalkKey> = []) -> TalkKey? {
            guard let parsed = try? container.decode(TalkKey.self, forKey: key),
                !TalkKey.taken.contains(parsed), !used.contains(parsed)
            else { return nil }
            return parsed
        }
        func firstFree(_ candidates: [TalkKey], excluding used: Set<TalkKey>) -> TalkKey {
            candidates.first { !used.contains($0) } ?? candidates[0]
        }
        let defaultsList: [TalkKey] = [.standard, .dictation, .overlay, .suggest, .record]
        let rawOverlay = shortcut(.overlayKey)
        let rawSuggest = shortcut(.suggestKey)
        let rawRecord = shortcut(.recordKey)
        let rawTalk = shortcut(.talkKey)
        let rawDictation = shortcut(.dictationKey)
        // Preserve existing behavior: if talkKey was set to a default shortcut, the other defaults step aside cleanly.
        var used: Set<TalkKey> = []
        if let rawOverlay { overlayKey = rawOverlay; used.insert(rawOverlay) } else { overlayKey = .overlay }
        if let rawSuggest, !used.contains(rawSuggest) { suggestKey = rawSuggest; used.insert(rawSuggest) } else { suggestKey = .suggest }
        if let rawRecord, !used.contains(rawRecord) { recordKey = rawRecord; used.insert(rawRecord) } else { recordKey = .record }
        let reservedDefaults = Set([
            rawOverlay == nil ? TalkKey.overlay : nil,
            rawSuggest == nil ? TalkKey.suggest : nil,
            rawRecord == nil ? TalkKey.record : nil,
        ].compactMap { $0 })
        if let rawTalk, !used.contains(rawTalk), !reservedDefaults.contains(rawTalk) {
            talkKey = rawTalk
        } else {
            talkKey = firstFree(defaultsList, excluding: used.union(reservedDefaults))
        }
        used.insert(talkKey)
        if let rawDictation, !used.contains(rawDictation), !reservedDefaults.contains(rawDictation) {
            dictationKey = rawDictation
        } else {
            dictationKey = firstFree([.dictation, .standard, .overlay, .suggest, .record], excluding: used.union(reservedDefaults))
        }
        used.insert(dictationKey)
        if rawOverlay == nil {
            overlayKey = firstFree([.overlay, .suggest, .record, .standard, .dictation], excluding: used)
            used.insert(overlayKey)
        }
        if rawSuggest == nil {
            suggestKey = firstFree([.suggest, .overlay, .record, .standard, .dictation], excluding: used)
            used.insert(suggestKey)
        }
        if rawRecord == nil {
            recordKey = firstFree([.record, .suggest, .overlay, .standard, .dictation], excluding: used)
            used.insert(recordKey)
        }
        let rawAnnotation = shortcut(.annotationKey, excluding: used)
        annotationKey = rawAnnotation
            ?? firstFree([.annotation, .record, .suggest, .overlay, .standard, .dictation], excluding: used)
        talkMode = (try? container.decodeIfPresent(TalkMode.self, forKey: .talkMode)) ?? defaults.talkMode
        dictationStyle = (try? container.decodeIfPresent(DictationStyle.self, forKey: .dictationStyle)) ?? defaults.dictationStyle
        microphone = try container.decodeIfPresent(String.self, forKey: .microphone)
        turnOffMicWhenIdle = try value(.turnOffMicWhenIdle, defaults.turnOffMicWhenIdle)
        lowerOtherSound = try value(.lowerOtherSound, defaults.lowerOtherSound)
        autoSleepListening = try value(.autoSleepListening, defaults.autoSleepListening)
        autoSleepSeconds = Self.clampedAutoSleepSeconds(try value(.autoSleepSeconds, defaults.autoSleepSeconds))
        setupComplete = try value(.setupComplete, true)
    }
}
