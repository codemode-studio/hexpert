import Foundation

enum SetupGoal: String, CaseIterable {
    case dictation, software, creative, office, research, meetings

    static let toolDescription = "Plan setup for one or more goals using the user's current settings. Returns checks to perform, without changing settings, installing software or contacting services."

    static let schema: JSONValue = [
        "type": "object", "additionalProperties": false, "required": ["goals"],
        "properties": ["goals": [
            "type": "array", "minItems": 1, "uniqueItems": true,
            "items": ["type": "string", "enum": .array(allCases.map { .string($0.rawValue) })],
        ]],
    ]

    private func check(in config: OverlayConfig) -> String {
        switch self {
        case .dictation:
            let shortcut = config.dictationKey.symbols.joined()
            let tryIt = config.talkMode == .hold ? "Hold \(shortcut) while speaking." : "Press \(shortcut) once to start and again to stop."
            return "Check the speech model and microphone in Settings → Speech. In a blank document, try dictation. \(tryIt) Accessibility enables insertion. Dictation works offline without a provider or Computer Use."
        case .software:
            return "Ask which coding environment and project to use. Check its MCP connection in the chosen provider by listing projects. Confirm the project and scope before starting a thread or editing code."
        case .creative:
            return "Ask which editor or media service to connect. Verify the editor version and its supported integration. Review the connector source and requested permissions before installation. First read the active scene or list voices without changing anything."
        case .office:
            return "Use enabled Mac integrations where applicable. For other work apps, check account and workspace access with a read-only lookup. Preview the document change or recipient and message before applying it."
        case .research:
            return config.localRouting
                ? "Check the on-device decision model in Settings → Assistant. Try a site search. For comparisons, check that the provider has a connected search tool and confirm the region and currency. Stop before checkout."
                : "Local routing is off in Settings → Assistant. For online research, check the provider's search connection and confirm the region and currency. Stop before checkout."
        case .meetings:
            return config.meetingsEnabled
                ? "Check the microphone in Settings → Speech and verify system audio permission. Review enabled providers and shared knowledge before recording. Never start a recording to test setup."
                : "Meetings are off. Review Settings → Meetings, the enabled providers and what will be shared before enabling them."
        }
    }

    static func plan(_ arguments: JSONValue, config: OverlayConfig) throws -> JSONValue {
        guard let values = arguments["goals"]?.arrayValue, !values.isEmpty, values.count <= allCases.count else {
            throw ToolError("Choose at least one setup goal.")
        }
        var checks: [String: JSONValue] = [:]
        for value in values {
            guard let raw = value.stringValue, let goal = Self(rawValue: raw), checks[raw] == nil else {
                throw ToolError("Choose each supported setup goal only once.")
            }
            checks[raw] = .string(goal.check(in: config))
        }
        var result: [String: JSONValue] = ["checks": .object(checks)]
        if checks[dictation.rawValue] != nil {
            result["selectedSpeechModel"] = .string(config.speechModel)
            result["talkMode"] = .string(config.talkMode.rawValue)
            result["dictationShortcut"] = .string(config.dictationKey.symbols.joined())
        }
        if values.contains(where: { $0 != .string(dictation.rawValue) }) {
            result["enabledProviders"] = .array(config.agents.filter(\.enabled).map { .string($0.name) })
            result["providerCheck"] = .string(config.assistantAgent.map {
                "Settings currently select \($0.name). Verify sign-in and each required connection separately. Ask before connecting another account."
            } ?? "No provider is enabled. Ask which service the user prefers, then guide them through Settings → Providers and sign-in.")
        }
        if checks[office.rawValue] != nil {
            result["enabledIntegrations"] = .array(MacIntegration.allCases.filter { config.macIntegrations[$0] == true }.map { .string($0.name) })
        }
        if [software, creative, office].contains(where: { checks[$0.rawValue] != nil }) {
            let control = config.computerUse
            result["computerUse"] = .string(control.enabled ? control.autonomy.rawValue : "off")
            result["interactionEnabled"] = .bool(control.hasAccess && control.allowInteraction && config.setupComplete)
        }
        return .object(result)
    }
}
