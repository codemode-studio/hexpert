import Foundation

/// Configures Hexpert over stdio through the Model Context Protocol. The running app reloads the config file.
public struct SettingsMCP: MCPStdioServer {
    let store: ConfigStore
    public let version: String
    let workingDirectory: URL

    public init(store: ConfigStore, version: String, workingDirectory: URL = URL(fileURLWithPath: FileManager.default.currentDirectoryPath)) {
        self.store = store
        self.version = version
        self.workingDirectory = workingDirectory
    }

    public var name: String { "hexpert" }
    public var title: String { "Hexpert" }

    public var instructions: String {
        """
        Hexpert is a Mac assistant with local dictation and optional meeting recording. Read the settings before \
        changing the assistant, Mac integrations, Computer Use, speech, profile, knowledge or meeting preferences. \
        Only enable Computer Use or add apps when the user explicitly requests it. \
        The assistant provider receives the user's profile, quick facts and enabled knowledge when its session \
        starts or these settings change. Enabled providers receive that context when a meeting starts. \
        Changes to meeting instructions apply to the next question.
        """
    }

    private var meetings: MeetingMCP { MeetingMCP(store: store, version: version, access: .all) }

    public var tools: [JSONValue] { Tool.allCases.map(\.definition) + meetings.tools }

    public func call(_ name: String, arguments: JSONValue) async throws -> JSONValue? {
        guard let tool = Tool(rawValue: name) else { return try await meetings.call(name, arguments: arguments) }
        return try await call(tool, arguments: arguments)
    }

    // MARK: - Tools

    enum Tool: String, CaseIterable {
        case getSettings = "get_settings"
        case planSetup = "plan_setup"
        case updateSettings = "update_settings"
        case addKnowledge = "add_knowledge"
        case removeKnowledge = "remove_knowledge"
        case writeNote = "write_note"

        var definition: JSONValue {
            ["name": .string(rawValue), "description": .string(description), "inputSchema": inputSchema]
        }

        private var description: String {
            switch self {
            case .planSetup: SetupGoal.toolDescription
            case .getSettings:
                "Read the assistant provider, speech, Mac integrations, profile, knowledge sources, meeting presets, instructions and overlay settings."
            case .updateSettings:
                "Change any of Hexpert's settings. Pass only the ones to change. Text settings replace the whole value, so read them first to keep what's there."
            case .addKnowledge:
                "Share files or folders with the assistant and meeting providers. Reads Markdown, plain text, CSV, JSON, YAML and PDF files, including files in subfolders."
            case .removeKnowledge:
                "Stop sharing files or folders with the agents. The files themselves are left alone."
            case .writeNote:
                "Save a Markdown note to the knowledge base for the assistant and meeting providers. An existing note with the same title is replaced. Use get_settings to list notes."
            }
        }

        private var inputSchema: JSONValue {
            switch self {
            case .planSetup: SetupGoal.schema
            case .getSettings:
                ["type": "object", "properties": [:]]
            case .updateSettings:
                [
                    "type": "object",
                    "properties": [
                        "name": text("The user's name. During meetings, Hexpert uses the first word to detect questions addressed to them."),
                        "about": text("A short description of the user: role, experience, what they're known for."),
                        "facts": text("Quick facts the agents treat as true, one per line, such as numbers, dates, rates and availability."),
                        "instructions": text("The user's meeting instructions, sent after the meeting preset's instructions."),
                        "preset": [
                            "type": ["string", "null"],
                            "description": "The ID of a meeting preset from get_settings, or null for none.",
                        ],
                        "assistant": [
                            "type": ["string", "null"],
                            "description": "The provider ID from get_settings for spoken and typed assistant requests, or null for Automatic. Automatic starts with preferredAssistant (or the first enabled provider) and can switch to another enabled provider on a failure before output.",
                        ],
                        "preferredAssistant": [
                            "type": ["string", "null"],
                            "description": "The provider ID from get_settings that Automatic mode tries first before falling back to another enabled provider, or null for the first enabled provider.",
                        ],
                        "localRouting": flag("Route clear local commands (open/quit apps, start/stop recording) through the local Rust router before calling an ACP provider."),
                        "routingLog": flag("Record every local routing decision, including speech Hexpert ignores, to daily files on this Mac for benchmarking. Not written in private mode."),
                        "routingAudio": flag("While routingLog is on, also keep the audio of the last \(RoutingLog.maxClips) spoken requests on this Mac, including overheard speech, to check transcription. Off by default. Not written in private mode."),
                        "repliesAvoidContent": flag("Move replies to an empty part of the screen near the bubble, and again when the window in front changes. Off by default. Needs Screen Recording."),
                        "annotations": flag("Offer annotations: record a display while the user talks and points, then write notes about what they meant. Off by default. Nothing leaves this Mac until the user sends one."),
                        "decisionModelPath": [
                            "type": ["string", "null"],
                            "description": "Optional path to a local System One GGUF model (such as d1-2B) used by hexpert-decide, or null to disable.",
                        ],
                        "llamaServerPath": [
                            "type": ["string", "null"],
                            "description": "Optional path to a llama-server executable supporting /v1/systemone, or null to disable.",
                        ],
                        "macIntegrations": [
                            "type": "object",
                            "description": "Enable or disable Mac actions by integration. Omitted switches keep their current values.",
                            "properties": .object(Dictionary(uniqueKeysWithValues: MacIntegration.allCases.map {
                                ($0.rawValue, flag("Allow the assistant to use \($0.name)."))
                            })),
                            "additionalProperties": false,
                        ],
                        "computerUse": [
                            "type": "object", "additionalProperties": false,
                            "description": "Change only the supplied Computer Use settings. Only add apps with the user's consent.",
                            "properties": [
                                "enabled": flag("Allow the assistant to read windows of the selected apps."),
                                "autonomy": [
                                    "type": "string", "enum": ["supervised", "autonomous"],
                                    "description": "supervised uses allowedApps with per-action approval; autonomous drives any non-protected app hands-free, asking once before using a terminal, before each high-risk command, and once per request before System Settings changes, with mouse takeover and Esc Esc stop.",
                                ],
                                "allowedApps": [
                                    "type": "array", "items": ["type": "string"],
                                    "description": "Replace the list of allowed app bundle IDs. Pass [] to remove all apps.",
                                ],
                                "allowInteraction": flag("Offer clicks, typing and scrolling with approval for each action."),
                                "showCursor": flag("Show the assistant cursor while interacting."),
                                "model": [
                                    "type": ["string", "null"],
                                    "description": "Optional fast model ID for Computer Use turns (e.g. gpt-6-luna or haiku), or null to match the Assistant provider.",
                                ],
                                "effort": [
                                    "type": ["string", "null"],
                                    "description": "Optional reasoning effort ID for Computer Use turns (e.g. low), or null to match the Assistant provider.",
                                ],
                                "fastMode": flag("Enable provider fast mode (when offered) during Computer Use turns."),
                            ],
                        ],
                        "speechModel": text("The id of the speech model Hexpert transcribes with, such as parakeet_unified_en (English) or parakeet_v3 (25 European languages). Hexpert downloads it if needed."),
                        "speechLanguage": text("The language the user speaks to Hexpert, as a code like en or pt, or auto for a model that detects it. Set speechModel in the same update if the current model does not support the language."),
                        "vocabulary": [
                            "type": "array",
                            "description": "Replace the user's own list of names and words to spell a certain way in speech and dictation. Read get_settings first and pass back the words to keep.",
                            "items": [
                                "type": "object", "additionalProperties": false, "required": ["term"],
                                "properties": [
                                    "term": text("The word as it should be written, such as tldraw."),
                                    "soundsLike": [
                                        "type": "array", "items": ["type": "string"],
                                        "description": "What the speech model writes instead, such as TL draw. Each is replaced with the term, so leave out ordinary phrases.",
                                    ],
                                ],
                            ],
                        ],
                        "talkKey": shortcut("Ask the assistant."),
                        "dictationKey": shortcut("Dictate locally into the focused field or copy to the clipboard."),
                        "overlayKey": shortcut("Show or hide the overlay."),
                        "suggestKey": shortcut("Suggest something to say during a meeting."),
                        "recordKey": shortcut("Start or stop recording a meeting."),
                        "annotationKey": shortcut("Start or stop an annotation. Needs annotations on."),
                        "talkMode": [
                            "type": "string", "enum": .array(TalkMode.allCases.map { .string($0.rawValue) }),
                            "description": "Both speech shortcuts use hold while the key is down, or toggle to press once to start and again to stop.",
                        ],
                        "dictationStyle": [
                            "type": "string", "enum": .array(DictationStyle.allCases.map { .string($0.rawValue) }),
                            "description": "How dictated text is written. polished: full sentences, fillers trimmed. casual: lowercase start, no final period. notes: short lines, a list for several items. verbatim: exact words from the speech model.",
                        ],
                        "microphone": [
                            "type": ["string", "null"],
                            "description": "The Core Audio unique id of the microphone to listen with, or null for the system's default input.",
                        ],
                        "turnOffMicWhenIdle": flag("Close the microphone whenever not dictating or listening. Default false keeps a short standby buffer so the first syllable isn't clipped."),
                        "lowerOtherSound": flag("Play other apps quietly while the user talks to Hexpert, so music or a video doesn't cover their voice. On by default. Never applies during calls."),
                        "autoSleepListening": flag("Automatically stop continuous assistant listening after a period of silence. Off by default."),
                        "autoSleepSeconds": [
                            "type": "integer",
                            "minimum": .number(Double(OverlayConfig.autoSleepRange.lowerBound)),
                            "maximum": .number(Double(OverlayConfig.autoSleepRange.upperBound)),
                            "description": "Seconds of silence before continuous listening stops automatically when autoSleepListening is on (10 to 3600, default 60).",
                        ],
                        "meetingsEnabled": flag("Enable meeting recording, suggestions and reminders. Turning this off stops an active recording."),
                        "meetingReminders": flag("Show upcoming video calls in the overlay one minute before they start. Requires Calendar access."),
                        "followHexMeetings": flag("Follow meetings started in the separate Hex app when available."),
                        "searchMeetings": flag("Let meeting providers search earlier meeting transcripts."),
                        "rememberWork": flag("Give each new assistant session the user's recent assistant requests and results from History, so it can continue earlier work after a restart. Not shared in private mode."),
                        "autoSuggest": flag("Suggest an answer whenever the other side asks a question."),
                        "privateMode": flag("Mask sensitive details in the overlay and History."),
                        "openAtLogin": flag("Open Hexpert when the user logs in to their Mac."),
                        "hideFromSharing": flag("Keep the overlay out of screen shares and recordings."),
                        "allSpaces": flag("Show the overlay on every desktop Space."),
                        "position": [
                            "type": "string", "enum": .array(OverlayPosition.allCases.map { .string($0.rawValue) }),
                            "description": "Launcher position preset. Drag the launcher to place it freely.",
                        ],
                    ],
                    "additionalProperties": false,
                ]
            case .writeNote:
                [
                    "type": "object",
                    "properties": [
                        "title": text("The note's title, which is also its file name."),
                        "text": text("The note in Markdown."),
                    ],
                    "required": ["title", "text"],
                    "additionalProperties": false,
                ]
            case .addKnowledge, .removeKnowledge:
                [
                    "type": "object",
                    "properties": [
                        "paths": [
                            "type": "array", "items": ["type": "string"], "minItems": 1,
                            "description": "Absolute paths of files or folders. A leading ~ means the home folder.",
                        ]
                    ],
                    "required": ["paths"],
                    "additionalProperties": false,
                ]
            }
        }

        private func shortcut(_ action: String) -> JSONValue {
            [
                "type": "object",
                "description": .string("\(action) Use a key with optional modifiers, or Modifiers with a nonempty modifier list for a modifier-only shortcut. Bare typing keys are captured globally."),
                "properties": [
                    "key": ["type": "string"],
                    "modifiers": ["type": "array", "items": ["type": "string", "enum": .array(TalkKey.Modifier.allCases.map { .string($0.rawValue) })]],
                ],
                "required": ["key", "modifiers"],
            ]
        }

        private func text(_ description: String) -> JSONValue {
            ["type": "string", "description": .string(description)]
        }

        private func flag(_ description: String) -> JSONValue {
            ["type": "boolean", "description": .string(description)]
        }
    }

    func call(_ tool: Tool, arguments: JSONValue) async throws -> JSONValue {
        var config = try store.load()
        switch tool {
        case .planSetup:
            return try SetupGoal.plan(arguments, config: config)
        case .getSettings:
            return await settings(config)
        case .updateSettings:
            guard case .object(let changes) = arguments else { throw ToolError("Pass the settings to change as an object.") }
            for (key, value) in changes { try Self.set(key, to: value, in: &config) }
            let shortcuts = [config.talkKey, config.dictationKey, config.overlayKey, config.suggestKey, config.recordKey, config.annotationKey]
            guard Set(shortcuts).count == shortcuts.count else {
                throw ToolError("Choose different shortcuts for each action.")
            }
        case .addKnowledge:
            let paths = try paths(arguments)
            let missing = paths.filter { !FileManager.default.fileExists(atPath: $0) }
            guard missing.isEmpty else { throw ToolError("Nothing at \(missing.joined(separator: ", ")).") }
            for path in paths {
                if let index = config.knowledge.firstIndex(where: { resolve($0.path) == path }) {
                    config.knowledge[index].enabled = true
                } else {
                    config.knowledge.append(KnowledgeSource(path: Self.abbreviated(path)))
                }
            }
        case .removeKnowledge:
            let paths = try paths(arguments)
            let unknown = paths.filter { path in !config.knowledge.contains { resolve($0.path) == path } }
            guard unknown.isEmpty else {
                let sources = config.knowledge.map(\.path).joined(separator: ", ")
                throw ToolError("Not a knowledge source: \(unknown.joined(separator: ", ")). Sources: \(sources.isEmpty ? "none" : sources).")
            }
            config.knowledge.removeAll { paths.contains(resolve($0.path)) }
        case .writeNote:
            guard let title = arguments["title"]?.stringValue.map(Self.fileName), !title.isEmpty,
                let text = arguments["text"]?.stringValue
            else { throw ToolError("Pass a title and the note's text.") }
            try FileManager.default.createDirectory(at: store.notesFolder, withIntermediateDirectories: true)
            try text.write(to: store.notesFolder.appending(path: "\(title).md"), atomically: true, encoding: .utf8)
            let notes = Self.abbreviated(store.notesFolder.standardizedFileURL.path)
            if let index = config.knowledge.firstIndex(where: { $0.path == notes }) {
                config.knowledge[index].enabled = true
            } else {
                config.knowledge.append(KnowledgeSource(path: notes))
            }
        }
        try store.save(config)
        return await settings(config)
    }

    static func set(_ key: String, to value: JSONValue, in config: inout OverlayConfig) throws {
        func text() throws -> String {
            guard let text = value.stringValue else { throw ToolError("\(key) takes text.") }
            return text
        }
        func flag() throws -> Bool {
            guard let flag = value.boolValue else { throw ToolError("\(key) takes true or false.") }
            return flag
        }
        switch key {
        case "name": config.name = try text()
        case "about": config.about = try text()
        case "facts": config.facts = try text()
        case "instructions": config.instructions = try text()
        case "preset":
            if value == .null || value == "" {
                config.preset = nil
            } else if let preset = InstructionPreset.named(value.stringValue) {
                config.preset = preset.id
            } else {
                throw ToolError("No preset \(value.stringValue ?? "that"). Presets: \(InstructionPreset.all.map(\.id).joined(separator: ", ")).")
            }
        case "assistant":
            if value == .null || value == "" {
                config.assistant = nil
            } else if let id = value.stringValue, config.agents.contains(where: { $0.id == id }) {
                config.assistant = id
            } else {
                throw ToolError("No provider \(value.stringValue ?? "that"). Providers: \(config.agents.map(\.id).joined(separator: ", ")).")
            }
        case "preferredAssistant":
            if value == .null || value == "" {
                config.preferredAssistant = nil
            } else if let id = value.stringValue, config.agents.contains(where: { $0.id == id }) {
                config.preferredAssistant = id
            } else {
                throw ToolError("No provider \(value.stringValue ?? "that"). Providers: \(config.agents.map(\.id).joined(separator: ", ")).")
            }
        case "localRouting": config.localRouting = try flag()
        case "routingLog": config.routingLog = try flag()
        case "routingAudio": config.routingAudio = try flag()
        case "annotations": config.annotations = try flag()
        case "repliesAvoidContent": config.repliesAvoidContent = try flag()
        case "decisionModelPath":
            config.decisionModelPath = value == .null || value == "" ? nil : try text()
        case "llamaServerPath":
            config.llamaServerPath = value == .null || value == "" ? nil : try text()
        case "macIntegrations":
            guard case .object(let switches) = value else { throw ToolError("Pass macIntegrations as an object.") }
            for (name, setting) in switches {
                guard let integration = MacIntegration(rawValue: name) else { throw ToolError("Unknown Mac integration: \(name).") }
                guard let enabled = setting.boolValue else { throw ToolError("\(name) takes true or false.") }
                config.macIntegrations[integration] = enabled
            }
        case "computerUse": try config.computerUse.update(value)
        case "speechModel": config.speechModel = try text()
        case "speechLanguage": config.speechLanguage = try text()
        case "vocabulary":
            guard let words = try? JSONDecoder().decode([SpeechVocabularyEntry].self, from: value.encoded()),
                words.allSatisfy({ !$0.term.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty })
            else { throw ToolError("vocabulary takes a list of words, each with a term and an optional soundsLike list.") }
            config.vocabulary = words
        case "talkKey", "dictationKey", "overlayKey", "suggestKey", "recordKey", "annotationKey":
            guard let shortcut = try? JSONDecoder().decode(TalkKey.self, from: value.encoded()) else {
                throw ToolError("\(key) needs a valid key or Modifiers with at least one modifier.")
            }
            guard !TalkKey.taken.contains(shortcut) else { throw ToolError("\(shortcut.symbols.joined()) already does something else in Hexpert.") }
            switch key {
            case "talkKey": config.talkKey = shortcut
            case "dictationKey": config.dictationKey = shortcut
            case "overlayKey": config.overlayKey = shortcut
            case "suggestKey": config.suggestKey = shortcut
            case "recordKey": config.recordKey = shortcut
            default: config.annotationKey = shortcut
            }
        case "talkMode":
            guard let mode = value.stringValue.flatMap(TalkMode.init(rawValue:)) else {
                throw ToolError("talkMode takes one of \(TalkMode.allCases.map(\.rawValue).joined(separator: ", ")).")
            }
            config.talkMode = mode
        case "dictationStyle":
            guard let style = value.stringValue.flatMap(DictationStyle.init(rawValue:)) else {
                throw ToolError("dictationStyle takes one of \(DictationStyle.allCases.map(\.rawValue).joined(separator: ", ")).")
            }
            config.dictationStyle = style
        case "microphone":
            config.microphone = value == .null || value == "" ? nil : try text()
        case "turnOffMicWhenIdle": config.turnOffMicWhenIdle = try flag()
        case "lowerOtherSound": config.lowerOtherSound = try flag()
        case "autoSleepListening": config.autoSleepListening = try flag()
        case "autoSleepSeconds":
            guard case .number(let raw) = value, raw.isFinite, raw.rounded() == raw,
                let seconds = Int(exactly: raw), OverlayConfig.autoSleepRange.contains(seconds)
            else {
                throw ToolError("autoSleepSeconds takes a whole number of seconds between \(OverlayConfig.autoSleepRange.lowerBound) and \(OverlayConfig.autoSleepRange.upperBound).")
            }
            config.autoSleepSeconds = seconds
        case "meetingsEnabled": config.meetingsEnabled = try flag()
        case "meetingReminders": config.meetingReminders = try flag()
        case "followHexMeetings": config.followHexMeetings = try flag()
        case "searchMeetings": config.searchMeetings = try flag()
        case "rememberWork": config.rememberWork = try flag()
        case "autoSuggest": config.autoSuggest = try flag()
        case "privateMode": config.privateMode = try flag()
        case "openAtLogin": config.openAtLogin = try flag()
        case "hideFromSharing": config.hideFromSharing = try flag()
        case "allSpaces": config.allSpaces = try flag()
        case "position":
            guard let position = value.stringValue.flatMap(OverlayPosition.init(rawValue:)) else {
                throw ToolError("position takes one of \(OverlayPosition.allCases.map(\.rawValue).joined(separator: ", ")).")
            }
            config.position = position
        default:
            throw ToolError("There's no setting \(key).")
        }
    }

    private func paths(_ arguments: JSONValue) throws -> [String] {
        let values = arguments["paths"]?.arrayValue ?? []
        let paths = values.compactMap(\.stringValue).filter { !$0.isEmpty }
        guard !paths.isEmpty, paths.count == values.count else { throw ToolError("Pass paths, a list of files or folders.") }
        return paths.map(resolve)
    }

    /// The absolute path, with ~ expanded and relative paths taken from the working directory.
    func resolve(_ path: String) -> String {
        URL(fileURLWithPath: (path as NSString).expandingTildeInPath, relativeTo: workingDirectory).absoluteURL.standardizedFileURL.path
    }

    /// Paths in the home folder start with ~, like the ones Settings adds.
    static func abbreviated(_ path: String) -> String {
        let home = FileManager.default.homeDirectoryForCurrentUser.standardizedFileURL.path
        return path.hasPrefix(home + "/") ? "~" + path.dropFirst(home.count) : path
    }

    func settings(_ config: OverlayConfig) async -> JSONValue {
        var knowledge: [JSONValue] = []
        for source in config.knowledge {
            let documents = await Knowledge.documents(at: source.path)
            knowledge.append([
                "path": .string(source.path), "enabled": .bool(source.enabled), "files": .number(Double(documents.count)),
                "tokens": .number(Double(documents.reduce(0) { $0 + $1.tokens })),
            ])
        }
        return [
            "name": .string(config.name),
            "about": .string(config.about),
            "facts": .string(config.facts),
            "preset": config.preset.map(JSONValue.string) ?? .null,
            "instructions": .string(config.instructions),
            "knowledge": .array(knowledge),
            "agents": .array(config.agents.map {
                [
                    "id": .string($0.id),
                    "name": .string($0.name),
                    "enabled": .bool($0.enabled),
                    "disabledModels": .array($0.disabledModels.map(JSONValue.string)),
                ]
            }),
            "assistant": config.assistant.map(JSONValue.string) ?? .null,
            "preferredAssistant": config.preferredAssistant.map(JSONValue.string) ?? .null,
            "localRouting": .bool(config.localRouting),
            "routingLog": .bool(config.routingLog),
            "routingAudio": .bool(config.routingAudio),
            "annotations": .bool(config.annotations),
            "repliesAvoidContent": .bool(config.repliesAvoidContent),
            "decisionModelPath": config.decisionModelPath.map(JSONValue.string) ?? .null,
            "llamaServerPath": config.llamaServerPath.map(JSONValue.string) ?? .null,
            "macIntegrations": .object(Dictionary(uniqueKeysWithValues: config.macIntegrations.map { ($0.key.rawValue, .bool($0.value)) })),
            "computerUse": [
                "enabled": .bool(config.computerUse.enabled),
                "autonomy": .string(config.computerUse.autonomy.rawValue),
                "allowedApps": .array(config.computerUse.allowedApps.map(JSONValue.string)),
                "allowInteraction": .bool(config.computerUse.allowInteraction),
                "showCursor": .bool(config.computerUse.showCursor),
                "model": config.computerUse.model.map(JSONValue.string) ?? .null,
                "effort": config.computerUse.effort.map(JSONValue.string) ?? .null,
                "fastMode": .bool(config.computerUse.fastMode),
            ],
            "speechModel": .string(config.speechModel),
            "speechLanguage": .string(config.speechLanguage),
            "vocabulary": .array(config.vocabulary.map {
                ["term": .string($0.term), "soundsLike": .array($0.soundsLike.map(JSONValue.string))]
            }),
            "talkKey": config.talkKey.json,
            "dictationKey": config.dictationKey.json,
            "overlayKey": config.overlayKey.json,
            "suggestKey": config.suggestKey.json,
            "recordKey": config.recordKey.json,
            "annotationKey": config.annotationKey.json,
            "talkMode": .string(config.talkMode.rawValue),
            "dictationStyle": .string(config.dictationStyle.rawValue),
            "microphone": config.microphone.map(JSONValue.string) ?? .null,
            "turnOffMicWhenIdle": .bool(config.turnOffMicWhenIdle),
            "lowerOtherSound": .bool(config.lowerOtherSound),
            "autoSleepListening": .bool(config.autoSleepListening),
            "autoSleepSeconds": .number(Double(config.autoSleepSeconds)),
            "meetingsEnabled": .bool(config.meetingsEnabled),
            "meetingReminders": .bool(config.meetingReminders),
            "followHexMeetings": .bool(config.followHexMeetings),
            "searchMeetings": .bool(config.searchMeetings),
            "rememberWork": .bool(config.rememberWork),
            "autoSuggest": .bool(config.autoSuggest),
            "privateMode": .bool(config.privateMode),
            "openAtLogin": .bool(config.openAtLogin),
            "hideFromSharing": .bool(config.hideFromSharing),
            "allSpaces": .bool(config.allSpaces),
            "position": .string(config.position.rawValue),
            "notes": .array(noteTitles().map(JSONValue.string)),
            "presets": .array(
                InstructionPreset.all.map { ["id": .string($0.id), "name": .string($0.name), "instructions": .string($0.instructions)] }),
        ]
    }

    /// A title as a file name: no slashes or colons, which macOS paths and Finder reserve.
    static func fileName(_ title: String) -> String {
        title.replacing(/[\/:]/, with: "-").trimmingCharacters(in: .whitespacesAndNewlines.union(["."]))
    }

    private func noteTitles() -> [String] {
        let files = (try? FileManager.default.contentsOfDirectory(atPath: store.notesFolder.path)) ?? []
        return files.filter { $0.hasSuffix(".md") }.map { String($0.dropLast(3)) }.sorted()
    }
}

private extension TalkKey {
    var json: JSONValue {
        ["key": .string(key), "modifiers": .array(modifiers.map { .string($0.rawValue) })]
    }
}
