import Foundation

public struct DecisionApp: Codable, Sendable, Equatable {
    public let id: String
    public let name: String
    public let running: Bool
    public let background: Bool
    public let aliases: [String]

    package static let hexpert = DecisionApp(id: Bundle.main.bundleIdentifier ?? "dev.donnes.hexpert", name: "Hexpert", running: true)

    public init(id: String, name: String, running: Bool, background: Bool = false, aliases: [String] = []) {
        self.id = id
        self.name = name
        self.running = running
        self.background = background
        self.aliases = aliases
    }

    public init(from decoder: any Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        id = try container.decode(String.self, forKey: .id)
        name = try container.decode(String.self, forKey: .name)
        running = try container.decode(Bool.self, forKey: .running)
        background = try container.decodeIfPresent(Bool.self, forKey: .background) ?? false
        aliases = try container.decodeIfPresent([String].self, forKey: .aliases) ?? []
    }

    var json: JSONValue {
        var obj: [String: JSONValue] = [
            "id": .string(id),
            "name": .string(name),
            "running": .bool(running),
            "background": .bool(background),
        ]
        if !aliases.isEmpty {
            obj["aliases"] = .array(aliases.map(JSONValue.string))
        }
        return .object(obj)
    }
}

public struct DecisionControl: Codable, Sendable, Equatable {
    public let index: Int
    public let label: String
    public let role: String

    public init(index: Int, label: String, role: String) {
        self.index = index
        self.label = label
        self.role = role
    }

    var json: JSONValue {
        [
            "index": .number(Double(index)),
            "label": .string(label),
            "role": .string(role),
        ]
    }
}

public enum LocalStep: Sendable, Equatable {
    case openApp(id: String, name: String)
    case hotkey(key: String, modifiers: [String], label: String)
    case clickControl(target: String)
    case typeText(target: String?, text: String, submit: Bool)
    case scroll(direction: String)

    public var descriptionText: String {
        switch self {
        case .openApp(_, let name): "Opened \(name)"
        case .hotkey(let key, let modifiers, let label):
            label.isEmpty ? "Pressed \((modifiers + [key]).joined(separator: "+"))" : label
        case .clickControl(let target): "Clicked “\(target)”"
        case .typeText(_, let text, let submit): "\(submit ? "Sent" : "Typed") “\(text)”"
        case .scroll(let direction): "Scrolled \(direction)"
        }
    }

    static func parse(_ value: JSONValue) -> LocalStep? {
        switch value["step"]?.stringValue {
        case "open_app":
            guard let id = value["appId"]?.stringValue, !id.isEmpty, let name = value["appName"]?.stringValue, !name.isEmpty else { return nil }
            return .openApp(id: id, name: name)
        case "hotkey":
            guard let key = value["key"]?.stringValue, !key.isEmpty else { return nil }
            guard let raw = value["modifiers"]?.arrayValue else { return nil }
            let modifiers = raw.compactMap(\.stringValue)
            guard raw.count == modifiers.count else { return nil }
            let label = value["label"]?.stringValue ?? ""
            return .hotkey(key: key, modifiers: modifiers, label: label)
        case "click_control":
            guard let target = value["target"]?.stringValue, !target.isEmpty else { return nil }
            return .clickControl(target: target)
        case "type_text":
            guard let text = value["text"]?.stringValue, !text.isEmpty, let submit = value["submit"]?.boolValue,
                value["target"] == nil || value["target"]?.stringValue?.isEmpty == false else { return nil }
            return .typeText(
                target: value["target"]?.stringValue,
                text: text,
                submit: submit)
        case "scroll":
            guard let direction = value["direction"]?.stringValue, ["up", "down", "left", "right"].contains(direction) else { return nil }
            return .scroll(direction: direction)
        default:
            return nil
        }
    }
}

/// A playback or volume command, like "skip this song" or "volume to 30".
public struct MediaRequest: Sendable, Equatable {
    public enum Command: Sendable, Equatable {
        case next, previous, play, pause, mute, unmute
        /// Percentage points up or down.
        case changeVolume(Int)
        /// Percent.
        case setVolume(Int)
    }

    public let command: Command
    /// The player named, when one was.
    public let appID: String?
    public let appName: String?
    /// The speaker also asked to open the player.
    public let opens: Bool
    /// Words like "next" may be meant for someone in the room, so they only count while something plays.
    public let isVague: Bool

    init?(_ value: JSONValue) {
        let amount: Int? = if case .number(let number) = value["amount"] { Int(exactly: number) } else { nil }
        switch (value["command"]?.stringValue, amount) {
        case ("next", _): command = .next
        case ("previous", _): command = .previous
        case ("play", _): command = .play
        case ("pause", _): command = .pause
        case ("mute", _): command = .mute
        case ("unmute", _): command = .unmute
        case ("change_volume", let points?) where (-100...100).contains(points): command = .changeVolume(points)
        case ("set_volume", let percent?) where (0...100).contains(percent): command = .setVolume(percent)
        default: return nil
        }
        appID = value["appId"]?.stringValue
        appName = value["appName"]?.stringValue
        opens = value["opens"] == true
        isVague = value["vague"] == true
    }
}

public enum LocalDecision: Sendable, Equatable {
    case integration(LocalIntegration)
    case desktopBatch(DesktopPlan)
    case plan(localTask: [LocalStep], cloudTask: String?)
    case openApp(id: String, name: String)
    case openInApp(id: String, name: String, target: String)
    case clickControl(target: String)
    case scrollWindow(appID: String?, appName: String?, direction: String)
    case typeInApp(appID: String?, appName: String?, target: String?, text: String, submit: Bool)
    case quitApp(id: String, name: String, force: Bool)
    case confirmApp(AppConfirmation)
    case openURL(URL, site: String, query: String)
    case media(MediaRequest)
    case startRecording
    case stopRecording
    case startAnnotation
    case stopAnnotation
    /// Hand the latest annotation to an app, pressing Return only when they said to send it.
    case sendAnnotation(appID: String, appName: String, submit: Bool)
    case stopAction
    case stopListening
    /// Keep running but take no notice of speech until the user returns, after carrying out `first`.
    case standby(first: String?)
    /// Type what the speaker says next into the focused text box, after switching to the app when one is named.
    /// `rest` holds words said in the same breath.
    case dictate(appID: String?, appName: String?, rest: String?)
    /// Drop what the speaker asked, then carry out `rest` when they asked for something else instead.
    case scratch(rest: String?)
    /// Answer the speaker right away with this text.
    case reply(String)
    case ignore
    case delegate
}

/// What to do with one phrase heard while dictating.
public struct DictationCommand: Sendable, Equatable {
    /// The phrase joined to what came before and written in the user's style, ready to insert.
    public let text: String
    /// The same words as they were spoken, which the next phrase needs as its `previous`.
    public let spoken: String
    public let finish: Bool
    /// A command for Hexpert, to run once dictation ends.
    public let route: String?
    package enum Scratch: String, Sendable { case last, all }
    /// Dictated text to erase first. `text` then holds the words that follow, not yet joined.
    package var scratch: Scratch?

    /// The phrase as words to type, for when the helper can't read it.
    public static func plain(_ text: String, after previous: String?) -> Self {
        let joined = previous?.isEmpty == false ? " " + text : text
        return Self(text: joined, spoken: joined, finish: false, route: nil)
    }
}

public struct ControlPickResult: Sendable, Equatable {
    public let index: Int?
    public let label: String?
    public let source: String
    public let confidence: Double
    public let latencyMs: Double

    public static let none = ControlPickResult(index: nil, label: nil, source: "fallback", confidence: 0, latencyMs: 0)

    public init(index: Int?, label: String?, source: String, confidence: Double, latencyMs: Double) {
        self.index = index
        self.label = label
        self.source = source
        self.confidence = confidence
        self.latencyMs = latencyMs
    }

    static func parse(_ result: JSONValue) -> ControlPickResult {
        let source = result["source"]?.stringValue ?? "fallback"
        let confidence: Double = if case .number(let n) = result["confidence"] { n } else { 0 }
        let latencyMs: Double = if case .number(let n) = result["latencyMs"] { n } else { 0 }
        let index: Int? = if case .number(let n) = result["elementIndex"] { Int(exactly: n) } else { nil }
        let label = result["label"]?.stringValue
        return ControlPickResult(index: index, label: label, source: source, confidence: confidence, latencyMs: latencyMs)
    }
}

public struct SpeculationHint: Sendable, Equatable {
    public let appID: String?
    public let appName: String?
    public let needsDesktop: Bool

    public static let empty = Self(appID: nil, appName: nil, needsDesktop: false)

    public static func parse(_ result: JSONValue) -> Self {
        Self(
            appID: result["appId"]?.stringValue,
            appName: result["appName"]?.stringValue,
            needsDesktop: result["needsDesktop"]?.boolValue == true
        )
    }
}

public struct DecisionResult: Sendable, Equatable {
    public let decision: LocalDecision
    public let source: String
    public let confidence: Double
    public let latencyMs: Double
    /// The request drops the running task ("wait, never mind, open Safari") instead of adding to it.
    public let interrupts: Bool
    package let connector: Bool
    /// Silence to wait for before acting, because the speaker trailed off or is explaining something long.
    package var wait: Duration? {
        if case .number(let seconds) = raw["waitSeconds"] { .seconds(seconds) } else { nil }
    }
    /// A long request to pass on after the wait, though the model wasn't sure it was for Hexpert.
    package var thenDelegates: Bool { raw["thenDelegate"] == true }
    /// The decision is about the newest phrase alone, not the earlier speech it was joined to.
    package var latestOnly: Bool { raw["latestOnly"] == true }
    /// The speaker only said "again".
    package var repeats: Bool { raw["repeats"] == true }
    /// Running it twice does nothing the user would need to undo.
    package var isRepeatable: Bool {
        if case .media(let request) = decision {
            return switch request.command {
            case .next, .previous, .changeVolume: true
            default: false
            }
        }
        guard let (steps, cloudTask) = decision.workflow, cloudTask == nil else { return false }
        return steps.contains { if case .scroll = $0 { true } else { false } } && steps.allSatisfy {
            switch $0 {
            case .scroll, .openApp: true
            default: false
            }
        }
    }
    package var afterCurrent: Bool { !interrupts && raw["afterCurrent"] == true }
    /// The app the request starts by opening, which doesn't wait for the assistant.
    package var opensApp: DecisionApp? {
        guard decision == .delegate, !connector, let id = raw["opensApp"]?["id"]?.stringValue else { return nil }
        return DecisionApp(id: id, name: raw["opensApp"]?["name"]?.stringValue ?? id, running: false)
    }
    package var windowTarget: String? { decision == .delegate && !connector && !interrupts ? raw["windowTarget"]?.stringValue : nil }
    package struct DesktopRequest: Equatable, Sendable {
        package enum Expectation { case interaction, draft }
        package let contextWindow: String?
        package let focusWindow: Bool
        package let destination: String?
        package let expected: Expectation?

        package var needsDesktop: Bool { focusWindow || expected != nil }

        package var afterClarification: Self? {
            guard let expected else { return nil }
            return Self(contextWindow: nil, focusWindow: false, destination: destination, expected: expected)
        }
    }
    package var desktopRequest: DesktopRequest? {
        guard decision == .delegate, !connector else { return nil }
        let context = raw["contextWindow"]?.stringValue
        let input = raw["expectsInput"] == true
        guard input || context != nil else { return nil }
        return DesktopRequest(contextWindow: context, focusWindow: !interrupts && raw["focusWindow"] == true,
                              destination: input ? raw["destination"]?.stringValue : nil,
                              expected: input ? (raw["expectsDraft"] == true ? .draft : .interaction) : nil)
    }
    /// The `decide` params sent to the helper, so the request can be replayed.
    public let request: JSONValue
    /// The helper's result as it arrived, or a fallback object with an `error` when the helper didn't answer.
    public let raw: JSONValue

    public static let delegateFallback = DecisionResult(decision: .delegate, source: "fallback", confidence: 0, latencyMs: 0)

    public init(
        decision: LocalDecision, source: String, confidence: Double, latencyMs: Double, interrupts: Bool = false, connector: Bool = false,
        request: JSONValue = .null, raw: JSONValue = .null
    ) {
        self.decision = decision
        self.source = source
        self.confidence = confidence
        self.latencyMs = latencyMs
        self.interrupts = interrupts
        self.connector = connector
        self.request = request
        self.raw = raw
    }

    static func parse(_ result: JSONValue, request: JSONValue = .null) -> DecisionResult {
        let source = result["source"]?.stringValue ?? "fallback"
        let confidence: Double = if case .number(let n) = result["confidence"] { n } else { 0 }
        let latencyMs: Double = if case .number(let n) = result["latencyMs"] { n } else { 0 }
        let decision: LocalDecision =
            switch result["action"]?.stringValue {
            case "integration":
                if let action = LocalIntegration(result, source: source) { .integration(action) } else { .delegate }
            case "desktop_batch":
                if source == "systemone", (0.8...1).contains(confidence), let plan = DesktopPlan(result) {
                    .desktopBatch(plan)
                } else { .delegate }
            case "plan":
                if let rawSteps = result["localTask"]?.arrayValue,
                    case let parsed = rawSteps.compactMap(LocalStep.parse),
                    !parsed.isEmpty, parsed.count == rawSteps.count
                {
                    .plan(localTask: parsed, cloudTask: result["cloudTask"]?.stringValue)
                } else { .delegate }
            case "open_app":
                if let id = result["appId"]?.stringValue, let name = result["appName"]?.stringValue {
                    .openApp(id: id, name: name)
                } else { .delegate }
            case "open_in_app":
                if let id = result["appId"]?.stringValue, let name = result["appName"]?.stringValue,
                    let target = result["target"]?.stringValue, !target.isEmpty
                {
                    .openInApp(id: id, name: name, target: target)
                } else { .delegate }
            case "click_control":
                if let target = result["target"]?.stringValue, !target.isEmpty {
                    .clickControl(target: target)
                } else { .delegate }
            case "scroll_window":
                if let direction = result["direction"]?.stringValue, ["up", "down", "left", "right"].contains(direction) {
                    .scrollWindow(appID: result["appId"]?.stringValue, appName: result["appName"]?.stringValue, direction: direction)
                } else { .delegate }
            case "type_in_app":
                if let text = result["text"]?.stringValue, !text.isEmpty, let submit = result["submit"]?.boolValue,
                    result["target"] == nil || result["target"]?.stringValue?.isEmpty == false,
                    result["appId"] == nil || result["appId"]?.stringValue?.isEmpty == false
                {
                    .typeInApp(
                        appID: result["appId"]?.stringValue, appName: result["appName"]?.stringValue,
                        target: result["target"]?.stringValue, text: text,
                        submit: submit)
                } else { .delegate }
            case "quit_app":
                if let id = result["appId"]?.stringValue, let name = result["appName"]?.stringValue {
                    .quitApp(id: id, name: name, force: result["force"]?.boolValue == true)
                } else { .delegate }
            case "confirm_app":
                if let intentRaw = result["intent"]?.stringValue,
                    let intent = AppConfirmation.Intent(rawValue: intentRaw),
                    let spoken = result["spoken"]?.stringValue, !spoken.isEmpty,
                    let rawCandidates = result["candidates"]?.arrayValue,
                    case let candidates = rawCandidates.compactMap({ item -> DecisionApp? in
                        guard let id = item["id"]?.stringValue, !id.isEmpty,
                            let name = item["name"]?.stringValue, !name.isEmpty
                        else { return nil }
                        return DecisionApp(
                            id: id, name: name,
                            running: item["running"]?.boolValue == true,
                            background: item["background"]?.boolValue == true)
                    }),
                    !candidates.isEmpty
                {
                    .confirmApp(AppConfirmation(
                        intent: intent, force: result["force"]?.boolValue == true,
                        spoken: spoken, candidates: candidates))
                } else { .delegate }
            case "open_url":
                if let raw = result["url"]?.stringValue, let url = URL(string: raw), url.scheme == "https",
                    let site = result["site"]?.stringValue, let query = result["query"]?.stringValue
                {
                    .openURL(url, site: site, query: query)
                } else { .delegate }
            case "media":
                if let request = MediaRequest(result) { .media(request) } else { .delegate }
            case "start_recording": .startRecording
            case "stop_recording": .stopRecording
            case "start_annotation": .startAnnotation
            case "stop_annotation": .stopAnnotation
            case "send_annotation":
                if let id = result["appId"]?.stringValue, let name = result["appName"]?.stringValue {
                    .sendAnnotation(appID: id, appName: name, submit: result["submit"] == true)
                } else { .delegate }
            case "stop_action": .stopAction
            case "stop_listening": .stopListening
            case "standby": .standby(first: result["first"]?.stringValue)
            case "dictate": .dictate(
                appID: result["appId"]?.stringValue, appName: result["appName"]?.stringValue, rest: result["rest"]?.stringValue)
            case "scratch": .scratch(rest: result["rest"]?.stringValue)
            case "reply":
                if let text = result["text"]?.stringValue, !text.isEmpty { .reply(text) } else { .delegate }
            case "quit_hexpert": .confirmApp(.quitHexpert)
            case "ignore": .ignore
            default: .delegate
            }
        return DecisionResult(
            decision: decision, source: source, confidence: confidence, latencyMs: latencyMs,
            interrupts: result["interrupts"] == .bool(true), connector: decision == .delegate && result["connector"] == true,
            request: request, raw: result)
    }
}

/// Drives the bundled Rust `hexpert-decide` helper over newline-delimited JSON-RPC on stdio.
/// Exits cleanly when stdin closes, and always falls back to `.delegate` on timeout or error.
public actor DecisionEngine {
    private let process: Process
    private let input: FileHandle
    private let output: FileHandle
    private var nextID = 1
    private var pending: [Int: CheckedContinuation<JSONValue, any Error>] = [:]
    private var stopped = false

    public init(executable: URL) throws {
        let process = Process()
        process.executableURL = executable
        let stdin = Pipe()
        let stdout = Pipe()
        process.standardInput = stdin
        process.standardOutput = stdout
        process.standardError = FileHandle.nullDevice
        try process.run()
        self.process = process
        self.input = stdin.fileHandleForWriting
        self.output = stdout.fileHandleForReading
        Task { await self.readLoop() }
    }

    public func configure(llamaServerPath: String?, modelPath: String?, extractorModelPath: String? = nil) async throws -> Bool {
        let result = try await request("configure", [
            "llamaServerPath": llamaServerPath.map(JSONValue.string) ?? .null,
            "modelPath": modelPath.map(JSONValue.string) ?? .null,
            "extractorModelPath": extractorModelPath.map(JSONValue.string) ?? .null,
        ], timeout: .seconds(65))
        return result["modelReady"]?.boolValue == true
    }

    /// Whether something said during an annotation ends it.
    package func stopsAnnotation(_ text: String) async -> Bool {
        guard !stopped, let result = try? await request("decide", ["text": .string(text), "annotating": true], timeout: .seconds(1)) else { return false }
        return DecisionResult.parse(result).decision == .stopAnnotation
    }

    public func decide(
        text: String,
        apps: [DecisionApp],
        focusedApp: String? = nil,
        windowTitle: String? = nil,
        screenText: String? = nil,
        computerUseAllowed: Bool = false,
        allowLocalBatch: Bool = false,
        recordingActive: Bool,
        meetingsEnabled: Bool,
        continuousMode: Bool = false,
        assistantBusy: Bool = false,
        recentAssistantReply: Bool = false,
        inConversation: Bool = false,
        lastExchange: (request: String, reply: String?)? = nil,
        awaitingAnswer: Bool = false,
        addressed: Bool = false,
        latest: String? = nil,
        settled: Bool = false,
        annotationReady: Bool = false,
        macIntegrations: [MacIntegration: Bool] = [:],
        matchesWindow: (@Sendable (String) async -> Bool)? = nil
    ) async -> DecisionResult {
        let timeout: Duration = text.count > 2_000 ? .seconds(8) : .seconds(3)
        guard !stopped else { return .delegateFallback }
        var paramsDict: [String: JSONValue] = [
            "text": .string(text),
            "apps": .array(apps.map(\.json)),
            "focusedApp": focusedApp.map(JSONValue.string) ?? .null,
            "computerUseAllowed": .bool(computerUseAllowed),
            "batchApps": allowLocalBatch && computerUseAllowed ? DesktopPlan.capabilities(in: apps) : [],
            "recordingActive": .bool(recordingActive),
            "meetingsEnabled": .bool(meetingsEnabled),
            "continuousMode": .bool(continuousMode),
            "assistantBusy": .bool(assistantBusy),
            "recentAssistantReply": .bool(recentAssistantReply),
            "inConversation": .bool(inConversation),
            "awaitingAnswer": .bool(awaitingAnswer),
            "addressed": .bool(addressed),
            "annotations": true,
            "annotationReady": .bool(annotationReady),
            "macIntegrations": .array(MacIntegration.allCases.filter { macIntegrations[$0] == true }.map { .string($0.rawValue) }),
        ]
        if inConversation, let lastExchange {
            paramsDict["lastRequest"] = .string(String(lastExchange.request.prefix(200)))
            paramsDict["lastReply"] = lastExchange.reply.map { .string(String($0.prefix(200))) }
        }
        if let latest { paramsDict["latest"] = .string(latest) }
        if settled { paramsDict["settled"] = true }
        if let windowTitle, !windowTitle.isEmpty {
            paramsDict["windowTitle"] = .string(String(windowTitle.prefix(160)))
        }
        if let screenText, !screenText.isEmpty {
            paramsDict["screenText"] = .string(String(screenText.prefix(600)))
        }
        if matchesWindow != nil { paramsDict["checkWindow"] = true }
        var params: JSONValue = .object(paramsDict)
        do {
            let first = DecisionResult.parse(try await request("decide", params, timeout: timeout), request: params)
            guard first.source == "window", let target = first.windowTarget, let matchesWindow,
                await !matchesWindow(target) else { return first }
            try Task.checkCancellation()
            paramsDict["checkWindow"] = nil
            params = .object(paramsDict)
            return DecisionResult.parse(try await request("decide", params, timeout: timeout), request: params)
        } catch {
            let reason = Task.isCancelled ? "Dropped because more speech or another request came first." : error.localizedDescription
            var raw: [String: JSONValue] = ["action": "delegate", "source": "fallback", "confidence": 0, "latencyMs": 0, "error": .string(reason)]
            // Nothing judged whether the speaker is done, so words that stop mid-thought still wait for the rest.
            if continuousMode, !settled, let wait = SpeechEnding(text).unsureWait { raw["waitSeconds"] = .number(wait) }
            return DecisionResult(
                decision: .delegate, source: "fallback", confidence: 0, latencyMs: 0, request: params, raw: .object(raw))
        }
    }

    public enum AppMatch: Sendable, Equatable {
        case app(id: String)
        case ambiguous([String])
        case none
    }

    /// Finds the app a spoken or typed name means, by partial name or closest match.
    public func resolveApp(_ query: String, apps: [DecisionApp], timeout: Duration = .milliseconds(500)) async -> AppMatch {
        guard !stopped, let result = try? await request(
            "resolve_app", ["query": .string(query), "apps": .array(apps.map(\.json))], timeout: timeout)
        else { return .none }
        if let id = result["appId"]?.stringValue { return .app(id: id) }
        let names = (result["candidates"]?.arrayValue ?? []).compactMap { $0["appName"]?.stringValue }
        return names.count > 1 ? .ambiguous(names) : .none
    }

    public func pickControl(
        query: String,
        controls: [DecisionControl],
        rulesOnly: Bool = false,
        timeout: Duration = .milliseconds(1500)
    ) async -> ControlPickResult {
        guard !stopped, !controls.isEmpty else { return .none }
        do {
            let result = try await request("pick_control", [
                "query": .string(query),
                "controls": .array(controls.map(\.json)),
                "rulesOnly": .bool(rulesOnly),
            ], timeout: timeout)
            return ControlPickResult.parse(result)
        } catch {
            return .none
        }
    }

    /// The part of a phrase heard on a call that names Hexpert or is clearly for it, or nil when people are talking to each other. `open`
    /// means the speaker isn't done, so the next phrase `continues` it. While `answering` a question only the name counts.
    public func addressed(_ text: String, continues: Bool, answering: Bool = false) async -> (text: String, open: Bool)? {
        guard !stopped,
            let result = try? await request("on_call", ["text": .string(text), "continues": .bool(continues), "answering": .bool(answering)], timeout: .seconds(3)),
            let speech = result["text"]?.stringValue
        else { return nil }
        return (speech, result["open"] == true)
    }

    /// What the user asked as they came back from standby, empty when they only came back, or nil for any other speech.
    public func returned(_ text: String, onCall: Bool = false) async -> String? {
        guard !stopped else { return nil }
        return try? await request("returned", ["text": .string(text), "onCall": .bool(onCall)], timeout: .seconds(3))["text"]?.stringValue
    }

    /// Without the helper every phrase is plain text, and dictation ends only by the stop gesture or a pause.
    public func dictation(_ text: String, previous: String?, style: DictationStyle, language: String) async -> DictationCommand {
        var params: [String: JSONValue] = ["text": .string(text), "style": .string(style.rawValue), "language": .string(language)]
        if let previous { params["previous"] = .string(previous) }
        guard !stopped, let result = try? await request("dictation", .object(params), timeout: .milliseconds(500)),
            let joined = result["text"]?.stringValue
        else { return .plain(text, after: previous) }
        return DictationCommand(
            text: joined, spoken: result["spoken"]?.stringValue ?? joined, finish: result["finish"] == true, route: result["command"]?.stringValue,
            scratch: result["scratch"]?.stringValue.flatMap(DictationCommand.Scratch.init))
    }

    /// A whole dictation in the user's style, or as it was heard when the helper can't write it.
    public func styled(_ text: String, as style: DictationStyle, language: String) async -> String {
        let params: JSONValue = ["text": .string(text), "style": .string(style.rawValue), "language": .string(language)]
        guard !stopped, let result = try? await request("style", params, timeout: .milliseconds(500)) else { return text }
        return result["text"]?.stringValue ?? text
    }

    public func speculate(
        text: String,
        apps: [DecisionApp],
        computerUseAllowed: Bool,
        allowLocalBatch: Bool = false,
        timeout: Duration = .milliseconds(250)
    ) async -> SpeculationHint {
        guard !stopped, !text.isEmpty else { return .empty }
        do {
            let result = try await request("speculate", [
                "text": .string(text),
                "apps": .array(apps.map(\.json)),
                "computerUseAllowed": .bool(computerUseAllowed),
                "batchApps": allowLocalBatch && computerUseAllowed ? DesktopPlan.capabilities(in: apps) : [],
            ], timeout: timeout)
            return SpeculationHint.parse(result)
        } catch {
            return .empty
        }
    }

    func workflow(_ params: JSONValue) async throws -> JSONValue {
        do {
            return try await request("workflow", params, timeout: .seconds(3))
        } catch {
            try Task.checkCancellation()
            throw ToolError("The local workflow stopped. Check the window before trying again.")
        }
    }

    public func stop() {
        guard !stopped else { return }
        stopped = true
        for (_, continuation) in pending {
            continuation.resume(throwing: CancellationError())
        }
        pending.removeAll()
        try? input.close()
        if process.isRunning { process.terminate() }
    }

    private func request(_ method: String, _ params: JSONValue, timeout: Duration) async throws -> JSONValue {
        guard !stopped else { throw CancellationError() }
        let id = nextID
        nextID += 1
        let timer = Task {
            try? await Task.sleep(for: timeout)
            guard !Task.isCancelled else { return }
            self.takeBack(id, HexEngineError(message: "The helper didn’t answer."))
        }
        defer { timer.cancel() }
        return try await withTaskCancellationHandler {
            try await withCheckedThrowingContinuation { continuation in
                pending[id] = continuation
                do {
                    var data = try JSONValue.object([
                        "id": .number(Double(id)),
                        "method": .string(method),
                        "params": params,
                    ]).encoded()
                    data.append(0x0A)
                    try input.write(contentsOf: data)
                } catch {
                    pending.removeValue(forKey: id)
                    continuation.resume(throwing: error)
                }
            }
        } onCancel: {
            Task { await self.takeBack(id) }
        }
    }

    /// The helper answers one question at a time, so one nobody waits for anymore would hold up the next.
    private func takeBack(_ id: Int, _ error: any Error = CancellationError()) {
        guard pending[id] != nil else { return }
        failRequest(id, error)
        guard var data = try? JSONValue.object(["method": "cancel", "params": ["id": .number(Double(id))]]).encoded() else { return }
        data.append(0x0A)
        try? input.write(contentsOf: data)
    }

    private func failRequest(_ id: Int, _ error: any Error = CancellationError()) {
        pending.removeValue(forKey: id)?.resume(throwing: error)
    }

    private func readLoop() async {
        // FileHandle.bytes holds pipe output back until its buffer fills, so read via readabilityHandler.
        let chunks = AsyncStream<Data> { continuation in
            output.readabilityHandler = { handle in
                let data = handle.availableData
                if data.isEmpty {
                    handle.readabilityHandler = nil
                    continuation.finish()
                } else {
                    continuation.yield(data)
                }
            }
        }
        var buffer = Data()
        for await chunk in chunks {
            buffer.append(chunk)
            while let newline = buffer.firstIndex(of: 0x0A) {
                receive(Data(buffer[buffer.startIndex..<newline]))
                buffer.removeSubrange(buffer.startIndex...newline)
            }
        }
        stop()
    }

    private func receive(_ data: Data) {
        guard let message = try? JSONValue.decode(data),
            case .number(let number)? = message["id"],
            let id = Int(exactly: number),
            let continuation = pending.removeValue(forKey: id)
        else { return }
        if let error = message["error"]?["message"]?.stringValue {
            continuation.resume(throwing: HexEngineError(message: error))
        } else {
            continuation.resume(returning: message["result"] ?? .null)
        }
    }
}
