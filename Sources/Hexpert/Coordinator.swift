import AppKit
import AVFoundation
import Foundation
import HexpertCore
import Observation
import ServiceManagement
import os

enum AgentState: Equatable {
    case off
    case starting
    case ready
    case failed(String)
}

enum Answer: Equatable {
    case waiting
    case streaming(String)
    case done(String)
    case unconfirmed(ComputerUse.Issue, String)
    case abstained
    case failed(String)
    case stopped(String)

    var completed: Bool {
        if case .done = self { return true }
        return false
    }
}

/// One request and every provider's answer to it.
struct Card: Identifiable {
    let id = UUID()
    let meeting: String
    let request: Request
    var answers: [String: Answer]
    var voice: HistoryEvent.Attempt.Speech?
    var privateMode = false
    /// Hexpert spoke up on its own, so the user may be away or in the middle of something.
    var unprompted = false
    var desktopRequest: DecisionResult.DesktopRequest?
    /// The request only asks to open or switch to something.
    var navigates = false
    /// Habits the assistant saved while answering.
    var learned: [String] = []
    /// Providers in the order their first words arrived.
    var arrived: [String] = []
    var latency: [String: Duration] = [:]
    var channels: [String: [ToolChannel]] = [:]
}

enum EngineState: Equatable {
    case off
    case starting
    case downloading(Double)
    case loading
    case ready
    case failed(String)
}

enum DecisionModelState: Equatable {
    case notInstalled
    case downloading(stage: String, fraction: Double)
    case verifying(stage: String)
    case loading
    case ready
    case failed(String)
}

enum SpeechAction: CaseIterable {
    case assistant, dictation

    var shortcut: WritableKeyPath<OverlayConfig, TalkKey> {
        switch self {
        case .assistant: \.talkKey
        case .dictation: \.dictationKey
        }
    }

    var title: String { self == .assistant ? "Talk to Hexpert" : "Dictate Text" }
    var stopTitle: String { self == .assistant ? "Stop Listening" : "Stop Dictating" }
}

enum SpeechState: Equatable {
    case idle, listening(SpeechAction), transcribing(SpeechAction)
}

enum ContinuousVoiceState: Equatable {
    case off, idle, speaking, transcribing
}

struct SpeechIssue {
    let message: String
    var text: String?
    var copied = false
}

enum RecordingPhase {
    case idle, starting, recording, finishing

    var action: String {
        switch self {
        case .idle: "Start Recording"
        case .starting: "Starting…"
        case .recording: "Stop Recording"
        case .finishing: "Saving…"
        }
    }
}

struct Approval: Identifiable {
    let id = UUID()
    let request: ApprovalRequest
    let assistantRequest: UUID?
    let shownAt = ContinuousClock.now
    /// The agent stopped waiting; approving later tells it to go ahead.
    var deferred = false
}

enum ProbeResult: Equatable {
    case running
    case answered(Duration)
    case failed(String)
}

@Observable
@MainActor final class Coordinator: Approver {
    private(set) var config: OverlayConfig
    private(set) var hasRoutingLog = FileManager.default.fileExists(atPath: ConfigFile.routing.path)
    var settingsPage: SettingsPage? = .general
    private(set) var meeting: HexMeeting?
    private(set) var recordingPhase = RecordingPhase.idle
    /// Continuous listening also hears a call, so only speech that names Hexpert counts.
    private(set) var onCall = false
    /// Listening continues only for the user's return. Everything else said is dropped.
    private(set) var onStandby = false
    /// When standby last ended. Speech that began before then was never for Hexpert.
    @ObservationIgnored private var returnedAt: ContinuousClock.Instant?
    private(set) var recordingIssue: String?
    private(set) var upcoming: UpcomingMeeting?
    private(set) var calendarIssue: String?
    private(set) var agentStates: [String: AgentState] = [:]
    private(set) var engineState = EngineState.off
    private(set) var decisionModelState = DecisionModelState.notInstalled
    /// The speech models Hex's engine offers, once it has started.
    private(set) var speechModels: [HexEngine.Model] = []

    var speechModelName: String {
        if let model = speechModels.first(where: { $0.id == config.speechModel }) { return model.name }
        return config.speechModel == HexEngine.defaultModel ? "Parakeet v3" : config.speechModel
    }
    private(set) var assistantState = AgentState.off
    private static let limitCooldown: TimeInterval = 600
    /// How long a provider gets to open before a backup starts beside it. Most open within five seconds.
    private static let headStart = Duration.seconds(10)
    private var limitedProviders: [String: Date] = [:]
    private var startupFailure: (any Error)?
    private var activeLimitedProviders: Set<String> {
        let now = Date.now
        return Set(limitedProviders.compactMap { $0.value > now ? $0.key : nil })
    }
    var assistantAgent: AgentSpec? { config.assistantAgent(skipping: activeLimitedProviders) }
    private var conversation = AssistantConversation() {
        didSet { if oldValue.current?.id != assistantRequest?.id { updateStopGesture() } }
    }
    var assistantRequest: AssistantConversation.Request? { conversation.current }
    var awaitingInput: Bool { control.status?.phase == .asking || !approvals.isEmpty || pendingQuestion != nil }
    var queuedRequestCount: Int { conversation.queuedCount }
    private(set) var computerIssue: String?
    private(set) var speech = SpeechState.idle {
        didSet { updateStopGesture() }
    }
    /// Continuous live listening session for the assistant; stays active across actions until explicitly stopped.
    private(set) var continuousVoice = ContinuousVoiceState.off {
        didSet {
            if (oldValue != .off) != (continuousVoice != .off) { updateStopGesture() }
        }
    }
    var assistantListening: Bool { continuousVoice != .off }
    var speechIssue: SpeechIssue?
    private(set) var approvals: [Approval] = []
    private(set) var loginItemNeedsApproval = false
    private(set) var loginItemIssue: String?
    private(set) var habits = ConfigFile.habits.load()
    let monitor = MonitorRunner()
    let annotator = Annotator()
    /// Continuous listening pauses during an annotation, which hears everything instead.
    @ObservationIgnored private var listensAfterAnnotation = false
    private(set) var hasAnnotations = FileManager.default.fileExists(atPath: ConfigFile.annotations.path)
    /// This meeting's requests, oldest first.
    private(set) var cards: [Card] = []
    private(set) var replies = ReplyBoard() {
        didSet { if oldValue.ids.isEmpty != replies.ids.isEmpty { updateStopGesture() } }
    }
    /// How often the user stopped Hexpert, which takes its replies off the screen.
    private(set) var clearings = 0
    /// Each provider's session options (model, effort), as it last reported them.
    private(set) var agentOptions: [String: [SessionOption]] = [:]
    /// Per-model session options (`[agentID: [modelValue: options]]`) when a provider varies options by model.
    private(set) var agentModelOptions: [String: [String: [SessionOption]]] = [:]
    private(set) var probes: [String: ProbeResult] = [:]
    private(set) var loadingOptions: Set<String> = []
    private(set) var optionErrors: [String: String] = [:]
    private(set) var installedProviders: [AgentSpec] = []
    private(set) var knowledgeDocuments: [UUID: [KnowledgeDocument]] = [:]
    @ObservationIgnored var configDidChange: (OverlayConfig) -> Void = { _ in }
    @ObservationIgnored var showOverlay: () -> Void = {}

    @ObservationIgnored private var capture: MeetingCapture?
    @ObservationIgnored private var recordingTask: Task<Void, Never>?
    @ObservationIgnored private var meetingListener: MeetingListener?
    @ObservationIgnored private var pendingMeetingCommand = false
    @ObservationIgnored private var calendarTask: Task<Void, Never>?
    @ObservationIgnored private var reminders = MeetingReminders()
    @ObservationIgnored private let logger = Logger(subsystem: "dev.donnes.hexpert", category: "coordinator")
    @ObservationIgnored private var environment: [String: String]?
    @ObservationIgnored private var transcript = RollingTranscript()
    @ObservationIgnored private var transcriptModified: Date?
    @ObservationIgnored private var trigger: QuestionTrigger
    @ObservationIgnored private var sessions: [String: AgentSession] = [:]
    @ObservationIgnored private var engine: HexEngine?
    @ObservationIgnored private var engineRenewal: Task<Void, Never>?
    /// The vocabulary changed after the engine read it.
    @ObservationIgnored private var engineIsStale = false
    @ObservationIgnored private var decider: DecisionEngine?
    @ObservationIgnored private var decisionInstallTask: Task<Void, Never>?
    @ObservationIgnored private var decisionSyncTask: Task<Void, Never>?
    @ObservationIgnored private var assistant: AgentSession?
    @ObservationIgnored private var assistantStartup: Task<Void, Never>?
    @ObservationIgnored private var knowledgeLoad: Task<Void, Never>?
    @ObservationIgnored private var integrationTurn: Task<Void, Never>?
    @ObservationIgnored private var assistantTurn: Task<Void, Never>?
    @ObservationIgnored private var computer: ComputerUse?
    @ObservationIgnored private var localTurn: Task<Void, Never>?
    @ObservationIgnored private var localID = UUID()
    private(set) var localActionID: UUID?
    private(set) var localActivity: String?
    private struct VoiceDictation {
        let id = UUID()
        let pid: pid_t
        let app: String
        /// What went into the text box, in order, so it can be taken back, and the words behind it.
        var inserted: [(text: String, spoken: String)] = []
    }
    private var dictation: VoiceDictation?
    var dictatingInto: String? { dictation?.app }
    @ObservationIgnored private var dictationTimeout: Task<Void, Never>?
    var stoppableRequestID: UUID? { assistantRequest?.id ?? localActionID }
    private struct CapturedFocus {
        let window: Task<ComputerWindow?, Never>?
    }
    @ObservationIgnored private var preparation: ClickPreparation?
    @ObservationIgnored private var continuousMerger = ContinuousUtteranceMerger()
    @ObservationIgnored private var bufferedContinuousFocus: CapturedFocus?
    @ObservationIgnored private var inFlightContinuousDecision: (
        text: String, latest: String?, startedAt: ContinuousClock.Instant, endedAt: ContinuousClock.Instant, focused: Task<ComputerWindow?, Never>?
    )?
    @ObservationIgnored private var continuousSpeaking = false
    @ObservationIgnored private var resumedSpeech = ResumedSpeech()
    @ObservationIgnored private var voiceIndicator = VoiceIndicator()
    /// What the island says about continuous listening. `continuousVoice` follows the engine's own steps instead.
    private(set) var voicePhase = VoiceIndicator.Phase.hidden
    @ObservationIgnored private var localComputer: ComputerUse?
    @ObservationIgnored private let localBuffer = LiveWindowBuffer()
    @ObservationIgnored private let liveWindowBuffer = LiveWindowBuffer()
    @ObservationIgnored private var localStop: (() -> Void)?
    @ObservationIgnored private(set) lazy var control = AssistantControl { [weak self] owner in
        guard let self else { return }
        if let owner { return stopAssistantRequest(owner) }
        interrupt()
        clearReplies()
    }
    @ObservationIgnored private lazy var microphone = Microphone { [weak self] in
        Task { @MainActor in await self?.restartMicrophone() }
    }
    @ObservationIgnored private let chimes = Chimes()
    @ObservationIgnored private var lastRequestAt: ContinuousClock.Instant?
    private(set) var pendingQuestion: UserQuestion? {
        didSet {
            if pendingQuestion == nil { desktopQuestion = nil }
            if pendingQuestion != heldSpeech?.question { heldSpeech = nil }
        }
    }
    /// A long explanation Hexpert kept to ask about, because it wasn't clearly a request.
    private struct HeldSpeech {
        static let doIt = "Do it"
        static let copyIt = "Copy it"
        let text: String
        let focused: Task<ComputerWindow?, Never>?
        let question: UserQuestion
    }
    @ObservationIgnored private var heldSpeech: HeldSpeech?
    /// While someone is still explaining a long request Hexpert already started, unsure speech belongs to it.
    /// The provider still remembers a request the user took back, so the next one says to disregard it.
    @ObservationIgnored private var requestWithdrawn = false
    @ObservationIgnored private var explanation: (text: String, until: ContinuousClock.Instant)?
    /// Takes what continuous listening heard but hasn't acted on yet.
    @ObservationIgnored private var takeUnfinishedSpeech: (() -> (text: [String], audio: [[Float]]))?
    private struct DesktopQuestion {
        let card: UUID
        let usedScreen: Bool
        let request: DecisionResult.DesktopRequest?
        /// Where a choice can be clicked directly, when the request only asked to open something.
        let opensIn: ComputerWindow?
    }
    @ObservationIgnored private var desktopQuestion: DesktopQuestion?
    @ObservationIgnored private var pendingConfirmation: (confirmation: AppConfirmation, voice: HistoryEvent.Attempt.Speech?)?
    @ObservationIgnored private var learnedAliases: [LearnedAppAlias] = ConfigFile.vocabularyStore.loadAliases()
    /// The last local action, when "again" can simply run it once more.
    @ObservationIgnored private var repeatable: DecisionResult?
    @ObservationIgnored private var localSince: [(at: ContinuousClock.Instant, text: String)] = []
    @ObservationIgnored private var speechTask: Task<Void, Never>?
    @ObservationIgnored private var assistantListeningTask: Task<Void, Never>?
    @ObservationIgnored private var lastAssistantReplyAt: ContinuousClock.Instant?
    @ObservationIgnored private var speechPreview: SpeechPreview?
    @ObservationIgnored private var microphoneStart = Duration.zero
    @ObservationIgnored private var speechApps: [DecisionApp]?
    @ObservationIgnored private var speechWindow: Task<ComputerWindow?, Never>?
    @ObservationIgnored private var speechPressedAt = ContinuousClock.now
    @ObservationIgnored private var lastDesktopRequestAt: ContinuousClock.Instant?
    @ObservationIgnored private var stopWhenListening = false
    @ObservationIgnored private var approvalListener: ApprovalListener?
    @ObservationIgnored private var approvalReplies: [UUID: CheckedContinuation<Bool?, Never>] = [:]
    @ObservationIgnored private var terminals = TerminalAccess()
    @ObservationIgnored private var preApproved: [(summary: String, at: ContinuousClock.Instant)] = []
    @ObservationIgnored private var turns: [String: Task<Void, Never>] = [:]
    @ObservationIgnored private var sentLines: [String: Set<TranscriptLine.Key>] = [:]
    /// The instructions each provider is following, so a change mid-meeting goes out with the next request.
    @ObservationIgnored private var sentInstructions: [String: String] = [:]
    @ObservationIgnored private var optionsCache = OptionsCache.load()
    @ObservationIgnored private let history = HistoryLog(folder: ConfigFile.history)
    @ObservationIgnored private let routingLog = RoutingLog(folder: ConfigFile.routing)
    @ObservationIgnored private var configModified = ConfigFile.store.modified

    init() {
        let config = ConfigFile.load()
        self.config = config
        self.trigger = QuestionTrigger(myNames: config.myNames)
        for agent in config.agents {
            if let cached = optionsCache[agent.id], cached.commandLine == agent.commandLine {
                agentOptions[agent.id] = cached.options
                if let byModel = cached.optionsByModel { agentModelOptions[agent.id] = byModel }
            }
        }
        refreshKnowledge()
        refreshStaleOptions()
        if !config.setupComplete, ConfigFile.decisionModels.installed != nil {
            decisionModelState = .ready
        }
    }

    // MARK: - Provider options

    private func refreshStaleOptions() {
        for agent in config.agents where config.setupComplete && agent.enabled {
            let cached = optionsCache[agent.id]
            if cached?.commandLine != agent.commandLine
                || cached?.optionsByModel == nil
                || cached.map({ Date.now.timeIntervalSince($0.fetched) > 86_400 }) == true
            {
                loadOptions(agent)
            }
        }
    }

    /// Built-in providers whose tools are on this Mac, for the list of ones ready to connect.
    func findInstalledProviders() async {
        let path = await agentEnvironment()["PATH"] ?? ""
        installedProviders = AgentSpec.presets.filter { $0.isInstalled(in: path) }
    }

    func ensureOptionsLoaded() {
        for agent in config.agents where config.setupComplete && agent.enabled {
            if (agentOptions[agent.id] == nil || agentModelOptions[agent.id] == nil), optionErrors[agent.id] == nil {
                loadOptions(agent)
            }
        }
    }

    /// Options valid for a specific model on this provider, falling back to the provider's base options.
    func options(for agentID: String, model: String?) -> [SessionOption] {
        if let model, let specific = agentModelOptions[agentID]?[model] {
            return specific
        }
        return agentOptions[agentID] ?? []
    }

    /// Starts a throwaway session in the background to read the provider's options.
    private func loadOptions(_ spec: AgentSpec) {
        let id = spec.id
        guard assistantAgent?.id != id, meeting == nil, loadingOptions.insert(id).inserted else { return }
        Task {
            defer { loadingOptions.remove(id) }
            do {
                let session = try await makeSession(spec, log: "\(id)-options")
                defer { Task { await session.stop() } }
                let options = try await session.start(cwd: ConfigFile.workspace, mcpServers: [], probeModels: true)
                remember(options, byModel: await session.modelOptions, replaceAllModels: true, for: spec)
            } catch {
                guard config.agents.first(where: { $0.id == id })?.commandLine == spec.commandLine else { return }
                optionErrors[id] = error.localizedDescription
                logger.error("\(id, privacy: .public) options failed: \(error.localizedDescription, privacy: .public)")
            }
        }
    }

    private func remember(
        _ options: [SessionOption], byModel: [String: [SessionOption]] = [:], replaceAllModels: Bool = false, for spec: AgentSpec
    ) {
        guard config.agents.first(where: { $0.id == spec.id })?.commandLine == spec.commandLine else { return }
        agentOptions[spec.id] = options
        if replaceAllModels {
            agentModelOptions[spec.id] = byModel
        } else if !byModel.isEmpty {
            for (model, modelOpts) in byModel {
                agentModelOptions[spec.id, default: [:]][model] = modelOpts
            }
        }
        optionErrors[spec.id] = nil
        optionsCache[spec.id] = OptionsCache.Entry(
            commandLine: spec.commandLine, fetched: .now, options: options, optionsByModel: agentModelOptions[spec.id])
        OptionsCache.save(optionsCache)
    }

    private var hex: Hex { Hex(executable: config.hexPath) }

    func run() async {
        startApprovals()
        syncLoginItem()
        startMeetingListener()
        watchCalendar()
        startMonitor()
        Task {
            do { try await MeetingArchive.standard.recoverInterrupted() }
            catch { recordingIssue = "Couldn't recover a recording. \(error.localizedDescription)" }
        }
        if config.setupComplete {
            startEngine()
            syncDecisionEngine()
            startAssistant()
            syncMicStandby()
        }
        var tick = 0
        while !Task.isCancelled {
            if tick % 8 == 0 {
                reloadChangedConfig()
                if assistantState == .ready, assistantRequest == nil, speech == .idle, meeting == nil,
                    recordingPhase == .idle,
                    conversation.needsRefresh(at: .now, computerBytes: computer?.outputBytes ?? 0)
                {
                    startAssistant()
                }
                await checkMeeting()
            }
            if meeting != nil, recordingPhase == .idle { readTranscript() }
            tick += 1
            try? await Task.sleep(for: .milliseconds(250))
        }
    }

    private func agentEnvironment() async -> [String: String] {
        if let environment { return environment }
        let loaded = await ShellEnvironment.forAgents()
        environment = loaded
        return loaded
    }

    func connect(_ agent: RegistryAgent) async throws -> AgentSpec {
        let environment = await agentEnvironment()
        let spec = try await agent.prepare(in: ConfigFile.providers, path: environment["PATH"] ?? "")
        guard !config.agents.contains(where: { $0.id == spec.id }), loadingOptions.insert(spec.id).inserted else {
            throw AgentError.rpc("\(agent.name) is already in Providers.")
        }
        defer { loadingOptions.remove(spec.id) }
        let session = try await makeSession(spec, log: "\(spec.id)-options")
        defer { Task { await session.stop() } }
        let options = try await session.start(cwd: ConfigFile.workspace, mcpServers: [], probeModels: true)
        let byModel = await session.modelOptions
        try Task.checkCancellation()
        guard !config.agents.contains(where: { $0.id == spec.id }) else {
            throw AgentError.rpc("\(agent.name) is already in Providers.")
        }
        update { $0.agents.append(spec) }
        remember(options, byModel: byModel, replaceAllModels: true, for: spec)
        return spec
    }

    private func makeSession(
        _ spec: AgentSpec, log: String, tools: [String] = [], ownServers: [MCPServer] = [], repliesOnly: Bool = false
    ) async throws -> AgentSession {
        try AgentSession(
            spec: spec, environment: await agentEnvironment(), logURL: ConfigFile.logURL(for: log), allowedTools: tools,
            ownServers: ownServers, repliesOnly: repliesOnly)
    }

    // MARK: - Settings

    func update(_ change: (inout OverlayConfig) -> Void) {
        var changed = config
        change(&changed)
        guard changed != config else { return }
        ConfigFile.save(changed)
        apply(changed)
    }

    /// Registers the login item when the setting is on, and removes it only when the user just turned the setting off.
    /// One added in System Settings turns the setting on, and one turned off there stays off until they allow it again.
    func syncLoginItem(changed: Bool = false) {
        // An isolated test build shares its bundle ID with the installed app, so it would change the user's real login item.
        guard config.setupComplete, ProcessInfo.processInfo.environment["CFFIXED_USER_HOME"] == nil else { return }
        let item = SMAppService.mainApp
        do {
            if config.openAtLogin, [.notRegistered, .notFound].contains(item.status) {
                try item.register()
            } else if !config.openAtLogin, changed, [.enabled, .requiresApproval].contains(item.status) {
                try item.unregister()
            }
            loginItemIssue = nil
        } catch {
            loginItemIssue = error.localizedDescription
        }
        loginItemNeedsApproval = config.openAtLogin && item.status == .requiresApproval
        if !changed, !config.openAtLogin, item.status == .enabled { update { $0.openAtLogin = true } }
    }

    /// Picks up changes other programs, such as the MCP server, made to the config file.
    private func reloadChangedConfig() {
        let modified = ConfigFile.store.modified
        guard modified != configModified else { return }
        configModified = modified
        do {
            let saved = try ConfigFile.store.load()
            if saved != config { apply(saved) }
        } catch {
            logger.error("Couldn't reload the config: \(error.localizedDescription, privacy: .public)")
        }
    }

    private func apply(_ changed: OverlayConfig) {
        let old = config
        if changed.computerUse.isAutonomous != old.computerUse.isAutonomous { terminals = TerminalAccess() }
        if changed.computerUse != old.computerUse || changed.hideFromSharing != old.hideFromSharing
            || changed.localRouting != old.localRouting || changed.setupComplete != old.setupComplete
            || changed.privateMode != old.privateMode {
            clearQueue()
            cancelLocalTurn()
            liveWindowBuffer.stop()
            resumedSpeech = ResumedSpeech()
            explanation = nil
        }
        if changed.hideFromSharing != old.hideFromSharing {
            annotator.setHidden(changed.hideFromSharing)
            if let owner = control.owner { stopAssistantRequest(owner) }
            dismissHighlight()
        }
        if changed.talkKey != old.talkKey || changed.dictationKey != old.dictationKey || changed.talkMode != old.talkMode
            || changed.speechModel != old.speechModel || changed.speechLanguage != old.speechLanguage || changed.microphone != old.microphone {
            cancelSpeech()
            stopContinuousAssistant()
        }
        let oldAgent = assistantAgent
        let selectionChanged = changed.assistant != old.assistant
            || changed.preferredAssistant != old.preferredAssistant
            || changed.agents.filter(\.enabled).map(\.id) != old.agents.filter(\.enabled).map(\.id)
        if selectionChanged { limitedProviders.removeAll() }
        config = changed
        if !config.meetingsEnabled || !config.setupComplete {
            stopRecording()
        }
        if !config.annotations || !config.setupComplete { stopAnnotation() }
        if recordingPhase == .idle, meeting != nil, !followsHex { endMeeting() }
        if config.meetingsEnabled != old.meetingsEnabled || config.meetingReminders != old.meetingReminders || config.setupComplete != old.setupComplete {
            watchCalendar()
        }
        if config.name != old.name { trigger = QuestionTrigger(myNames: config.myNames) }
        if config.knowledge != old.knowledge { refreshKnowledge() }
        applyAgentChanges(from: old)
        if config.setupComplete, old.setupComplete, recordingPhase == .idle,
            config.speechModel != old.speechModel || config.speechLanguage != old.speechLanguage {
            if speech != .idle { cancelSpeech() }
            if assistantListening { stopContinuousAssistant() }
            reloadSpeechModel()
        }
        if config.vocabulary != old.vocabulary { refreshVocabulary() }
        if !config.setupComplete, old.setupComplete { startAssistant() }
        if config.setupComplete != old.setupComplete || config.turnOffMicWhenIdle != old.turnOffMicWhenIdle || config.microphone != old.microphone {
            syncMicStandby()
        }
        if config.setupComplete,
            !old.setupComplete || config.localRouting != old.localRouting
                || config.decisionModelPath != old.decisionModelPath || config.llamaServerPath != old.llamaServerPath
        {
            syncDecisionEngine()
        }
        if config.setupComplete,
            !old.setupComplete || assistantAgent?.launch != oldAgent?.launch || changed.assistant != old.assistant || config.name != old.name || config.about != old.about
                || config.facts != old.facts || config.rememberWork != old.rememberWork || config.annotations != old.annotations || config.macIntegrations != old.macIntegrations || config.meetingsEnabled != old.meetingsEnabled
                || config.computerUse != old.computerUse || config.knowledge != old.knowledge
        {
            if !old.setupComplete { startEngine() }
            startAssistant()
        }
        if config.openAtLogin != old.openAtLogin || config.setupComplete != old.setupComplete {
            syncLoginItem(changed: config.openAtLogin != old.openAtLogin)
        }
        configDidChange(config)
    }

    func updateAgent(_ id: String, _ change: (inout AgentSpec) -> Void) {
        update { config in
            guard let index = config.agents.firstIndex(where: { $0.id == id }) else { return }
            change(&config.agents[index])
        }
    }

    private func applyAgentChanges(from previousConfig: OverlayConfig) {
        let old = previousConfig.agents
        for previous in old where !config.agents.contains(where: { $0.id == previous.id }) {
            stopAgent(previous.id)
            agentOptions[previous.id] = nil
            agentModelOptions[previous.id] = nil
            probes[previous.id] = nil
        }
        for spec in config.agents {
            let previous = old.first { $0.id == spec.id }
            if previous != spec { probes[spec.id] = nil }
            if previous?.commandLine != spec.commandLine {
                agentOptions[spec.id] = nil
                agentModelOptions[spec.id] = nil
            }
            if spec.enabled, config.setupComplete,
                !previousConfig.setupComplete || previous?.enabled != true || previous?.commandLine != spec.commandLine {
                loadOptions(spec)
            }
        }
        guard meeting != nil, recordingPhase != .finishing else { return }
        for spec in config.agents {
            let previous = old.first { $0.id == spec.id }
            if !spec.enabled {
                stopAgent(spec.id)
            } else if previous?.enabled != true || previous?.commandLine != spec.commandLine || previousConfig.searchMeetings != config.searchMeetings {
                stopAgent(spec.id)
                startAgent(spec)
            } else if previous?.options != spec.options, let session = sessions[spec.id] {
                for (id, value) in spec.options where previous?.options[id] != value {
                    Task {
                        do { try await session.setOption(id, to: value) } catch {
                            logger.error("\(spec.id, privacy: .public) didn't take \(id, privacy: .public): \(error.localizedDescription, privacy: .public)")
                        }
                    }
                }
            }
        }
    }

    private func refreshKnowledge() {
        knowledgeLoad?.cancel()
        knowledgeLoad = Task { await loadKnowledge() }
    }

    private func loadKnowledge() async {
        let sources = config.knowledge
        var documents: [UUID: [KnowledgeDocument]] = [:]
        for source in sources {
            documents[source.id] = await Knowledge.documents(at: source.path)
            guard !Task.isCancelled, config.knowledge == sources else { return }
        }
        knowledgeDocuments = documents
    }

    private func primer(searchMeetings: Bool) -> String {
        let knowledge = config.knowledge.filter(\.enabled).flatMap { knowledgeDocuments[$0.id] ?? [] }
        return Prompts.primer(
            name: config.name, about: config.about, knowledge: knowledge, facts: config.facts,
            instructions: config.allInstructions, searchMeetings: searchMeetings)
    }

    private var mcpServers: [MCPServer] {
        guard config.meetingsEnabled, config.searchMeetings else { return [] }
        if recordingPhase == .idle { return [hex.mcpServer] }
        guard let executable = Bundle.main.executablePath else { return [] }
        return [MCPServer(name: "hex", command: executable, args: ["transcripts"])]
    }

    // MARK: - Engine

    private func decisionApps(reusing cached: [DecisionApp]? = nil) -> [DecisionApp] {
        SpeechVocabularyStore.attachAliases(learnedAliases, to: MacApps.list(reusing: cached))
    }

    /// Starts Hex's engine and loads the speech model, downloading it the first time.
    func startEngine() {
        switch engineState {
        case .off, .failed: break
        default: return
        }
        if engine != nil { return reloadSpeechModel() }
        engineState = .starting
        let started = ContinuousClock.now
        syncVocabulary()
        engineIsStale = false
        Task {
            do {
                let engine = try await launchEngine()
                self.engine = engine
                speechModels = (try? await engine.models()) ?? []
                try await prepare(engine)
                engineState = .ready
                logger.info("Engine ready after \(ContinuousClock.now - started, privacy: .public)")
                renewEngine()
            } catch {
                await engine?.stop()
                engine = nil
                engineState = .failed(error.localizedDescription)
                logger.error("Engine failed: \(error.localizedDescription, privacy: .public)")
            }
        }
    }

    private func launchEngine() async throws -> HexEngine {
        try await HexEngine(
            executable: ConfigFile.engineExecutable, supportFolder: ConfigFile.engineFolder, logURL: ConfigFile.logURL(for: "engine"))
    }

    /// Writes the words the speech engine should expect, and returns whether they changed.
    @discardableResult private func syncVocabulary() -> Bool {
        let windowTitles = !config.privateMode && config.computerUse.autonomy == .autonomous
            ? ComputerAccess.openWindowTitles(for: config.computerUse) : []
        return ConfigFile.vocabularyStore.syncEngineSettings(
            own: config.vocabulary, apps: MacApps.list(), aliases: learnedAliases, windowTitles: windowTitles)
    }

    private func refreshVocabulary() {
        if syncVocabulary() { engineIsStale = true }
        renewEngine()
    }

    /// The engine reads its vocabulary only when it starts, so this starts another and switches to it once it's ready.
    /// Speech being transcribed finishes on the engine it began with.
    private func renewEngine() {
        guard engineIsStale, engineState == .ready else { return }
        engineRenewal?.cancel()
        engineRenewal = Task {
            do {
                let next = try await launchEngine()
                try await next.prepare(model: config.speechModel, language: config.speechLanguage)
                guard !Task.isCancelled, engineState == .ready else { return }
                engine = next
                engineIsStale = false
                logger.info("Engine restarted with the new vocabulary")
            } catch {
                logger.error("Engine didn't restart with the new vocabulary: \(error.localizedDescription, privacy: .public)")
            }
        }
    }

    /// Loads the chosen model and language, downloading the model the first time.
    private func prepare(_ engine: HexEngine) async throws {
        try await engine.prepare(model: config.speechModel, language: config.speechLanguage) { progress in
            Task { @MainActor in
                if self.engineState != .ready, self.engine != nil { self.engineState = progress.engineState }
            }
        }
        speechModels = (try? await engine.models()) ?? speechModels
    }

    /// Switches to the chosen model or language, keeping the engine running.
    private func reloadSpeechModel() {
        guard let engine else { return startEngine() }
        engineRenewal?.cancel()
        engineState = .starting
        Task {
            do {
                try await prepare(engine)
                engineState = .ready
                logger.info("Speech model \(self.config.speechModel, privacy: .public) ready")
                renewEngine()
            } catch {
                engineState = .failed(error.localizedDescription)
                logger.error("Speech model failed: \(error.localizedDescription, privacy: .public)")
            }
        }
    }

    var hasLocalDecisionModelFiles: Bool { ConfigFile.decisionModels.installed != nil }

    var decisionModelDetail: String {
        switch decisionModelState {
        case .notInstalled: "Understands messy phrasing locally with zero cloud calls."
        case .downloading(let stage, let fraction):
            "Downloading \(stage) · \(fraction.formatted(.percent.precision(.fractionLength(0))))"
        case .verifying(let stage): "Verifying \(stage)…"
        case .loading: "Starting \(DecisionModelSpec.d1_2B.name)…"
        case .ready: "\(DecisionModelSpec.d1_2B.name) running locally on Apple silicon."
        case .failed(let message): message
        }
    }

    private func resolvedDecisionPaths() -> (llamaServer: String, model: String)? {
        if let server = config.llamaServerPath?.trimmingCharacters(in: .whitespacesAndNewlines), !server.isEmpty,
            let model = config.decisionModelPath?.trimmingCharacters(in: .whitespacesAndNewlines), !model.isEmpty
        {
            return ((server as NSString).expandingTildeInPath, (model as NSString).expandingTildeInPath)
        }
        if let installed = ConfigFile.decisionModels.installed {
            return (installed.llamaServer.path, installed.model.path)
        }
        return nil
    }

    func installDecisionModel() {
        guard decisionInstallTask == nil else { return }
        if !config.localRouting { update { $0.localRouting = true } }
        decisionSyncTask?.cancel()
        decisionModelState = .downloading(stage: "llama-server", fraction: 0)
        decisionInstallTask = Task {
            defer { decisionInstallTask = nil }
            do {
                let installed = try await ConfigFile.decisionModels.install { progress in
                    Task { @MainActor in
                        guard self.decisionInstallTask != nil else { return }
                        switch progress {
                        case .downloading(let stage, let fraction):
                            self.decisionModelState = .downloading(stage: stage, fraction: fraction)
                        case .verifying(let stage):
                            self.decisionModelState = .verifying(stage: stage)
                        }
                    }
                }
                let home = FileManager.default.homeDirectoryForCurrentUser.standardizedFileURL.path
                func abbreviate(_ url: URL) -> String {
                    let path = url.standardizedFileURL.path
                    return path.hasPrefix(home + "/") ? "~" + path.dropFirst(home.count) : path
                }
                let server = abbreviate(installed.llamaServer)
                let model = abbreviate(installed.model)
                let changed = config.llamaServerPath != server || config.decisionModelPath != model
                decisionInstallTask = nil
                update {
                    $0.localRouting = true
                    $0.llamaServerPath = server
                    $0.decisionModelPath = model
                }
                if !config.setupComplete {
                    decisionModelState = .ready
                } else if !changed {
                    syncDecisionEngine()
                }
            } catch is CancellationError {
                decisionModelState = .notInstalled
            } catch {
                decisionModelState = .failed(error.localizedDescription)
                logger.error("Local decision model install failed: \(error.localizedDescription, privacy: .public)")
            }
        }
    }

    func cancelDecisionModelInstall() {
        decisionInstallTask?.cancel()
        decisionInstallTask = nil
        decisionModelState = .notInstalled
    }

    func deleteRoutingLog() {
        do {
            try routingLog.delete()
        } catch {
            logger.error("Couldn't delete the routing log: \(error.localizedDescription, privacy: .public)")
        }
        hasRoutingLog = FileManager.default.fileExists(atPath: ConfigFile.routing.path)
    }

    func removeDecisionModel() {
        decisionInstallTask?.cancel()
        decisionInstallTask = nil
        decisionSyncTask?.cancel()
        if let decider {
            Task { _ = try? await decider.configure(llamaServerPath: nil, modelPath: nil) }
        }
        do {
            try ConfigFile.decisionModels.remove()
        } catch {
            logger.error("Couldn't remove local decision model: \(error.localizedDescription, privacy: .public)")
        }
        update {
            $0.llamaServerPath = nil
            $0.decisionModelPath = nil
        }
        decisionModelState = .notInstalled
    }

    private func syncDecisionEngine() {
        decisionSyncTask?.cancel()
        guard config.setupComplete, config.localRouting else {
            decisionInstallTask?.cancel()
            decisionInstallTask = nil
            if let decider { Task { await decider.stop() } }
            decider = nil
            decisionModelState = .notInstalled
            return
        }
        let executable = ConfigFile.decisionExecutable
        guard FileManager.default.isExecutableFile(atPath: executable.path) else { return }
        if decider == nil {
            do {
                decider = try DecisionEngine(executable: executable)
            } catch {
                logger.error("Decision engine failed to start: \(error.localizedDescription, privacy: .public)")
                return
            }
        }
        guard let decider, decisionInstallTask == nil else { return }
        let paths = resolvedDecisionPaths()
        if paths != nil {
            decisionModelState = .loading
        } else {
            decisionModelState = .notInstalled
        }
        decisionSyncTask = Task {
            do {
                let extractor = paths.map { URL(fileURLWithPath: $0.model).deletingLastPathComponent().appendingPathComponent("extractor.gguf").path }
                    .flatMap { FileManager.default.fileExists(atPath: $0) ? $0 : nil }
                let ready = try await decider.configure(llamaServerPath: paths?.llamaServer, modelPath: paths?.model, extractorModelPath: extractor)
                guard !Task.isCancelled else { return }
                decisionModelState = ready ? .ready : .notInstalled
                if ready { logger.info("Local decision model ready") }
            } catch {
                guard !Task.isCancelled else { return }
                if paths != nil { decisionModelState = .failed(error.localizedDescription) }
                logger.error("Local decision model unavailable: \(error.localizedDescription, privacy: .public)")
            }
        }
    }

    // MARK: - Assistant

    /// Starts the provider that carries out spoken requests and primes it, so a request costs one prompt.
    private func startAssistant() {
        clearQueue()
        if let request = assistantRequest { stopAssistantRequest(request.id) }
        assistantTurn = nil
        connectAssistant()
    }

    private func backup(for spec: AgentSpec) -> AgentSpec? {
        config.assistant == nil ? config.assistantAgent(skipping: activeLimitedProviders.union([spec.id])) : nil
    }

    private struct OpenedAssistant: Sendable {
        let spec: AgentSpec
        let session: AgentSession
        let options: [SessionOption]
    }

    private func openAssistant(_ spec: AgentSpec, tools: [String], servers: [MCPServer]) async throws -> OpenedAssistant {
        let session = try await makeSession(spec, log: "\(spec.id)-assistant", tools: tools, ownServers: servers, repliesOnly: true)
        do {
            let options = try await session.start(cwd: ConfigFile.workspace, mcpServers: servers, probeModels: true, limit: .seconds(180))
            try Task.checkCancellation()
            return OpenedAssistant(spec: spec, session: session, options: options)
        } catch {
            await session.stop()
            throw error
        }
    }

    private func selectBackup(after spec: AgentSpec) -> Bool {
        guard config.assistant == nil, assistantAgent?.launch == spec.launch else { return false }
        let until = Date.now.addingTimeInterval(Self.limitCooldown)
        var next = limitedProviders.filter { $0.value > .now }
        next[spec.id] = until
        guard config.assistantAgent(skipping: Set(next.keys)) != nil else { return false }
        limitedProviders = next
        return true
    }

    private func connectAssistant() {
        startupFailure = nil
        conversation.resetBudget()
        dismissHighlight()
        assistantStartup?.cancel()
        computer?.stop()
        computer = nil
        computerIssue = nil
        if let assistant { Task { await assistant.stop() } }
        assistant = nil
        guard config.setupComplete, let spec = assistantAgent else {
            assistantState = .off
            return
        }
        assistantState = .starting
        var tools = PermissionPolicy.actionTools(for: config) + (config.meetingsEnabled ? MeetingMCP.controlTools : [])
        let computerTools = ComputerMCP.toolNames(for: config.computerUse)
        if !computerTools.isEmpty {
            do {
                let computerSettings = config.computerUse
                computer = try ComputerUse(
                    config: config, limitedProviders: activeLimitedProviders, executable: ComputerAccess.helper,
                    windows: { try await ComputerAccess.windows(for: computerSettings, screenshot: $0) },
                    openApp: { [weak self] name in
                        guard let self, let owner = self.assistantRequest?.id else { throw CancellationError() }
                        let app = try await MacApps.resolve(
                            named: name, decider: self.decider, aliases: self.learnedAliases, allows: computerSettings.allows)
                        _ = try await self.resolveWindow(for: app.id, preferred: nil, owner: owner, activate: true)
                        return app.id
                    },
                    approve: { [weak self] request in try await self?.requestApproval(request, fromAssistant: true) ?? false })
                computer?.terminals = terminals
                computer?.prepareInput = { [weak self] window, requirement in
                    guard let self, let id = self.assistantRequest?.id else { throw CancellationError() }
                    return try await self.prepareInput(window, requirement: requirement, owner: id)
                }
                computer?.finishInput = { [weak self] in
                    guard let self, let id = self.assistantRequest?.id else { return }
                    self.control.finish(id)
                }
                computer?.canDrive = { [weak self] window in try await self?.clickWindows(window).first != nil }
                computer?.canCapture = { window in await ComputerAccess.focusBlock(window.pid) == nil }
                computer?.raiseWindow = ComputerAccess.raise
                computer?.openWebsite = { [weak self] website in
                    guard let self, let current = self.assistantRequest else { throw CancellationError() }
                    let browser = try BrowserNavigation(website, settings: computerSettings, instruction: current.lastSubmitted ?? "")
                    let authorized = {
                        self.ownsDesktop(current.id) && self.config.computerUse == computerSettings
                            && self.config.macIntegrations[.finder] == true
                    }
                    guard authorized() else { throw CancellationError() }
                    self.showOverlay()
                    _ = try await self.control.prepare(
                        owner: current.id, bundleID: browser.bundleID, app: browser.name, requirement: .activate,
                        asks: !self.config.computerUse.isAutonomous, hideFromSharing: self.config.hideFromSharing, destinations: browser.destinations)
                    return try await browser.open(authorized: authorized)
                }
                computer?.beginStroke = WindowPointer.begin
                computer?.onNavigated = { [weak self] window in
                    guard let self, let id = self.assistantRequest?.id, !self.config.privateMode else { return }
                    self.conversation.showOutcome("Switched to “\(window.shortTitle)”", for: id)
                }
                computer?.hasDialog = { await ComputerAccess.hasDialog($0) }
                computer?.emptyEditor = { await ComputerAccess.emptyEditor(in: $0, frame: $1) }
                computer?.onTrackWindow = { [weak self] win in
                    guard let self, !self.config.privateMode else { return nil }
                    if win == nil, self.assistantListening { return nil }
                    let allowContinuous = self.assistantListening || self.assistantRequest != nil
                    return self.liveWindowBuffer.track(win, settings: self.config.computerUse, continuous: allowContinuous)
                }
                computer?.captureFrame = { [weak self] win in
                    guard let self, !self.config.privateMode else { return nil }
                    return await self.liveWindowBuffer.captureJPEG(for: win)
                }
                computer?.highlight = { [weak self] window, frame in
                    guard let self else { throw CancellationError() }
                    try control.highlight(window, frame: frame, hideFromSharing: config.hideFromSharing)
                }
                tools += computerTools
            } catch {
                computerIssue = error.localizedDescription
            }
        }
        if approvalListener == nil { tools = [] }
        let started = ContinuousClock.now
        assistantStartup = Task {
            var spec = spec
            do {
                let servers = tools.isEmpty ? [] : actionServers
                let (first, second, allowed) = (spec, backup(for: spec), tools)
                let opened = try await ProviderRace.open(
                    { try await self.openAssistant(first, tools: allowed, servers: servers) },
                    backup: second.map { second in { try await self.openAssistant(second, tools: allowed, servers: servers) } },
                    after: { try await Task.sleep(for: Self.headStart) })
                let session = opened.session
                guard !Task.isCancelled else { return await session.stop() }
                if opened.spec != spec {
                    logger.info("Assistant \(opened.spec.id, privacy: .public) opened before \(spec.id, privacy: .public)")
                    guard selectBackup(after: spec), assistantAgent?.launch == opened.spec.launch else {
                        await session.stop()
                        return connectAssistant()
                    }
                    spec = opened.spec
                }
                assistant = session
                remember(opened.options, byModel: await session.modelOptions, replaceAllModels: true, for: spec)
                await knowledgeLoad?.value
                guard !Task.isCancelled, assistant === session else { return }
                let knowledge = config.knowledge.filter(\.enabled).flatMap { knowledgeDocuments[$0.id] ?? [] }
                let earlierWork = await earlierWork()
                guard !Task.isCancelled, assistant === session else { return }
                let primer = Prompts.assistantPrimer(
                    name: config.name, about: config.about, knowledge: knowledge, facts: config.facts, tools: tools,
                    terminal: MacApps.defaultTerminal,
                    autonomous: config.computerUse.enabled && config.computerUse.autonomy == .autonomous,
                    habits: config.rememberWork ? habits : [], earlierWork: earlierWork)
                if config.computerUse.isAutonomous {
                    await applyAssistantOptions(to: session, spec: spec, forDesktop: true)
                    do {
                        try await session.prime(primer)
                    } catch where !Self.isCancellation(error) {
                        // The Computer Use model can be out of quota while the provider's own model still answers.
                        logger.error("Priming on the Computer Use model failed: \(error.localizedDescription, privacy: .public)")
                        guard !Task.isCancelled, assistant === session else { return }
                        await applyAssistantOptions(to: session, spec: spec, forDesktop: false)
                        try await session.prime(primer)
                    }
                } else {
                    try await session.prime(primer)
                }
                guard assistant === session else { return }
                assistantState = .ready
                logger.info("Assistant \(spec.id, privacy: .public) ready after \(ContinuousClock.now - started, privacy: .public)")
            } catch {
                guard !Task.isCancelled else { return }
                logger.error("Assistant \(spec.id, privacy: .public) failed: \(error.localizedDescription, privacy: .public)")
                if !Self.isCancellation(error) {
                    startupFailure = error
                    if assistantRequest == nil, selectBackup(after: spec) {
                        connectAssistant()
                        return
                    }
                }
                assistantState = .failed(error.localizedDescription)
            }
        }
    }

    private func earlierWork() async -> String? {
        guard config.rememberWork, !config.privateMode else { return nil }
        return EarlierWork.section(requests: await finishedRequests())
    }

    /// The replies on screen, oldest first. Meetings and Private Mode show one at a time.
    var shownReplies: [Card] {
        let shown = replies.ids.compactMap { id in cards.first { $0.id == id } }
        return meeting == nil && recordingPhase == .idle && !config.privateMode ? shown : shown.suffix(1)
    }

    func closeReply(_ id: Card.ID) { replies.close(id) }

    func clearReplies() {
        replies.clear()
        clearings += 1
    }

    func reopenReply(_ id: Card.ID) { replies.show(id, asked: false) }

    private func arrange(_ request: RepliesRequest) throws -> String {
        guard conversation.authorizeTool(request.repliesRequest) else { throw CancellationError() }
        try replies.apply(request)
        let shown = replySummaries()
        return shown.isEmpty ? "No earlier reply is on screen."
            : "On screen beside your next reply: " + shown.enumerated().map { "\($0.offset + 1). “\($0.element)”" }.joined(separator: " ")
    }

    private func replySummaries() -> [String] {
        shownReplies.map { card in
            let text = card.answers.values.first?.bodyText.split(whereSeparator: \.isWhitespace).joined(separator: " ") ?? ""
            return text.count > 100 ? text.prefix(100) + "…" : text
        }
    }

    private func goIdle(_ request: IdleRequest) throws {
        guard conversation.authorizeTool(request.idleRequest) else { throw CancellationError() }
        guard assistantListening else {
            throw HexEngineError(message: "Hexpert isn't listening on its own right now, so there is nothing to ignore. It only hears them when they talk to it.")
        }
        if !onStandby { beginStandby() }
    }

    /// Saves a habit with the user's own words from the running request, or drops one.
    private func learn(_ change: HabitChange) throws -> Habit? {
        guard let request = assistantRequest, conversation.authorizeTool(change.habitRequest) else { throw CancellationError() }
        guard let index = cards.lastIndex(where: { $0.id == request.id }), case .task(let said) = cards[index].request,
            config.rememberWork, !config.privateMode, !cards[index].privateMode
        else { throw HexEngineError(message: "Habits aren't saved in Private Mode or with Remember Between Sessions off.") }
        let learned = try ConfigFile.habits.apply(change, said: said)
        habits = ConfigFile.habits.load()
        if let learned { cards[index].learned.append(learned.text) }
        return learned
    }

    func eraseHabit(_ id: Habit.ID) throws {
        try ConfigFile.habits.erase(id)
        habits = ConfigFile.habits.load()
        conversation.erased()
    }

    /// What a new assistant session is told about earlier requests, oldest first.
    func sharedEarlierWork() async -> [MeetingHistory.Entry] { EarlierWork.shared(await finishedRequests()) }

    private func finishedRequests() async -> [MeetingHistory.Entry] {
        let waiting = assistantRequest?.id
        return await history.assistantRequests(limit: EarlierWork.maxRequests).filter { $0.id != waiting }
    }

    /// Deletes one earlier request from History, or all of them except one still running.
    func eraseEarlierWork(_ id: UUID? = nil) throws {
        let running = stoppableRequestID
        let erased = try history.eraseAssistantRequests { $0 != running && (id == nil || $0 == id) }
        cards.removeAll { erased.contains($0.id) }
        for id in erased { replies.close(id) }
        if let asked = desktopQuestion?.card, erased.contains(asked) { dismissQuestion() }
        if id == nil { localSince = [] }
        conversation.erased()
    }

    /// Replaces a session that still knows erased requests. A running request finishes first.
    func refreshAfterErasing() {
        if conversation.knowsErased, assistantRequest == nil { connectAssistant() }
    }

    private func clearQueue() { noteDropped(conversation.clearQueue()) }

    /// Saves queued requests that won't start, so asking what was left finds them.
    private func noteDropped(_ requests: [String]) {
        for text in requests {
            let id = UUID()
            let agent = assistantAgent?.id ?? "assistant"
            let log = assistantLog()
            record(.request(.init(id: id, request: .task(text), reasons: [], agents: [agent])), meeting: log)
            record(.attempt(.init(
                request: id, agent: agent, options: [:], prompt: "", outcome: .stopped, text: "", error: nil, firstWords: nil,
                duration: .zero)), meeting: log)
        }
    }

    private func focusedWindow() -> Task<ComputerWindow?, Never>? {
        guard config.computerUse.hasAccess else { return nil }
        return ComputerAccess.focused(for: config.computerUse)
    }

    private func ownsDesktop(_ id: UUID) -> Bool {
        if localActionID == id { return true }
        guard let request = assistantRequest, request.id == id else { return false }
        return conversation.allowsTools(request.toolID)
    }

    private func prepareInput(_ window: ComputerWindow, requirement: InputDelivery.Requirement, owner: UUID) async throws -> InputDelivery {
        guard ownsDesktop(owner), config.computerUse.allows(window.bundleID), config.computerUse.allowInteraction else {
            throw CancellationError()
        }
        if let block = await ComputerAccess.focusBlock(window.pid) { throw block }
        guard ownsDesktop(owner) else { throw CancellationError() }
        showOverlay()
        let delivery = try await control.prepare(owner: owner, bundleID: window.bundleID, app: window.app,
            window: window, requirement: requirement, asks: !config.computerUse.isAutonomous, hideFromSharing: config.hideFromSharing)
        guard ownsDesktop(owner) else { throw CancellationError() }
        if requirement == .activate, let block = await ComputerAccess.focusBlock(window.pid) { throw block }
        return delivery
    }

    private func openApp(_ bundleID: String, name: String, owner: UUID, window: ComputerWindow? = nil) async throws {
        guard ComputerUseSettings.canAdd(bundleID) else { throw DesktopBlock.protectedApp }
        guard ownsDesktop(owner) else { throw CancellationError() }
        if let window, let block = await ComputerAccess.focusBlock(window.pid) { throw block }
        guard ownsDesktop(owner) else { throw CancellationError() }
        showOverlay()
        _ = try await control.prepare(owner: owner, bundleID: bundleID, app: name, window: window,
            requirement: .activate, asks: !config.computerUse.isAutonomous, hideFromSharing: config.hideFromSharing)
        guard ownsDesktop(owner) else { throw CancellationError() }
        if let window { guard try await clickWindows(window).first != nil else { throw DesktopBlock.changed } }
        try await MacApps.open(bundleID: bundleID)
    }

    private func visibleWindow(for bundleID: String, preferred: Task<ComputerWindow?, Never>?) async throws -> ComputerWindow? {
        let captured = await preferred?.value
        try Task.checkCancellation()
        let windows = try await ComputerAccess.windows(in: [bundleID], screenshot: false)
        guard let captured, captured.bundleID == bundleID else { return windows.first }
        if windows.contains(captured) { return captured }
        try Task.checkCancellation()
        guard try await ComputerAccess.windows(in: [bundleID], screenshot: false).contains(captured) else {
            throw DesktopBlock.changed
        }
        return captured
    }

    private func resolveWindow(
        for bundleID: String, preferred: Task<ComputerWindow?, Never>?, owner: UUID, activate: Bool = false
    ) async throws -> ComputerWindow? {
        guard config.computerUse.allows(bundleID) else { throw DesktopBlock.protectedApp }
        let existing = try await visibleWindow(for: bundleID, preferred: preferred)
        if !activate, let existing { return existing }
        let name = existing?.app ?? MacApps.list().first { $0.id == bundleID }?.name ?? "the app"
        try await openApp(bundleID, name: name, owner: owner, window: existing)
        for _ in 0..<24 {
            guard ownsDesktop(owner) else { throw CancellationError() }
            if let window = try await ComputerAccess.windows(in: [bundleID], screenshot: false).first { return window }
            try await Task.sleep(for: .milliseconds(150))
        }
        return nil
    }

    private func cancelLocalTurn(stopped: Bool = false) {
        if stopped { clearQueue() }
        if let id = localActionID {
            control.finish(id)
            if stopped { localStop?() }
        }
        localStop = nil
        localID = UUID()
        localActionID = nil
        localActivity = nil
        inFlightContinuousDecision = nil
        localTurn?.cancel()
        localComputer?.stop()
        localComputer = nil
        localTurn = nil
        localBuffer.stop()
        preparation?.cancel()
        preparation = nil
        for approval in approvals where approval.assistantRequest == nil { answer(approval.id, approved: false) }
        updateStopGesture()
    }

    private func prepareClick(_ hint: SpeculationHint, focused: Task<ComputerWindow?, Never>?) async {
        let id = localID
        let window = await focused?.value
        guard !Task.isCancelled, localID == id, localTurn == nil else { return }
        guard hint.needsDesktop, let window, hint.appID == nil || hint.appID == window.bundleID,
            config.computerUse.allows(window.bundleID), config.computerUse.allowInteraction,
            NSWorkspace.shared.frontmostApplication?.processIdentifier == window.pid
        else {
            preparation?.cancel()
            preparation = nil
            return
        }
        let safe = await ComputerAccess.focusBlock(window.pid) == nil
        guard !Task.isCancelled, localID == id, localTurn == nil,
            speech == .listening(.assistant) || assistantListening else { return }
        if safe, preparation?.window == window { return }
        preparation?.cancel()
        preparation = nil
        guard safe else { return }
        preparation = ClickPreparation(window: window, settings: config.computerUse,
            hideFromSharing: config.hideFromSharing, executable: ComputerAccess.helper,
            authorized: { [weak self] in
                guard NSWorkspace.shared.frontmostApplication?.processIdentifier == window.pid else { return false }
                return (try? await self?.clickWindows(window).first) != nil
            })
    }

    private func clickWindows(_ window: ComputerWindow) async throws -> [ComputerWindow] {
        try Task.checkCancellation()
        guard config.computerUse.allows(window.bundleID), config.computerUse.allowInteraction else {
            throw DesktopBlock.protectedApp
        }
        let windows = try await ComputerAccess.windows(in: [window.bundleID], screenshot: false)
        guard windows.first(where: { $0.pid == window.pid }) == window else { return [] }
        if let block = await ComputerAccess.focusBlock(window.pid) { throw block }
        try Task.checkCancellation()
        return [window]
    }

    func askAssistant(_ text: String) {
        if speech == .transcribing(.assistant) { cancelSpeech() }
        askAssistant(text, focused: focusedWindow())
    }

    private func askAssistant(
        _ text: String,
        focused: Task<ComputerWindow?, Never>?,
        voice: HistoryEvent.Attempt.Speech? = nil,
        retrying: Card? = nil,
        continuousMode: Bool = false,
        preparedApps: [DecisionApp]? = nil,
        speechSpan: (startedAt: ContinuousClock.Instant, endedAt: ContinuousClock.Instant)? = nil,
        latest: String? = nil
    ) {
        let predecessor = assistantRequest?.id
        let busy = predecessor != nil || localTurn != nil
        let prepared = voice == nil ? nil : preparation
        if prepared != nil { preparation = nil }
        let typed = voice == nil && !continuousMode
        // A yes to nothing would otherwise start the running task over.
        let yesToNothing = continuousMode && predecessor != nil && pendingQuestion == nil && AppConfirmation.plainAnswer(text) == true
        if retrying == nil, answersPrompt(text, spokenAt: typed ? .now : speechSpan?.startedAt) || yesToNothing {
            prepared?.cancel()
            return
        }
        cancelLocalTurn()
        let id = localID
        let routesLocally = retrying == nil && config.localRouting && decider != nil
        if retrying == nil, let question = pendingQuestion {
            if pendingConfirmation != nil {
                if resolveLocalConfirmation(text, voice: voice, clearOnUnrelated: !(continuousMode && routesLocally)) {
                    prepared?.cancel()
                    return
                }
            } else if let choice = question.choice(for: text) {
                prepared?.cancel()
                choose(choice, for: question, focused: focused, voice: voice)
                return
            } else if !(continuousMode && routesLocally) {
                prepared?.cancel()
                replyToQuestion(question, text: text, focused: focused, voice: voice)
                return
            }
        }
        let question = continuousMode ? pendingQuestion : nil
        if routesLocally, let decider {
            let started = ContinuousClock.now
            let apps = decisionApps(reusing: preparedApps)
            let moment = decisionMoment(apps: apps, continuousMode: continuousMode, busy: busy)
            let computerUseAllowed = moment.computerUseAllowed
            if !continuousMode { localActivity = "Thinking…" }
            if continuousMode, !ContinuousUtteranceMerger.isUrgentStop(text) {
                let now = ContinuousClock.now
                let span = speechSpan ?? (now, now)
                inFlightContinuousDecision = (text, latest, span.startedAt, span.endedAt, focused)
            } else {
                inFlightContinuousDecision = nil
            }
            localTurn = Task {
                defer {
                    prepared?.cancel()
                    if localID == id {
                        control.finish(id)
                        localStop = nil
                        localActionID = nil
                        localActivity = nil
                        inFlightContinuousDecision = nil
                        localTurn = nil
                        localBuffer.stop()
                        updateStopGesture()
                        startNextQueuedRequest()
                    }
                }
                guard !Task.isCancelled else { return }
                let window = await decisionWindow(focused, in: moment)
                guard !Task.isCancelled else { return }
                let mode: RoutingLog.Mode = continuousMode ? .continuous : voice == nil ? .typed : .held
                @MainActor func decide(settled: Bool) async -> (DecisionResult, UUID) {
                    let outcome = await self.decide(text, latest: settled ? nil : latest, settled: settled, at: moment, in: window, with: decider)
                    let routingID = UUID()
                    logRouting { try $0.decision(outcome, id: routingID, mode: mode, config: self.config) }
                    return (outcome, routingID)
                }
                var (outcome, routingID) = await decide(settled: false)
                if outcome.latestOnly, let latest, !Task.isCancelled {
                    if case .scratch = outcome.decision {} else if text.hasSuffix(latest) { keep([String(text.dropLast(latest.count))], audio: []) }
                    askAssistant(latest, focused: focused, voice: voice, continuousMode: continuousMode, preparedApps: apps)
                    return
                }
                let resumed = continuousMode && question == nil && !outcome.afterCurrent ? resumedSpeech.request : nil
                // The rules only set aside fragments and commands. d1 can't tell that a few loose words finish a sentence.
                if resumed != nil, outcome.decision == .ignore, outcome.source != "rules" {
                    outcome = DecisionResult(decision: .delegate, source: "continued", confidence: 1, latencyMs: outcome.latencyMs)
                }
                var continuing = resumed
                if let wait = outcome.wait, !Task.isCancelled {
                    if let explanation, .now < explanation.until { continuing = explanation.text }
                    // Speaking again cancels this turn and joins the new words to these.
                    do { try await Task.sleep(for: wait) } catch { return }
                    if outcome.decision == .ignore, !outcome.thenDelegates { (outcome, routingID) = await decide(settled: true) }
                    guard !Task.isCancelled else { return }
                    if outcome.thenDelegates, predecessor != nil, question == nil, continuing == nil {
                        // Going through would replace the running task, so ask when it may have been talk in the room.
                        return askAboutSpeech(text, focused: focused)
                    }
                    if outcome.decision == .ignore, outcome.thenDelegates || resumed != nil {
                        outcome = DecisionResult(decision: .delegate, source: "continued", confidence: 1, latencyMs: outcome.latencyMs)
                    }
                    if outcome.decision == .delegate {
                        explanation = ([continuing, text].compactMap(\.self).joined(separator: " "), .now + .seconds(20))
                    }
                }
                if localID == id { inFlightContinuousDecision = nil }
                guard !Task.isCancelled else { return }
                if outcome.repeats, let repeatable { outcome = repeatable }
                if case .sendAnnotation(let id, let name, let submit) = outcome.decision {
                    let line = annotationNote(for: "annotation")
                    outcome = DecisionResult(
                        decision: line.map { .typeInApp(appID: id, appName: name, target: nil, text: $0, submit: submit) }
                            ?? .reply("There’s no annotation yet."),
                        source: outcome.source, confidence: outcome.confidence, latencyMs: outcome.latencyMs)
                }
                if case .ignore = outcome.decision {} else if localActivity == nil { localActivity = "Thinking…" }
                if case .standby = outcome.decision {
                    // A question stays up for a click or the user's return.
                } else if question != nil, outcome.decision == .stopListening || outcome.decision == .confirmApp(.quitHexpert) {
                    dismissQuestion()
                } else if let question, pendingQuestion == question {
                    switch outcome.decision {
                    case .ignore:
                        return
                    case .stopAction:
                        dismissQuestion()
                        return
                    case .scratch:
                        dismissQuestion()
                    case .reply:
                        break
                    case _ where pendingConfirmation != nil:
                        if resolveLocalConfirmation(text, voice: voice, clearOnUnrelated: true) { return }
                        askAssistant(
                            text, focused: focused, voice: voice, continuousMode: continuousMode,
                            preparedApps: preparedApps, speechSpan: speechSpan)
                        return
                    case .openApp, .dictate:
                        if heldSpeech == nil { dismissQuestion() }
                    default:
                        replyToQuestion(question, text: text, focused: focused, voice: voice)
                        return
                    }
                }
                if outcome.afterCurrent, let predecessor {
                    conversation.enqueue(text, voice: voice, after: predecessor)
                    return
                }
                let handled = await handleLocalDecision(
                    outcome, text: text, focused: focused, voice: voice, started: started, decider: decider, prepared: prepared,
                    routingID: routingID)
                if !handled, !Task.isCancelled {
                    var targetFocused = focused
                    var desktopHint = false
                    if computerUseAllowed, !outcome.connector, case .delegate = outcome.decision {
                        let hint = await decider.speculate(text: text, apps: apps, computerUseAllowed: true)
                        guard !Task.isCancelled else { return }
                        desktopHint = hint.needsDesktop
                        if let request = outcome.desktopRequest, let name = request.contextWindow {
                            if !desktopHint, !request.needsDesktop {
                                desktopHint = await window.matches?(name) == true
                                guard !Task.isCancelled else { return }
                            }
                        } else if let appID = hint.appID, self.config.computerUse.allows(appID) {
                            let resolved = try? await visibleWindow(for: appID, preferred: focused)
                            guard !Task.isCancelled else { return }
                            targetFocused = Task { resolved }
                        }
                    }
                    if continuousMode { resumedSpeech.requestSent(text, endedAt: speechSpan?.endedAt ?? .now) }
                    dispatchToAssistant(text, focused: targetFocused, voice: voice, apps: apps,
                                        continuing: continuing, connector: outcome.connector, desktopHint: desktopHint,
                                        desktopRequest: outcome.desktopRequest,
                                        navigates: outcome.windowTarget != nil)
                }
            }
            updateStopGesture()
            return
        }
        prepared?.cancel()
        dispatchToAssistant(text, focused: focused, voice: voice, retrying: retrying)
    }

    /// What the local router is told about the moment besides the words.
    private struct DecisionMoment {
        let apps: [DecisionApp]
        let focusedApp: String?
        let computerUseAllowed: Bool
        let recordingActive: Bool
        let continuousMode: Bool
        let busy: Bool
        let recentReply: Bool
        let inConversation: Bool
        let exchange: (request: String, reply: String?)?
        let awaitingAnswer: Bool
        let justReturned: Bool
    }

    private struct DecisionWindow {
        let title: String?
        let text: String?
        let matches: (@Sendable (String) async -> Bool)?
    }

    private func decisionMoment(apps: [DecisionApp], continuousMode: Bool, busy: Bool) -> DecisionMoment {
        let sinceReply = lastAssistantReplyAt.map { ContinuousClock.now - $0 }
        return DecisionMoment(
            apps: apps, focusedApp: NSWorkspace.shared.frontmostApplication?.localizedName,
            computerUseAllowed: config.computerUse.hasAccess && config.computerUse.allowInteraction,
            recordingActive: recordingPhase == .recording, continuousMode: continuousMode, busy: busy,
            recentReply: sinceReply.map { $0 < .seconds(20) } ?? false,
            inConversation: busy || sinceReply.map { $0 < .seconds(180) } ?? false,
            exchange: lastExchange(), awaitingAnswer: continuousMode && pendingQuestion != nil,
            justReturned: continuousMode && returnedAt.map { ContinuousClock.now - $0 < .seconds(20) } ?? false)
    }

    private func decisionWindow(_ focused: Task<ComputerWindow?, Never>?, in moment: DecisionMoment) async -> DecisionWindow {
        let window = await focused?.value
        var text: String?
        if !Task.isCancelled, !config.privateMode, moment.computerUseAllowed, let window, config.computerUse.allows(window.bundleID) {
            if assistantRequest == nil {
                _ = liveWindowBuffer.track(window, settings: config.computerUse, continuous: assistantListening)
            }
            // Non-blocking read of cached OCR so Vision cold-start never stalls local routing.
            text = await liveWindowBuffer.screenContext(for: window, onDemand: false)?.visibleText
        }
        let settings = config.computerUse
        guard !config.privateMode, moment.computerUseAllowed, settings.autonomy == .autonomous else {
            return DecisionWindow(title: window?.title, text: text, matches: nil)
        }
        return DecisionWindow(title: window?.title, text: text) { name in
            guard let windows = try? await ComputerAccess.windows(for: settings, screenshot: false) else { return false }
            return await LocalComputerAction.matchingWindow(name, in: windows, settings: settings) != nil
        }
    }

    private func decide(
        _ text: String, latest: String?, settled: Bool = false, at moment: DecisionMoment, in window: DecisionWindow, with decider: DecisionEngine
    ) async -> DecisionResult {
        await decider.decide(
            text: text, apps: moment.apps, focusedApp: moment.focusedApp, windowTitle: window.title, screenText: window.text,
            computerUseAllowed: moment.computerUseAllowed, allowLocalBatch: config.computerUse.autonomy == .autonomous,
            recordingActive: moment.recordingActive, meetingsEnabled: config.meetingsEnabled,
            continuousMode: moment.continuousMode, assistantBusy: moment.busy, recentAssistantReply: moment.recentReply,
            inConversation: moment.inConversation, lastExchange: moment.exchange,
            awaitingAnswer: moment.awaitingAnswer, addressed: moment.justReturned, latest: latest, settled: settled,
            annotationReady: annotator.saved != nil,
            macIntegrations: config.macIntegrations, matchesWindow: window.matches)
    }

    /// Asks the router about a phrase while the speaker pauses. It remembers the answer, so if they are done, the same
    /// question costs no time. Nothing is acted on or logged here, because they may go on.
    private func prepareDecision(on phrase: String, startedAt: ContinuousClock.Instant, apps: [DecisionApp]?) async {
        guard let decider, config.localRouting, !onStandby, !phrase.isEmpty else { return }
        if onCall {
            _ = await decider.addressed(phrase, continues: false, answering: promptIsShowing || pendingQuestion != nil)
            return
        }
        var merger = continuousMerger
        guard let text = merger.take(next: phrase, startedAt: startedAt).last else { return }
        let moment = decisionMoment(
            apps: decisionApps(reusing: apps), continuousMode: true, busy: assistantRequest != nil || localTurn != nil)
        let window = await decisionWindow(focusedWindow(), in: moment)
        _ = await decide(text, latest: phrase, at: moment, in: window, with: decider)
    }

    private var promptIsShowing: Bool { !approvals.isEmpty || control.status?.phase == .asking }

    /// Answers the approval on screen with a plain yes or no. Words that started before it appeared, or whose start isn't
    /// known, were about something else.
    private func answersPrompt(_ text: String, spokenAt: ContinuousClock.Instant?) -> Bool {
        guard let spokenAt, let approved = AppConfirmation.plainApproval(text) else { return false }
        guard let approval = approvals.first else { return control.answer(approved, spokenAt: spokenAt) }
        guard spokenAt > approval.shownAt else { return false }
        // A yes long after the agent stopped waiting is likelier to be for someone else, and Private Mode hides what's
        // being approved until it's reviewed. Both take a click.
        if !approved || !approval.deferred && !config.privateMode { answer(approval.id, approved: approved) }
        return true
    }

    private func assistantDrivesScreen(_ request: AssistantConversation.Request) -> Bool {
        request.activeChannel == .computerUse
            || cards.last { $0.id == request.id }?.channels.values.contains { $0.contains(.computerUse) } == true
    }

    private static func stuckMessage(_ step: LocalStep?, app: String) -> String {
        switch step {
        case .openApp(_, let name): "Couldn’t open \(name)."
        case .clickControl(let target): "Couldn’t find “\(target)” in \(app)."
        case .typeText: "There’s no empty text box in \(app) to type into."
        case .hotkey(_, _, let label): "\(app) didn’t respond to “\(label)”."
        case .scroll: "Couldn’t scroll in \(app)."
        case nil: "Couldn’t finish that in \(app)."
        }
    }

    private func handleLocalDecision(
        _ outcome: DecisionResult, text: String, focused: Task<ComputerWindow?, Never>?,
        voice: HistoryEvent.Attempt.Speech?, started: ContinuousClock.Instant, decider: DecisionEngine, prepared: ClickPreparation?,
        routingID: UUID
    ) async -> Bool {
        func showLocal(_ answer: Answer, reply: String, source: String = outcome.source, tellsAssistant: Bool = true) {
            guard !Task.isCancelled else { return }
            logRouting(answer, id: routingID)
            if case .done(let summary) = answer, tellsAssistant, !config.privateMode {
                localSince = Array((localSince + [(.now, "“\(text)” → \(summary)")]).suffix(5))
            }
            repeatable = answer.completed && outcome.isRepeatable ? outcome : nil
            lastAssistantReplyAt = .now
            let latency = ContinuousClock.now - started
            var card = Card(
                meeting: assistantLog(), request: .task(text), answers: ["local": answer], voice: voice, privateMode: config.privateMode)
            card.arrived = ["local"]
            card.latency = ["local": latency]
            cards.append(card)
            if answer.completed { replies.moveOn() }
            showOverlay()
            record(.request(.init(id: card.id, request: card.request, reasons: [], agents: ["local"])), meeting: card.meeting)
            let outcomeKind: HistoryEvent.Attempt.Outcome = switch answer {
            case .failed: .failed
            case .stopped: .stopped
            default: .answered
            }
            if !answer.completed { clearQueue() }
            let errText: String? = if case .failed(let msg) = answer { msg } else { nil }
            record(.attempt(.init(
                request: card.id, agent: "local", options: ["source": source], prompt: text,
                outcome: outcomeKind, text: reply, error: errText, firstWords: latency, duration: latency, speech: voice)),
                meeting: card.meeting)
        }

        let turnID = localID
        var targetApp: String?
        localStop = { showLocal(.stopped(""), reply: "") }
        func prepare(_ window: ComputerWindow, _ requirement: InputDelivery.Requirement) async throws -> InputDelivery {
            targetApp = window.app
            return try await prepareInput(window, requirement: requirement, owner: turnID)
        }

        func working(_ label: String) {
            if !Task.isCancelled, localID == turnID { localActivity = label }
        }

        func stopAgent() {
            if let active = assistantRequest { stopAssistantRequest(active.id) }
            dismissHighlight()
        }

        /// A local action runs beside the agent's task unless it drops that task, or both would drive the screen,
        /// in which case it waits for the agent's turn to end.
        func makeRoom(usesScreen: Bool = true) -> Bool {
            guard let active = assistantRequest, !outcome.interrupts else {
                stopAgent()
                return true
            }
            guard usesScreen, assistantDrivesScreen(active) else { return true }
            return !conversation.enqueue(text, voice: voice, after: active.id)
        }

        func stopLocal(_ error: any Error) -> Bool {
            guard !Task.isCancelled, localID == turnID else { return true }
            logger.error("Desktop action failed: \(error.localizedDescription, privacy: .private)")
            let message: String
            if let permission = error as? ComputerAccess {
                permission.request()
                message = "Allow \(permission.rawValue) in System Settings."
            } else {
                message = LocalComputerAction.failureMessage(error, app: targetApp)
            }
            showLocal(.failed(message), reply: "")
            return true
        }

        switch outcome.decision {
        case .delegate:
            if let app = outcome.opensApp, outcome.windowTarget == nil {
                localActionID = turnID
                working("Opening \(app.name)…")
                do {
                    try await openApp(app.id, name: app.name, owner: turnID)
                    if !config.privateMode { localSince.append((.now, "opened \(app.name) for this request")) }
                } catch {
                    logger.error("Leaving the app to the assistant: \(error.localizedDescription, privacy: .private)")
                }
                return false
            }
            guard let target = outcome.windowTarget, assistantRequest == nil, !config.privateMode,
                config.computerUse.autonomy == .autonomous else { return false }
            localActionID = turnID
            let settings = config.computerUse
            do {
                let window = try await LocalComputerAction.focus(
                    target, settings: settings,
                    windows: { try await ComputerAccess.windows(for: settings, screenshot: false) },
                    prepareInput: prepare, activate: ComputerAccess.raise)
                guard let window else { return false }
                try Task.checkCancellation()
                guard NSWorkspace.shared.frontmostApplication?.processIdentifier == window.pid else { throw DesktopBlock.changed }
                let reply = "Switched to \(window.displayName)."
                showLocal(.done(reply), reply: reply, source: "window")
                return true
            } catch {
                return stopLocal(error)
            }
        case .ignore:
            return true
        case .stopAction:
            stopAgent()
            return true
        case .scratch(let rest):
            requestWithdrawn = lastRequestAt != nil
            clearQueue()
            explanation = nil
            stopAgent()
            if let rest {
                let long = rest.split(separator: " ").count >= 20
                askAssistant(rest, focused: focused, voice: voice, continuousMode: assistantListening && long)
            } else {
                let reply = "Scratched. Start over when you’re ready."
                showLocal(.done(reply), reply: reply)
            }
            return true
        case .reply(let reply):
            showLocal(.done(reply), reply: reply)
            return true
        case .media(let request):
            if request.isVague, !CallActivity.othersArePlaying() { return true }
            guard makeRoom(usesScreen: request.opens) else { return true }
            localActionID = turnID
            do {
                if request.opens, let id = request.appID { try await openApp(id, name: request.appName ?? id, owner: turnID) }
                guard let reply = try MediaControl.run(request) else { return false }
                showLocal(.done(reply), reply: reply)
            } catch let error as MediaControl.Failure {
                showLocal(.failed(error.localizedDescription), reply: "")
            } catch {
                return stopLocal(error)
            }
            return true
        case .standby(let first):
            guard assistantListening else { return false }
            beginStandby()
            if let first {
                askAssistant(first, focused: focused, voice: voice)
            } else {
                let reply = "Okay, I’ll be quiet until you’re back."
                showLocal(.done(reply), reply: reply, tellsAssistant: false)
            }
            return true
        case .stopListening:
            stopContinuousAssistant()
            keep([text], audio: [])
            return true
        case .dictate(let appID, let appName, let rest):
            guard assistantListening else { return false }
            if let appID, NSWorkspace.shared.frontmostApplication?.bundleIdentifier != appID {
                working("Opening \(appName ?? "the app")…")
                do {
                    try await MacApps.open(bundleID: appID)
                    for _ in 0..<20 where NSWorkspace.shared.frontmostApplication?.bundleIdentifier != appID {
                        try await Task.sleep(for: .milliseconds(100))
                    }
                } catch {
                    return stopLocal(error)
                }
            }
            guard let app = NSWorkspace.shared.frontmostApplication, appID == nil || app.bundleIdentifier == appID else {
                showLocal(.failed("\(appName ?? "The app") didn’t come to the front, so dictation didn’t start."), reply: "")
                return true
            }
            dictationTimeout?.cancel()
            dictation = VoiceDictation(pid: app.processIdentifier, app: app.localizedName ?? appName ?? "this app")
            endDictationWhenQuiet()
            if let rest, let command = await dictate(rest) {
                askAssistant(command, focused: focused, voice: voice, continuousMode: true)
            }
            return true
        case .integration(let action):
            guard makeRoom(usesScreen: false) else { return false }
            runIntegration(action, text: text, source: outcome.source, voice: voice, started: started, routingID: routingID)
            return true
        case .desktopBatch(let plan):
            guard config.localRouting, config.computerUse.autonomy == .autonomous,
                config.computerUse.hasAccess, config.computerUse.allowInteraction else { return false }
            guard makeRoom() else { return true }
            localActionID = turnID
            targetApp = MacApps.list().first { $0.id == plan.app }?.name
            working("Working…")
            let settings = config.computerUse
            do {
                let host = try ComputerUse(
                    config: config, limitedProviders: [], executable: ComputerAccess.helper, localPlan: plan,
                    windows: { try await ComputerAccess.windows(for: settings, screenshot: $0) },
                    openApp: { id in
                        guard self.localID == turnID, self.config.computerUse.allows(id) else { throw CancellationError() }
                        _ = try await self.resolveWindow(for: id, preferred: nil, owner: turnID)
                        return id
                    },
                    approve: { _ in false })
                localComputer = host
                defer {
                    host.stop()
                    if localComputer === host { localComputer = nil }
                }
                host.canDrive = { try await self.clickWindows($0).first != nil }
                host.emptyEditor = { await ComputerAccess.emptyEditor(in: $0, frame: $1) }
                host.onTrackWindow = { window in
                    guard self.localID == turnID else { return nil }
                    return self.localBuffer.track(window, settings: self.config.computerUse)
                }
                host.prepareInput = prepare
                let summary = try await host.runLocalPlan(engine: decider)
                showLocal(.done(summary), reply: summary)
            } catch is CancellationError {
                if localID == turnID { showLocal(.stopped(""), reply: "") }
            } catch {
                return stopLocal(error)
            }
            return true
        case .plan, .typeInApp, .scrollWindow:
            guard let (localTask, cloudTask) = outcome.decision.workflow,
                config.computerUse.hasAccess, config.computerUse.allowInteraction,
                localTask.allSatisfy({ step in
                    if case .openApp(let id, _) = step { return config.computerUse.allows(id) }
                    return true
                })
            else {
                showLocal(.failed("Computer Use isn’t allowed for this request."), reply: "")
                return true
            }
            guard makeRoom() else { return true }
            localActionID = localID
            working("Working…")
            let settings = config.computerUse
            let hideFromSharing = config.hideFromSharing
            do {
                let initial = await focused?.value
                targetApp = initial?.app
                let taskOutcome = try await LocalComputerAction.runTask(
                    engine: decider, steps: localTask, handoff: cloudTask != nil,
                    initialWindow: initial, settings: settings, hideFromSharing: hideFromSharing,
                    executable: ComputerAccess.helper,
                    observe: { self.localBuffer.track($0, settings: self.config.computerUse) },
                    quickPick: { await decider.pickControl(query: $0, controls: $1, rulesOnly: true) },
                    focusedWindows: { try await self.clickWindows($0) },
                    openApp: { id in
                        guard self.localID == turnID, self.config.computerUse.allows(id) else { throw CancellationError() }
                        let window = try await self.resolveWindow(for: id, preferred: focused, owner: turnID)
                        targetApp = window?.app
                        return window
                    },
                    pick: { q, controls in await decider.pickControl(query: q, controls: controls) },
                    windows: { id in
                        try Task.checkCancellation()
                        guard self.config.computerUse.allows(id), self.config.computerUse.allowInteraction else { return [] }
                        let windows = try await ComputerAccess.windows(in: [id], screenshot: false)
                        try Task.checkCancellation()
                        return windows
                    },
                    approve: { [weak self] req in (try? await self?.requestApproval(req, fromAssistant: false)) ?? false },
                    dismissDialogs: { ComputerAccess.dismissBlockingDialogs(pid: $0) },
                    prepareInput: prepare, terminals: terminals)
                try Task.checkCancellation()
                switch taskOutcome {
                case .completed(let summary, _, _):
                    if case .typeInApp(_, _, _, let typed, true) = outcome.decision, typed == annotator.latest?.handOff { annotator.close() }
                    showLocal(.done(summary), reply: summary)
                case .handoff(let win, let summary):
                    guard let cloudTask, !cloudTask.isEmpty else { return true }
                    let nextFocused: Task<ComputerWindow?, Never>? = win.map { w in Task { w } } ?? focused
                    dispatchToAssistant(cloudTask, focused: nextFocused, voice: voice, localPrep: summary)
                case .declined: clearQueue()
                case .notAllowed:
                    showLocal(.failed("Computer Use isn’t allowed for this request."), reply: "")
                case .partial where localID == turnID && outcome.decision.onlyScrolls:
                    dispatchToAssistant(text, focused: focused, voice: voice)
                case .partial(let window, let completed):
                    let stuck = localTask.indices.contains(completed.count) ? localTask[completed.count] : nil
                    showLocal(.failed(Self.stuckMessage(stuck, app: window?.app ?? "that app")), reply: "")
                }
                return true
            } catch is CancellationError {
                if localID == turnID { showLocal(.stopped(""), reply: "") }
                return true
            } catch where !Task.isCancelled && localID == turnID && outcome.decision.onlyScrolls && LocalComputerAction.isUnconfirmed(error) {
                // Some pages never show that they moved. The assistant can look, and scrolling twice harms nothing.
                dispatchToAssistant(text, focused: focused, voice: voice)
                return true
            } catch {
                return stopLocal(error)
            }
        case .openApp(let id, let name):
            guard makeRoom() else { return true }
            localActionID = turnID
            targetApp = name
            working("Opening \(name)…")
            do {
                try await openApp(id, name: name, owner: turnID)
                showLocal(.done("Opened \(name)."), reply: "Opened \(name).")
            } catch {
                return stopLocal(error)
            }
            return true
        case .openInApp(_, _, let target), .clickControl(let target):
            guard config.computerUse.hasAccess, config.computerUse.allowInteraction else { return false }
            guard makeRoom() else { return true }
            localActionID = localID
            working("Finding “\(target)”…")
            do {
                let window: ComputerWindow?
                if case .openInApp(let id, _, _) = outcome.decision {
                    guard config.computerUse.allows(id) else { throw DesktopBlock.protectedApp }
                    window = try await resolveWindow(for: id, preferred: focused, owner: turnID)
                } else {
                    window = await focused?.value
                }
                try Task.checkCancellation()
                guard let window, config.computerUse.allows(window.bundleID) else { return false }
                targetApp = window.app
                let clickOutcome = try await LocalComputerAction.click(
                    engine: decider, window: window, query: target, settings: config.computerUse, hideFromSharing: config.hideFromSharing,
                    executable: ComputerAccess.helper, preparation: prepared,
                    changes: localBuffer.track(window, settings: config.computerUse),
                    focus: ComputerAccess.focusedFrame(pid: window.pid),
                    quickPick: { await decider.pickControl(query: $0, controls: $1, rulesOnly: true) },
                    pick: { q, controls in
                        await decider.pickControl(query: q, controls: controls, rulesOnly: outcome.source == "choice")
                    },
                    windows: { try await self.clickWindows(window) },
                    approve: { [weak self] request in (try? await self?.requestApproval(request, fromAssistant: false)) ?? false },
                    prepareInput: prepare)
                switch clickOutcome {
                case .clicked(let label, let appName, let source):
                    let reply = "Clicked “\(label)” in \(appName)."
                    showLocal(.done(reply), reply: reply, source: source)
                    return true
                case .declined, .notAllowed:
                    clearQueue()
                    return true
                case .noMatch: return false
                }
            } catch is CancellationError {
                if localID == turnID { showLocal(.stopped(""), reply: "") }
                return true
            } catch {
                return stopLocal(error)
            }
        case .openURL(let url, let site, let query):
            guard makeRoom() else { return true }
            guard NSWorkspace.shared.open(url) else { return false }
            let reply = "Searched \(site) for “\(query)”."
            showLocal(.done(reply), reply: reply)
            return true
        case .quitApp(let id, let name, let force):
            guard makeRoom(usesScreen: false) else { return false }
            if force || !config.computerUse.isAutonomous && outcome.source != "confirmed" {
                let request = ApprovalRequest(
                    summary: "Stop \(name)?", verb: "Stop", requestID: UUID().uuidString)
                guard (try? await requestApproval(request, fromAssistant: false)) == true else { return true }
            }
            working("Stopping \(name)…")
            do {
                let stopped = try await MacApps.quit(bundleID: id, force: force)
                let message = stopped ? "Stopped \(name)." : "\(name) wasn’t running."
                showLocal(.done(message), reply: message)
            } catch {
                logger.error("Quit \(id, privacy: .public) failed: \(error.localizedDescription, privacy: .public)")
                showLocal(.failed("\(name) didn’t stop. Try quitting it from its menu."), reply: "")
            }
            return true
        case .confirmApp(let confirmation):
            pendingConfirmation = (confirmation, voice)
            pendingQuestion = confirmation.userQuestion
            showOverlay()
            return true
        case .startAnnotation:
            guard config.annotations else {
                showLocal(.done("Turn on Annotations in Settings › Labs first."), reply: "")
                return true
            }
            if !annotator.isActive { toggleAnnotation() }
            return true
        case .stopAnnotation, .sendAnnotation:
            return true
        case .startRecording:
            guard config.meetingsEnabled else { return false }
            if recordingPhase == .recording {
                showLocal(.done("Already recording."), reply: "Already recording.")
                return true
            }
            let request = ApprovalRequest(
                summary: "Start recording this meeting?", verb: "Record", requestID: UUID().uuidString)
            guard (try? await requestApproval(request, fromAssistant: false)) == true else { return true }
            toggleRecording()
            return true
        case .stopRecording:
            guard config.meetingsEnabled else { return false }
            if recordingPhase == .recording {
                stopRecording()
                showLocal(.done("Stopped recording."), reply: "Stopped recording.")
            } else {
                showLocal(.done("No active recording."), reply: "No active recording.")
            }
            return true
        }
    }

    func approve(_ request: ApprovalRequest) async throws -> Bool {
        try await requestApproval(request, fromAssistant: true)
    }

    private func runIntegration(
        _ action: LocalIntegration, text: String, source: String,
        voice: HistoryEvent.Attempt.Speech?, started: ContinuousClock.Instant, routingID: UUID
    ) {
        let card = Card(meeting: assistantLog(), request: .task(text), answers: ["local": .waiting], voice: voice, privateMode: config.privateMode)
        let request = conversation.begin(card.id, agent: "local")
        conversation.start(card.id)
        cards.append(card)
        record(.request(.init(id: card.id, request: card.request, reasons: [], agents: ["local"])), meeting: card.meeting)
        showOverlay()
        integrationTurn = Task {
            let answer: Answer
            var reply = ""
            do {
                reply = try await action.run(with: ActionsMCP(approver: self), requestID: request.toolID) { label in
                    guard self.conversation.authorizeTool(request.toolID) else { throw CancellationError() }
                    self.showActivity(label, for: card.id, agent: "local")
                }
                try Task.checkCancellation()
                answer = .done(reply)
            } catch {
                answer = Task.isCancelled || error is CancellationError ? .stopped("") : .failed(error.localizedDescription)
            }
            logRouting(answer, id: routingID)
            arrived(card: card.id, agent: "local", after: .now - started)
            if answer.completed { replies.moveOn() }
            finish(answer, card: card, agent: "local", prompt: text, options: ["source": source],
                text: reply, firstWords: reply.isEmpty ? nil : .now - started, asked: started)
            if assistantRequest?.id == card.id {
                integrationTurn = nil
                endAssistantRequest(card.id, completed: answer.completed)
            }
        }
    }

    private func showActivity(_ label: String?, for id: UUID, agent: String) {
        conversation.showActivity(label, for: id)
        guard let channel = ToolActivity.channel(forActivity: label),
            let index = cards.firstIndex(where: { $0.id == id }),
            cards[index].channels[agent]?.contains(channel) != true else { return }
        cards[index].channels[agent, default: []].append(channel)
    }

    private func dispatchToAssistant(
        _ text: String,
        focused: Task<ComputerWindow?, Never>?,
        voice: HistoryEvent.Attempt.Speech? = nil,
        retrying: Card? = nil,
        localPrep: String? = nil,
        apps: [DecisionApp]? = nil,
        answering: String? = nil,
        continuing: String? = nil,
        connector: Bool = false,
        desktopHint: Bool = false,
        desktopRequest: DecisionResult.DesktopRequest? = nil,
        navigates: Bool = false,
        wake: Wake? = nil
    ) {
        lastRequestAt = .now
        repeatable = nil
        let withdrawn = requestWithdrawn
        requestWithdrawn = false
        dismissHighlight()
        if integrationTurn != nil, let active = assistantRequest { stopAssistantRequest(active.id) }
        if retrying == nil, startupFailure != nil {
            limitedProviders.removeAll()
            connectAssistant()
        }
        if retrying == nil { refreshAfterErasing() }
        let spec = assistantAgent
        let id = spec?.id ?? "assistant"
        let card = retrying ?? Card(meeting: assistantLog(), request: .task(wake?.title ?? text), answers: [id: .waiting], voice: voice,
                                    privateMode: config.privateMode, unprompted: wake != nil, desktopRequest: desktopRequest, navigates: navigates)
        if let index = cards.lastIndex(where: { $0.id == card.id }) {
            cards[index].answers = [id: .waiting]
        } else {
            cards.append(card)
            record(.request(.init(id: card.id, request: card.request, reasons: [], agents: [id])), meeting: card.meeting)
        }
        guard let spec, assistantState == .ready || assistantState == .starting else {
            let reason: String =
                if !config.agents.contains(where: \.enabled) { "No provider is turned on." }
                else if case .failed(let message) = assistantState { message }
                else { "Turn on a provider in Settings to use the assistant." }
            clearQueue()
            return setAnswer(.failed(reason), card: card.id, agent: id)
        }
        let asked = ContinuousClock.now
        let previous = assistantTurn
        let prior = assistantRequest
        if let prior {
            previous?.cancel()
            endAssistantRequest(prior.id, completed: pendingQuestion?.requestID == prior.toolID, replaced: true)
        }
        let request = conversation.begin(card.id, agent: id, text: card.privateMode ? "" : text, usesTools: wake?.report == nil, replacing: prior)
        let since = config.privateMode ? [] : localSince.filter { ContinuousClock.now - $0.at < .seconds(600) }.map(\.text)
        localSince = []
        let date = Date.now
        let requestID = actionServers.isEmpty ? nil : request.toolID
        let recovering = assistantState == .starting
        let review: AgentSession.ConnectorReview?
        if connector {
            review = { [weak self] summary in
                let approval = ApprovalRequest(summary: summary, verb: "Allow Once", requestID: request.toolID)
                return (try? await self?.requestApproval(approval, fromAssistant: true, canDefer: false)) ?? false
            }
        } else {
            review = nil
        }
        func cutOffReply() -> String? {
            guard let prior, let card = cards.first(where: { $0.id == prior.id }), !card.privateMode else { return nil }
            return switch card.answers[prior.agent] {
            case .streaming(let text), .stopped(let text): text
            default: nil
            }
        }
        func bindSession() throws -> AgentSession {
            guard !Task.isCancelled, assistantRequest?.id == card.id else { throw AgentError.cancelled }
            if let startupFailure { throw startupFailure }
            if case .failed(let message) = assistantState { throw AgentError.rpc(message) }
            guard let assistant, assistantState == .ready else { throw AgentError.cancelled }
            if !connector, conversation.allowsTools(request.toolID) {
                computer?.beginTurn(requestID: request.toolID, focused: focused, privateMode: config.privateMode || card.privateMode,
                                    desktopRequest: card.desktopRequest)
            }
            return assistant
        }
        assistantTurn = Task {
            @MainActor func canUseVisualGrounding() -> Bool {
                !Task.isCancelled && self.assistantRequest?.id == card.id
                    && !connector && !self.config.privateMode && !card.privateMode
                    && self.config.computerUse.hasAccess && self.config.computerUse.autonomy == .autonomous
            }
            @MainActor func gatherVisuals(
                for session: AgentSession, desktop: Bool
            ) async throws -> (screenContext: String?, openWindows: [String], image: AgentSession.PromptImage?) {
                guard desktop, canUseVisualGrounding() else { return (nil, [], nil) }
                let front = if let focusedTask = focused { await focusedTask.value } else { nil as ComputerWindow? }
                guard canUseVisualGrounding() else { return (nil, [], nil) }
                let allowedWindows = (try? await ComputerAccess.windows(for: config.computerUse, screenshot: false)) ?? []
                guard canUseVisualGrounding() else { return (nil, [], nil) }
                let window = try await computer?.initialWindow(in: allowedWindows, front: front)
                guard canUseVisualGrounding() else { return (nil, [], nil) }
                let activeID = card.desktopRequest?.focusWindow == true ? window?.id ?? front?.id : front?.id
                let openWindows = OpenWindowsContext.summarize(allowedWindows, focusedID: activeID)
                guard let window, config.computerUse.allows(window.bundleID) else {
                    return (nil, openWindows, nil)
                }
                // Track after bindSession()'s computer.beginTurn() reset so typed, held, and continuous turns share one fresh state.
                _ = liveWindowBuffer.track(window, settings: config.computerUse, continuous: true)
                let providerSupportsImage = await session.supportsImage
                guard canUseVisualGrounding() else { return (nil, [], nil) }
                var contextText = "[window_id=\(window.id)] \(window.displayName)"
                if let ctx = await liveWindowBuffer.screenContext(for: window, onDemand: !providerSupportsImage),
                    canUseVisualGrounding(), let visible = ctx.visibleText, !visible.isEmpty {
                    contextText += ": \(visible)"
                }
                var image: AgentSession.PromptImage?
                if canUseVisualGrounding(), providerSupportsImage,
                    let jpeg = await liveWindowBuffer.captureJPEG(for: window), canUseVisualGrounding()
                {
                    image = AgentSession.PromptImage(data: jpeg)
                }
                guard canUseVisualGrounding() else { return (nil, [], nil) }
                return (contextText, openWindows, image)
            }
            let habits = config.rememberWork && !connector ? habits : []
            let reminders = config.rememberWork && !connector && !config.privateMode && !card.privateMode && Prompts.saysToSendIt(text)
                ? Prompts.sendReminders(text, after: await finishedRequests(), since: ConfigFile.habits.changedAt) : 0
            let annotation = connector || wake != nil ? nil : annotationNote(for: text)
            var prompt = wake?.report ?? Prompts.task(
                text, at: date, requestID: requestID, interrupted: recovering ? request.lastSubmitted : nil,
                localPrep: retrying == nil ? localPrep : nil, answering: answering, continuing: continuing, during: request.unfinished, cutOff: cutOffReply(), withdrawn: withdrawn, localSince: since,
                habits: habits, sendReminders: reminders, annotation: annotation, replies: config.privateMode || card.privateMode ? [] : replySummaries(), privateMode: config.privateMode || card.privateMode, connector: connector)
            await previous?.value
            if assistantState == .starting { await assistantStartup?.value }
            var spec = handOver(card.id, from: spec)
            conversation.start(card.id)
            var failure: (any Error)?
            var producedOutput = false
            var completed = false
            do {
                var session = try bindSession()
                let desktop = !connector && wake?.report == nil && config.computerUse.hasAccess
                    && (desktopHint || card.desktopRequest?.needsDesktop == true || isDesktopTask(text, apps: apps))
                // Switching models makes the provider read the whole session again, and a follow-up to work in an app
                // belongs with the model that did it.
                let onDesktopModel = desktop || lastDesktopRequestAt.map { ContinuousClock.now - $0 < .seconds(300) } ?? false
                let complexDesktop = onDesktopModel && isComplexDesktopTask(text)
                defer { if desktop { lastDesktopRequestAt = .now } }
                await applyAssistantOptions(to: session, spec: spec, forDesktop: onDesktopModel, preserveEffort: complexDesktop)
                guard !Task.isCancelled, assistantRequest?.id == card.id else { throw AgentError.cancelled }
                let updates: AsyncThrowingStream<AgentSession.Update, any Error>
                do {
                    // Finish cancelling any unsteerable active turn BEFORE gathering visuals & privacy state.
                    if await session.needsCancelBeforeRedirect(hasReview: review != nil) {
                        guard await session.cancelTurn() else { throw AgentSession.UnsentCorrection() }
                        guard !Task.isCancelled, assistantRequest?.id == card.id else { throw AgentError.cancelled }
                    }
                    let visuals = try await gatherVisuals(for: session, desktop: desktop)
                    guard !Task.isCancelled, assistantRequest?.id == card.id else { throw AgentError.cancelled }
                    let isPrivateNow = config.privateMode || card.privateMode
                    let allowVisualsNow = canUseVisualGrounding()
                    if wake?.report == nil {
                        prompt = Prompts.task(
                            text, at: date, requestID: requestID, interrupted: recovering ? request.lastSubmitted : nil,
                            localPrep: retrying == nil ? localPrep : nil, answering: answering, continuing: continuing, during: request.unfinished, cutOff: cutOffReply(), withdrawn: withdrawn,
                            localSince: isPrivateNow ? [] : since,
                            screenContext: allowVisualsNow ? visuals.screenContext : nil,
                            openWindows: allowVisualsNow ? visuals.openWindows : [],
                            requestedWindow: desktop && allowVisualsNow ? card.desktopRequest?.contextWindow : nil,
                            habits: habits, sendReminders: reminders, annotation: annotation, replies: isPrivateNow ? [] : replySummaries(), privateMode: isPrivateNow, connector: connector)
                    }
                    updates = try await session.redirect(prompt, image: allowVisualsNow ? visuals.image : nil, review: review)
                } catch is AgentSession.UnsentCorrection {
                    guard !Task.isCancelled, assistant === session else { throw AgentError.cancelled }
                    connectAssistant()
                    await assistantStartup?.value
                    session = try bindSession()
                    spec = handOver(card.id, from: spec)
                    await applyAssistantOptions(to: session, spec: spec, forDesktop: onDesktopModel, preserveEffort: complexDesktop)
                    guard !Task.isCancelled, assistantRequest?.id == card.id else { throw AgentError.cancelled }
                    let retryVisuals = try await gatherVisuals(for: session, desktop: desktop)
                    guard !Task.isCancelled, assistantRequest?.id == card.id else { throw AgentError.cancelled }
                    let retryPrivate = config.privateMode || card.privateMode
                    let retryAllowVisuals = canUseVisualGrounding()
                    if wake?.report == nil {
                        prompt = Prompts.task(
                            text, at: date, requestID: requestID, interrupted: request.lastSubmitted,
                            localPrep: retrying == nil ? localPrep : nil, continuing: continuing, withdrawn: withdrawn,
                            localSince: retryPrivate ? [] : since,
                            screenContext: retryAllowVisuals ? retryVisuals.screenContext : nil,
                            openWindows: retryAllowVisuals ? retryVisuals.openWindows : [],
                            requestedWindow: desktop && retryAllowVisuals ? card.desktopRequest?.contextWindow : nil,
                            habits: habits, sendReminders: reminders, annotation: annotation, replies: retryPrivate ? [] : replySummaries(), privateMode: retryPrivate,
                            connector: connector)
                    }
                    updates = try await session.prompt(prompt, image: retryAllowVisuals ? retryVisuals.image : nil, review: review)
                }
                conversation.submitted(text, for: card.id)
                let outcome = await stream(prompt, to: session, card: card, agent: spec.id, asked: asked, assistantUpdates: updates)
                failure = outcome.error
                producedOutput = outcome.producedOutput
                completed = outcome.answer.completed || outcome.answer == .abstained
            } catch {
                focused?.cancel()
                failure = error
                let answer: Answer
                if Task.isCancelled || Self.isCancellation(error) { answer = .stopped("") }
                else { answer = .failed(error.localizedDescription) }
                finish(answer, card: card, agent: spec.id, prompt: prompt, options: spec.options, text: "", firstWords: nil, asked: asked)
            }
            if let failure, !Self.isCancellation(failure), !Task.isCancelled,
                let active = assistantRequest, active.id == card.id, config.assistant == nil {
                let allowRetry: Bool =
                    if case AgentError.usageLimit(_, let canRetry) = failure { canRetry }
                    else { !producedOutput }
                endAssistantRequest(card.id)
                if selectBackup(after: spec) {
                    connectAssistant()
                    if allowRetry, let wake {
                        if !active.usedTools { dispatchToAssistant(text, focused: nil, retrying: card, wake: wake) }
                    } else if allowRetry, prior == nil, !active.usedTools, !connector, localPrep == nil {
                        askAssistant(text, focused: focused, voice: voice, retrying: card)
                    }
                } else {
                    startupFailure = failure
                    assistantState = .failed(failure.localizedDescription)
                }
                return
            }
            endAssistantRequest(card.id, completed: completed)
            if assistantState == .ready, let session = assistant, await session.hasStopped, assistant === session, !Task.isCancelled {
                connectAssistant()
            }
        }
    }

    // MARK: - Monitoring

    /// Work Hexpert starts itself. With a report prompt the assistant only writes the news and can't use tools.
    private struct Wake {
        let title: String
        var report: String?
    }

    private var isQuiet: Bool {
        assistantRequest == nil && localTurn == nil && approvals.isEmpty && speech == .idle
            && voicePhase == .hidden && inFlightContinuousDecision == nil && meeting == nil && recordingPhase == .idle
            && !annotator.isActive
    }

    private func startMonitor() {
        monitor.settings = { [weak self] in self?.config.computerUse ?? .init() }
        monitor.waitUntilQuiet = { [weak self] in
            while let self, !self.isQuiet, !Task.isCancelled { try? await Task.sleep(for: .seconds(1)) }
        }
        monitor.wake = { [weak self] monitor, news in await self?.wake(for: monitor, news) ?? .failed }
        monitor.tellOutdated = { [weak self] outdated in
            self?.tell(
                "Outdated monitors",
                "Hexpert was closed for more than a day, so it stopped monitoring: \(outdated.map(\.title).joined(separator: "; ")).")
        }
        monitor.resume()
    }

    private func changeMonitors(_ change: MonitorRequest) async throws -> String {
        guard let request = assistantRequest, conversation.authorizeTool(change.monitorRequest) else { throw CancellationError() }
        switch change.action {
        case .start(let trigger, let title, let task, let repeats):
            let isPrivate = config.privateMode || cards.last { $0.id == request.id }?.privateMode == true
            let started = try await monitor.start(trigger, title: title, task: task, repeats: repeats, saves: !isPrivate)
            guard conversation.allowsTools(change.monitorRequest) else {
                monitor.stop(started.id)
                throw CancellationError()
            }
            return "Started \(started.summary()). Hexpert wakes you when it's time, also after your turn ends. Confirm in a few words and end your turn."
        case .list:
            return monitor.monitors.isEmpty ? "Nothing is being watched or scheduled." : monitor.monitors.map { [$0.summary(), $0.task].compactMap(\.self).joined(separator: ": ") }.joined(separator: "\n")
        case .stop(let id):
            let stopped = monitor.monitors.filter { id == nil || $0.id == id }
            guard !stopped.isEmpty || id == nil else { throw HexEngineError(message: "There's no monitor \(id ?? ""). Check list_monitors.") }
            for each in stopped { monitor.stop(each.id) }
            return stopped.isEmpty ? "Nothing was running." : "Stopped: \(stopped.map(\.title).joined(separator: "; "))."
        }
    }

    /// Hands news to the assistant, or shows it directly when no provider is needed or available.
    private func wake(for monitor: Monitor, _ news: MonitorEngine.News) async -> MonitorEngine.Outcome {
        let ready = assistantState == .ready || assistantState == .starting
        let earlierQuestion = pendingQuestion?.requestID
        switch (news, monitor.trigger) {
        case (.happened(let content), .window(let watch)) where ready && monitor.task == nil && !config.privateMode:
            let report = Prompts.watched(watch, title: monitor.title, showing: content, at: .now)
            dispatchToAssistant(monitor.title, focused: nil, wake: Wake(title: monitor.title, report: report))
        case (.finished(let content), .window(let watch)) where ready && !config.privateMode:
            let report = Prompts.watched(watch.ending ?? watch, title: monitor.title, showing: content, at: .now)
            dispatchToAssistant(monitor.title, focused: nil, wake: Wake(title: monitor.title, report: report))
        case (.happened, _), (.due, _):
            guard ready, let task = monitor.task else { fallthrough }
            dispatchToAssistant(Prompts.planned(monitor, task: task), focused: focusedWindow(), wake: Wake(title: monitor.title))
        default:
            tell(monitor, news)
            return .told
        }
        guard let id = cards.last?.id else { return .failed }
        while assistantRequest?.id == id, let turn = assistantTurn { await turn.value }
        switch cards.last(where: { $0.id == id })?.answers.values.first {
        case .abstained: return pendingQuestion?.requestID == earlierQuestion ? .nothingYet : .told
        case .done, .unconfirmed:
            chimes.play(.question)
            showOverlay()
            return .done
        case .stopped: return .stopped
        default:
            tell(monitor, news)
            return .failed
        }
    }

    private func tell(_ monitor: Monitor, _ news: MonitorEngine.News) {
        tell(monitor.title, monitor.message(for: news))
    }

    private func tell(_ title: String, _ message: String) {
        var card = Card(
            meeting: assistantLog(), request: .task(title), answers: ["Hexpert": .done(message)], privateMode: config.privateMode,
            unprompted: true)
        card.arrived = ["Hexpert"]
        cards.append(card)
        record(.request(.init(id: card.id, request: card.request, reasons: [], agents: ["Hexpert"])), meeting: card.meeting, privateMode: card.privateMode)
        finish(.done(message), card: card, agent: "Hexpert", prompt: "", options: [:], text: message, firstWords: nil, asked: .now)
        chimes.play(.question)
        showOverlay()
    }

    /// Moves a request nobody has been sent yet to the backup that opened before the provider it was made for.
    private func handOver(_ id: UUID, from spec: AgentSpec) -> AgentSpec {
        guard assistantState == .ready, let ready = assistantAgent, ready.id != spec.id, assistantRequest?.id == id else { return spec }
        conversation.reassign(id, to: ready.id)
        if let index = cards.firstIndex(where: { $0.id == id }) { cards[index].answers = [ready.id: .waiting] }
        return ready
    }

    private func isDesktopTask(_ text: String, apps: [DecisionApp]?) -> Bool {
        func words(_ value: String) -> String {
            value.lowercased().split { !$0.isLetter && !$0.isNumber }.joined(separator: " ")
        }
        let request = " " + words(text) + " "
        let cues = [
            "open", "switch to", "go to", "click", "press", "type", "send",
            "scroll", "drag", "draw", "sketch", "resize", "tile", "window", "screen",
            "thread", "tab", "button", "app", "document", "canvas",
            "abra", "abre", "clica", "digita", "manda", "envia", "rola", "desenha",
        ]
        if cues.contains(where: { request.contains(" \($0) ") }) { return true }
        return (apps ?? MacApps.list()).contains { app in
            let name = words(app.name)
            return name.count >= 3 && request.contains(" \(name) ")
        }
    }

    /// Creative, visual, or multi-step planning tasks benefit from full reasoning effort instead of forcing `low`.
    private func isComplexDesktopTask(_ text: String) -> Bool {
        let lower = text.lowercased()
        let cues = [
            "draw", "sketch", "design", "diagram", "reorganize", "organize", "arrange",
            "layout", "compare", "fill out", "fill in", "create a ", "build a ", "make a ",
            "desenha", "desenhar", "organiza", "compara", "preenche",
        ]
        return cues.contains(where: { lower.contains($0) })
    }

    private func applyAssistantOptions(
        to session: AgentSession, spec: AgentSpec, forDesktop: Bool, preserveEffort: Bool = false
    ) async {
        guard let baseOptions = agentOptions[spec.id], !baseOptions.isEmpty else { return }
        let current = await session.optionValues
        var desired: [(String, String)] = []

        let modelOpt = baseOptions.first(where: { $0.category == "model" })
        let customModel: String? =
            if forDesktop, let modelOpt, let custom = config.computerUse.model,
                spec.selectableModelChoices(in: modelOpt).contains(where: { $0.value == custom }) {
                custom
            } else { nil }
        let applyDesktopOverrides = forDesktop && (modelOpt == nil || customModel != nil)

        let targetModel = modelOpt.map { customModel ?? spec.defaultModelValue(in: $0) }
        if let modelOpt, let targetModel {
            desired.append((modelOpt.id, targetModel))
        }
        let targetOptions = options(for: spec.id, model: targetModel)
        if let effortOpt = targetOptions.first(where: { $0.category == "thought_level" }) {
            let custom = applyDesktopOverrides ? config.computerUse.effort : nil
            if let target = effortOpt.resolvedDesktopEffort(
                custom: custom, savedFallback: spec.options[effortOpt.id], preserveEffort: preserveEffort
            ) {
                desired.append((effortOpt.id, target))
            }
        }
        if let speedOpt = targetOptions.first(where: { $0.category == "speed" }) {
            let fallback = spec.options[speedOpt.id] ?? speedOpt.currentValue
            let target =
                if applyDesktopOverrides, config.computerUse.fastMode, speedOpt.choices.contains(where: { $0.value == "on" }) {
                    "on"
                } else if applyDesktopOverrides, !config.computerUse.fastMode, speedOpt.choices.contains(where: { $0.value == "off" }) {
                    "off"
                } else { fallback }
            if speedOpt.choices.contains(where: { $0.value == target }) {
                desired.append((speedOpt.id, target))
            }
        }

        var live = current
        for (id, value) in desired where live[id] != value {
            do {
                try await session.setOption(id, to: value)
                live = await session.optionValues
            } catch {
                logger.error("\(spec.id, privacy: .public) didn't take \(id, privacy: .public)=\(value, privacy: .public): \(error.localizedDescription, privacy: .public)")
            }
        }
    }

    func stopAssistantRequest(_ id: UUID) {
        if id == localActionID { return cancelLocalTurn(stopped: true) }
        guard let request = assistantRequest, request.id == id else { return }
        control.finish(id)
        dismissHighlight()
        if let index = cards.firstIndex(where: { $0.id == id }) {
            switch cards[index].answers[request.agent] {
            case .waiting: cards[index].answers[request.agent] = .stopped("")
            case .streaming(let text): cards[index].answers[request.agent] = .stopped(text)
            default: break
            }
        }
        if integrationTurn != nil {
            endAssistantRequest(id)
            integrationTurn = nil
            return
        }
        let previous = assistantTurn
        previous?.cancel()
        endAssistantRequest(id)
        guard assistantState == .ready, let session = assistant else { return }
        assistantTurn = Task {
            let reusable = await session.cancelTurn()
            await previous?.value
            if !reusable, assistant === session {
                connectAssistant()
                await assistantStartup?.value
            }
        }
    }

    private func updateStopGesture() {
        control.listen(assistantRequest != nil || !replies.ids.isEmpty || speech != .idle || localTurn != nil || assistantListening || annotator.isActive)
    }

    func interrupt() {
        pendingQuestion = nil
        pendingConfirmation = nil
        for approval in approvals where approval.deferred { answer(approval.id, approved: false) }
        cancelLocalTurn(stopped: true)
        stopContinuousAssistant()
        listensAfterAnnotation = false
        stopAnnotation()
        control.clear()
        if let request = assistantRequest { stopAssistantRequest(request.id) }
        if speech != .idle { cancelSpeech() }
    }

    func dismissHighlight() {
        control.dismissHighlight()
    }

    private func endAssistantRequest(_ id: UUID, completed: Bool = false, replaced: Bool = false) {
        guard let request = assistantRequest, request.id == id else { return }
        let blocked = computer?.needsRecovery == true && pendingQuestion?.requestID != request.toolID
        lastAssistantReplyAt = .now
        integrationTurn?.cancel()
        noteDropped(conversation.finish(id, at: .now, completed: completed && !blocked && !Task.isCancelled, replaced: replaced))
        control.finish(id)
        computer?.endTurn()
        if !assistantListening || config.privateMode { liveWindowBuffer.stop() }
        for approval in approvals where approval.assistantRequest == id && !approval.deferred {
            answer(approval.id, approved: false, keepsQueue: true)
        }
        guard !replaced else { return }
        startNextQueuedRequest()
    }

    /// The latest assistant request and what it has answered so far.
    private func lastExchange() -> (request: String, reply: String?)? {
        guard !config.privateMode, let card = cards.last(where: { $0.meeting == assistantLog() }), !card.privateMode,
            case .task(let asked) = card.request else { return nil }
        let reply = card.answers.values.lazy.compactMap { answer -> String? in
            switch answer {
            case .streaming(let text), .done(let text), .stopped(let text): text
            default: nil
            }
        }.first
        return (asked, reply)
    }

    private func startNextQueuedRequest() {
        guard localTurn == nil, pendingQuestion == nil, approvals.isEmpty, !Task.isCancelled,
            let next = conversation.nextQueued() else { return }
        askAssistant(next.text, focused: focusedWindow(), voice: next.voice)
    }

    /// The local MCP servers available to the assistant.
    private var actionServers: [MCPServer] {
        guard let executable = Bundle.main.executablePath, let approvalListener else { return [] }
        var env = [ApprovalListener.environmentKey: approvalListener.path]
        if let fixedHome = ProcessInfo.processInfo.environment["CFFIXED_USER_HOME"] {
            env["CFFIXED_USER_HOME"] = fixedHome
        }
        var servers: [MCPServer] = []
        if !PermissionPolicy.actionTools(for: config).isEmpty {
            servers.append(MCPServer(name: "hexpert-actions", command: executable, args: ["actions"], env: env))
        }
        if let computer {
            let environment = computer.environment.merging(env) { _, value in value }
            servers.append(MCPServer(name: ComputerMCP.serverName, command: executable, args: ["computer"], env: environment))
        }
        if config.meetingsEnabled {
            servers.append(MCPServer(name: "hexpert-meetings", command: executable, args: ["meeting-actions"], env: env))
        }
        return servers
    }

    private func startApprovals() {
        let path = FileManager.default.temporaryDirectory.appending(path: "hexpert-\(getpid()).sock").path
        do {
            approvalListener = try ApprovalListener(path: path, isActive: { [weak self] id in
                await MainActor.run { self?.conversation.authorizeTool(id) ?? false }
            }, ask: { [weak self] question in
                await MainActor.run { self?.showQuestion(question) ?? false }
            }, learn: { [weak self] change in
                try await MainActor.run { try self?.learn(change) }
            }, monitor: { [weak self] request in
                guard let self else { throw CancellationError() }
                return try await self.changeMonitors(request)
            }, goIdle: { [weak self] request in
                try await MainActor.run { try self?.goIdle(request) }
            }, annotate: { [weak self] request in
                try await self?.annotate(request)
            }, arrange: { [weak self] request in
                guard let self else { throw CancellationError() }
                return try await self.arrange(request)
            }) { [weak self] request in
                try await self?.requestApproval(request, fromAssistant: true) ?? false
            }
        } catch {
            logger.error("Approvals unavailable: \(error.localizedDescription, privacy: .public)")
        }
    }

    /// Types one heard phrase. Returns a command for Hexpert the phrase ended with.
    private func dictate(_ spoken: String) async -> String? {
        guard let session = dictation else { return nil }
        let previous = session.inserted.last?.spoken
        let command = await decider?.dictation(
            spoken, previous: previous, style: config.dictationStyle, language: config.speechLanguage) ?? .plain(spoken, after: previous)
        guard dictation?.id == session.id else { return nil }
        if let scratch = command.scratch {
            guard await scratchDictation(scratch, in: session) else { return nil }
            guard let first = command.text.first else { return nil }
            let startsSentence = dictation?.inserted.last?.spoken.last.map { ".!?".contains($0) } ?? true
            return await dictate(startsSentence ? first.uppercased() + command.text.dropFirst() : command.text)
        }
        if !command.text.isEmpty {
            do {
                guard let inserted = try await DictationTarget.deliver(command.text, clipboard: .general, into: session.pid) else {
                    endDictation()
                    let reason = NSWorkspace.shared.frontmostApplication?.processIdentifier == session.pid
                        ? "no text box is selected in \(session.app)" : "\(session.app) isn’t in front"
                    speechIssue = SpeechIssue(message: "Stopped dictating because \(reason). The last words are on the clipboard.")
                    return command.route
                }
                if dictation?.id == session.id { dictation?.inserted.append((inserted, command.spoken)) }
            } catch is CancellationError {
                return nil
            } catch {
                endDictation()
                speechIssue = SpeechIssue(message: error.localizedDescription, text: command.text)
                return command.route
            }
            guard dictation?.id == session.id else { return nil }
        }
        guard command.finish else {
            endDictationWhenQuiet()
            return nil
        }
        endDictation()
        return command.route
    }

    private func scratchDictation(_ scope: DictationCommand.Scratch, in session: VoiceDictation) async -> Bool {
        endDictationWhenQuiet()
        let kept = scope == .all ? [] : Array(session.inserted.dropLast())
        let text = session.inserted.dropFirst(kept.count).map(\.text).joined()
        guard !text.isEmpty else { return true }
        let erased = (try? await DictationTarget.erase(text, in: session.pid)) == true
        guard dictation?.id == session.id else { return false }
        guard erased else {
            speechIssue = SpeechIssue(message: "Nothing was erased, because the text in \(session.app) changed after you dictated it.")
            return false
        }
        speechIssue = nil
        dictation?.inserted = kept
        return true
    }

    private func endDictationWhenQuiet() {
        dictationTimeout?.cancel()
        guard let id = dictation?.id else { return }
        dictationTimeout = Task {
            repeat {
                do { try await Task.sleep(for: .seconds(30)) } catch { return }
            } while continuousVoice == .speaking || continuousVoice == .transcribing
            if dictation?.id == id { endDictation() }
        }
    }

    private func endDictation() {
        dictationTimeout?.cancel()
        dictationTimeout = nil
        dictation = nil
    }

    private func showQuestion(_ question: UserQuestion) -> Bool {
        guard let owner = assistantRequest, conversation.authorizeTool(question.requestID) else { return false }
        pendingConfirmation = nil
        let card = cards.last { $0.id == owner.id }
        desktopQuestion = DesktopQuestion(
            card: owner.id, usedScreen: assistantDrivesScreen(owner), request: card?.desktopRequest?.afterClarification,
            opensIn: card?.navigates == true ? computer?.currentWindow : nil)
        pendingQuestion = question
        if let lastRequestAt, ContinuousClock.now - lastRequestAt >= .seconds(20) {
            chimes.play(.question)
        }
        showOverlay()
        return true
    }

    func answerQuestion(_ reply: String) {
        if resolveLocalConfirmation(reply, voice: nil, clearOnUnrelated: true) { return }
        guard let question = pendingQuestion else { return }
        choose(reply, for: question, focused: focusedWindow(), voice: nil)
    }

    /// Opening the chosen thing is one click when it's on screen. Anything else goes back to the assistant.
    private func choose(
        _ choice: String, for question: UserQuestion, focused: Task<ComputerWindow?, Never>?, voice: HistoryEvent.Attempt.Speech?
    ) {
        guard let context = desktopQuestion, let window = context.opensIn, let decider, config.localRouting, !config.privateMode,
            config.computerUse.autonomy == .autonomous, config.computerUse.allows(window.bundleID)
        else { return replyToQuestion(question, text: choice, focused: focused, voice: voice) }
        pendingQuestion = nil
        let outcome = DecisionResult(
            decision: .clickControl(target: choice), source: "choice", confidence: 1, latencyMs: 0, interrupts: true)
        let live = Task { window.current(in: (try? await ComputerAccess.windows(in: [window.bundleID], screenshot: false)) ?? []) }
        runLocally(outcome, text: choice, focused: live, voice: voice, decider: decider) {
            self.reply(choice, to: question, context: context, focused: focused, voice: voice)
        }
    }

    private func replyToQuestion(
        _ question: UserQuestion, text: String, focused: Task<ComputerWindow?, Never>?, voice: HistoryEvent.Attempt.Speech?
    ) {
        if let heldSpeech { return answerHeldSpeech(heldSpeech, reply: text, voice: voice) }
        reply(text, to: question, context: desktopQuestion, focused: focused, voice: voice)
        pendingQuestion = nil
    }

    private func reply(
        _ text: String, to question: UserQuestion, context: DesktopQuestion?, focused: Task<ComputerWindow?, Never>?,
        voice: HistoryEvent.Attempt.Speech?
    ) {
        dispatchToAssistant(text, focused: focused, voice: voice, answering: question.question,
                            desktopHint: context?.usedScreen == true, desktopRequest: context?.request)
    }

    private func askAboutSpeech(_ text: String, focused: Task<ComputerWindow?, Never>?) {
        let shown = text.count > 160 ? "\(text.prefix(160))…" : text
        let question = UserQuestion(
            question: config.privateMode ? "Should I do this?" : "Should I do this? “\(shown)”",
            choices: [HeldSpeech.doIt, HeldSpeech.copyIt])
        pendingConfirmation = nil
        heldSpeech = HeldSpeech(text: text, focused: focused, question: question)
        pendingQuestion = question
        showOverlay()
    }

    private func answerHeldSpeech(_ held: HeldSpeech, reply: String, voice: HistoryEvent.Attempt.Speech?) {
        pendingQuestion = nil
        let answer = AppConfirmation.plainAnswer(reply)
        if reply == HeldSpeech.copyIt {
            NSPasteboard.general.clearContents()
            NSPasteboard.general.setString(held.text, forType: .string)
            speechIssue = SpeechIssue(message: "Copied to clipboard", copied: true)
        } else if answer != false {
            let text = reply == HeldSpeech.doIt || answer == true ? held.text : "\(held.text)\n\n\(reply)"
            Task {
                let desktop = await decider?.speculate(
                    text: text, apps: decisionApps(), computerUseAllowed: config.computerUse.hasAccess && config.computerUse.allowInteraction)
                dispatchToAssistant(text, focused: held.focused, voice: voice, desktopHint: desktop?.needsDesktop == true)
            }
        }
    }

    func dismissQuestion() {
        if pendingQuestion != nil { clearQueue() }
        pendingQuestion = nil
        pendingConfirmation = nil
    }

    private func resolveLocalConfirmation(
        _ reply: String, voice: HistoryEvent.Attempt.Speech?, clearOnUnrelated: Bool
    ) -> Bool {
        guard let pending = pendingConfirmation else { return false }
        switch pending.confirmation.interpret(reply: reply) {
        case .confirmed(let app):
            pendingConfirmation = nil
            pendingQuestion = nil
            if !config.privateMode {
                learnedAliases = ConfigFile.vocabularyStore.recordAlias(
                    spoken: pending.confirmation.spoken, appID: app.id, appName: app.name)
                refreshVocabulary()
            }
            runConfirmedApp(pending.confirmation, app: app, voice: voice ?? pending.voice)
            return true
        case .declined:
            dismissQuestion()
            return true
        case .unrelated:
            if clearOnUnrelated { dismissQuestion() }
            return false
        }
    }

    private func runConfirmedApp(
        _ confirmation: AppConfirmation,
        app: DecisionApp,
        voice: HistoryEvent.Attempt.Speech?
    ) {
        if app.id == DecisionApp.hexpert.id { return NSApp.terminate(nil) }
        guard let decider else {
            if confirmation.intent == .open {
                Task { try? await MacApps.open(bundleID: app.id) }
            }
            return
        }
        let decision: LocalDecision = confirmation.intent == .quit
            ? .quitApp(id: app.id, name: app.name, force: confirmation.force)
            : .openApp(id: app.id, name: app.name)
        let outcome = DecisionResult(decision: decision, source: "confirmed", confidence: 1, latencyMs: 0)
        let text = confirmation.intent == .quit ? "Stop \(app.name)" : "Open \(app.name)"
        runLocally(outcome, text: text, focused: nil, voice: voice, decider: decider)
    }

    private func runLocally(
        _ outcome: DecisionResult, text: String, focused: Task<ComputerWindow?, Never>?, voice: HistoryEvent.Attempt.Speech?,
        decider: DecisionEngine, otherwise: @escaping () -> Void = {}
    ) {
        cancelLocalTurn()
        let id = localID
        let started = ContinuousClock.now
        localTurn = Task {
            defer {
                if localID == id {
                    control.finish(id)
                    localStop = nil
                    localActionID = nil
                    localActivity = nil
                    inFlightContinuousDecision = nil
                    localTurn = nil
                    localBuffer.stop()
                    updateStopGesture()
                    startNextQueuedRequest()
                }
            }
            guard !Task.isCancelled else { return }
            let handled = await handleLocalDecision(
                outcome, text: text, focused: focused, voice: voice, started: started,
                decider: decider, prepared: nil, routingID: UUID())
            if !handled, !Task.isCancelled { otherwise() }
        }
        updateStopGesture()
    }

    private func requestApproval(_ request: ApprovalRequest, fromAssistant: Bool, canDefer: Bool = true) async throws -> Bool {
        guard !Task.isCancelled else { return false }
        if fromAssistant, !conversation.authorizeTool(request.requestID) { return false }
        preApproved.removeAll { ContinuousClock.now - $0.at > .seconds(900) }
        if fromAssistant, canDefer, let index = preApproved.firstIndex(where: { $0.summary == request.summary }) {
            preApproved.remove(at: index)
            return true
        }
        if let owner = fromAssistant ? assistantRequest?.id : localActionID { control.finish(owner) }
        let approval = Approval(request: request, assistantRequest: fromAssistant ? assistantRequest?.id : nil)
        approvals.append(approval)
        showOverlay()
        let timeout = Task {
            guard fromAssistant else { return }
            do { try await Task.sleep(for: .seconds(canDefer ? 40 : 120)) }
            catch { return }
            if canDefer { deferApproval(approval.id) }
            else { answer(approval.id, approved: false) }
        }
        defer { timeout.cancel() }
        let response = await withTaskCancellationHandler {
            await withCheckedContinuation { approvalReplies[approval.id] = $0 }
        } onCancel: {
            Task { @MainActor in self.answer(approval.id, approved: false) }
        }
        guard let approved = response else {
            throw HexEngineError(message: "The user hasn't answered yet. Hexpert keeps the request on screen and tells you when they approve. End your turn now without retrying or trying another way.")
        }
        return !Task.isCancelled && approved && (!fromAssistant || conversation.allowsTools(request.requestID))
    }

    private func deferApproval(_ id: UUID) {
        guard let index = approvals.firstIndex(where: { $0.id == id }), let reply = approvalReplies.removeValue(forKey: id) else { return }
        approvals[index].deferred = true
        reply.resume(returning: nil)
    }

    func answer(_ id: UUID, approved: Bool, keepsQueue: Bool = false) {
        let approval = approvals.first { $0.id == id }
        if approval != nil, !approved, !keepsQueue { clearQueue() }
        approvals.removeAll { $0.id == id }
        if let reply = approvalReplies.removeValue(forKey: id) {
            reply.resume(returning: approved)
            return
        }
        guard approved, let approval, approval.deferred else { return }
        preApproved.append((approval.request.summary, .now))
        dispatchToAssistant("Approved. Go ahead.", focused: focusedWindow(), answering: "May I: \(approval.request.summary)?")
    }

    /// The history file for today's assistant requests, written with its title the first time.
    private func assistantLog() -> String {
        let id = HistoryLog.assistantID(for: .now)
        if !FileManager.default.fileExists(atPath: history.url(forMeeting: id).path) {
            record(.meeting(.init(title: "Assistant", startedAt: Calendar.current.startOfDay(for: .now))), meeting: id)
        }
        return id
    }

    // MARK: - Speech

    func audioMeter() -> AudioMeter { microphone.meter }

    func isListening(_ action: SpeechAction) -> Bool {
        switch action {
        case .assistant: assistantListening || speech == .listening(.assistant)
        case .dictation: speech == .listening(.dictation)
        }
    }

    func toggleSpeech(_ action: SpeechAction) {
        switch action {
        case .assistant:
            if onStandby {
                endStandby()
            } else if assistantListening {
                endListening(keepingSpeech: true)
            } else if speech == .idle {
                startContinuousAssistant()
            } else {
                finishSpeech(.assistant)
            }
        case .dictation:
            if speech == .idle { startSpeech(.dictation) } else { finishSpeech(.dictation) }
        }
    }

    /// Starts continuous live assistant listening. Keeps the mic open across local actions, cloud turns,
    /// and mid-action voice interrupts ("stop") until the user explicitly presses Stop or the shortcut again.
    func startContinuousAssistant() {
        guard !assistantListening, !annotator.isActive else { return }
        if speech != .idle { cancelSpeech() }
        speechIssue = nil
        dismissHighlight()
        showOverlay()
        continuousVoice = .idle
        let startedAt = ContinuousClock.now
        assistantListeningTask = Task {
            do {
                guard !Task.isCancelled else { return }
                let permission = AVCaptureDevice.authorizationStatus(for: .audio)
                let granted = permission == .notDetermined ? await AVCaptureDevice.requestAccess(for: .audio) : permission == .authorized
                guard !Task.isCancelled else { return }
                guard granted else {
                    throw HexEngineError(message: "Hexpert can't use the microphone. Allow it in System Settings › Privacy & Security › Microphone.")
                }
                guard engineState == .ready else {
                    throw HexEngineError(message: "The speech model isn’t ready. Check Settings › Voice.")
                }
                try startSpeechCapture(since: startedAt)
            } catch {
                endListening()
                speechIssue = SpeechIssue(message: error.localizedDescription)
                return
            }

            let classifier: SpeechActivityClassifier?
            do {
                classifier = try SpeechActivityClassifier()
            } catch {
                classifier = nil
                logger.error("Speech classifier unavailable, using energy gating: \(error.localizedDescription, privacy: .public)")
            }
            /// When the speaker last called Hexpert on a call without finishing the request.
            var calledAt: ContinuousClock.Instant?
            struct QueuedAudio {
                let samples: [Float]
                /// What the samples say, when the pause that ended them was already transcribed.
                let text: String?
                let focused: Task<ComputerWindow?, Never>?
                let apps: [DecisionApp]?
                let startedAt: ContinuousClock.Instant
                let capturedAt: ContinuousClock.Instant
                let micStart: Duration
                let onStandby: Bool
            }
            struct PendingDispatch {
                let text: String
                let focused: Task<ComputerWindow?, Never>?
                let voice: HistoryEvent.Attempt.Speech?
                let apps: [DecisionApp]?
                let speechSpan: (startedAt: ContinuousClock.Instant, endedAt: ContinuousClock.Instant)?
                var latest: String?
            }
            /// The words so far, transcribed as soon as the speaker pauses to tell a finished sentence from a breath.
            struct PausePreview {
                let pause: Int
                var text: String?
                var failed = false
            }
            var segmenter = ContinuousVoiceSegmenter(configuration: .init(
                silenceSeconds: SpeechEnding.longestPause + 0.4, usesSpeechClassifier: classifier != nil))
            /// Set from standby until the room goes quiet after the user's return, so a video still playing isn't heard as them.
            var gate: VoiceGate?
            var isSpeaking: Bool { gate.map { !onStandby && $0.isSpeaking } ?? segmenter.isSpeaking }
            var pausePreview: PausePreview?
            var lastSpeculation = ContinuousClock.now - .milliseconds(500)
            var lastScreenSync = ContinuousClock.now - .seconds(1)
            var lastSpeakerCheck = ContinuousClock.now - .seconds(1)
            var isolationPolicy = SpeakerIsolationPolicy()
            var lastSpoke: ContinuousClock.Instant?
            var currentSpeechStart: ContinuousClock.Instant?
            var speculationTask: Task<Void, Never>?
            var screenSyncTask: Task<Void, Never>?
            var drainTask: Task<Void, Never>?
            var dispatchTask: Task<Void, Never>?
            var dispatchTaskID = UUID()
            var pendingAudio: [QueuedAudio] = []
            var pendingDispatches: [PendingDispatch] = []
            var activeTranscription: UUID?
            var transcribing: [Float]?
            var autoSleepWasEnabled = config.autoSleepListening
            var preSwitchedDesktop = false
            var cachedApps: [DecisionApp]?
            @MainActor func enqueueDispatches(_ heard: [PendingDispatch], urgent: Bool = false) {
                // The turn that asked holds up the queue until it's answered.
                let items = heard.filter { !self.answersPrompt($0.text, spokenAt: $0.speechSpan?.startedAt) }
                guard !items.isEmpty else { return }
                if urgent, let first = items.first {
                    pendingDispatches = [first]
                    dispatchTask?.cancel()
                    dispatchTask = nil
                } else {
                    pendingDispatches.append(contentsOf: items)
                }
                guard dispatchTask == nil else { return }
                let id = UUID()
                dispatchTaskID = id
                dispatchTask = Task {
                    defer {
                        if dispatchTaskID == id { dispatchTask = nil }
                    }
                    while !pendingDispatches.isEmpty, !Task.isCancelled, self.assistantListening {
                        guard !self.onStandby else { return pendingDispatches.removeAll() }
                        let next = pendingDispatches.removeFirst()
                        var text = next.text
                        if self.dictation != nil {
                            guard let command = await self.dictate(text) else { continue }
                            text = command
                        }
                        self.askAssistant(
                            text, focused: next.focused, voice: next.voice,
                            continuousMode: true, preparedApps: next.apps, speechSpan: next.speechSpan,
                            latest: text == next.text ? next.latest : nil)
                        await self.localTurn?.value
                        if !pendingDispatches.isEmpty, self.assistantRequest != nil,
                            !self.config.localRouting || self.decider == nil
                        {
                            await self.assistantTurn?.value
                        }
                    }
                }
            }
            takeUnfinishedSpeech = {
                guard !self.onStandby else { return ([], []) }
                let text = [self.inFlightContinuousDecision?.text] + pendingDispatches.map(\.text) + [self.continuousMerger.text]
                let audio = [transcribing].compactMap(\.self) + pendingAudio.map(\.samples) + [segmenter.flush()].compactMap(\.self)
                return (text.compactMap(\.self), audio)
            }
            defer {
                speculationTask?.cancel()
                screenSyncTask?.cancel()
                drainTask?.cancel()
                dispatchTask?.cancel()
                self.continuousSpeaking = false
                self.continuousMerger.clear()
                self.bufferedContinuousFocus = nil
                self.inFlightContinuousDecision = nil
                if self.assistantRequest == nil { self.liveWindowBuffer.stop() }
                if let classifier {
                    Task { await classifier.finish() }
                }
            }

            while assistantListening && !Task.isCancelled {
                do { try await Task.sleep(for: .milliseconds(60)) } catch { break }
                guard assistantListening, !Task.isCancelled else { break }

                // Keep a rolling ScreenCaptureKit + Vision OCR buffer on the focused allowed window in Autonomous mode
                // whenever an assistant turn isn't actively targeting its own window.
                if !onStandby, assistantRequest == nil, screenSyncTask == nil, ContinuousClock.now - lastScreenSync >= .milliseconds(650) {
                    lastScreenSync = .now
                    if config.computerUse.hasAccess, config.computerUse.autonomy == .autonomous,
                        config.computerUse.allowInteraction, !config.privateMode
                    {
                        if let frontTask = focusedWindow() {
                            screenSyncTask = Task {
                                defer { screenSyncTask = nil }
                                let win = await frontTask.value
                                guard !Task.isCancelled, self.assistantListening, self.assistantRequest == nil, !self.config.privateMode else { return }
                                _ = self.liveWindowBuffer.track(win, settings: self.config.computerUse, continuous: true)
                            }
                        } else {
                            liveWindowBuffer.stop()
                        }
                    } else {
                        liveWindowBuffer.stop()
                    }
                }

                if ContinuousClock.now - lastSpeakerCheck >= .milliseconds(500) {
                    lastSpeakerCheck = .now
                    let isolate = isolationPolicy.shouldIsolate(playing: othersReachMicrophone(), inCall: inCall())
                    if isolate || !isSpeaking { microphone.setIsolated(isolate) }
                    segmenter.ignoresFaintSpeech = microphone.isIsolated
                }

                let chunk: [Float]
                do {
                    chunk = try microphone.drain()
                } catch {
                    speechIssue = SpeechIssue(message: error.localizedDescription)
                    endListening(keepingSpeech: true)
                    break
                }
                let confidence: Float? = if let classifier, !chunk.isEmpty { await classifier.ingest(chunk) } else { nil }
                guard assistantListening, !Task.isCancelled else { break }
                let speaking = isSpeaking
                if onStandby, gate == nil {
                    gate = VoiceGate()
                    pausePreview = nil
                }
                var completed = segmenter.ingest(chunk, speechConfidence: confidence)
                var previewed: String?
                if gate != nil {
                    if !onStandby { gate?.userReturned(byVoice: false) }
                    if let heard = gate?.ingest(chunk, alongside: &segmenter, away: onStandby) {
                        completed = heard.phrases
                        if heard.settled { gate = nil }
                    }
                } else if segmenter.pausedSeconds >= 0.3 {
                    if pausePreview?.pause != segmenter.pause, let engine, engineState == .ready {
                        speculationTask?.cancel()
                        speculationTask = nil
                        let pause = segmenter.pause
                        let samples = segmenter.currentUtterance
                        pausePreview = PausePreview(pause: pause)
                        let startedAt = currentSpeechStart ?? .now
                        let apps = cachedApps
                        Task {
                            let text = try? await engine.transcribe(samples: samples, model: config.speechModel, language: config.speechLanguage)
                            guard pausePreview?.pause == pause else { return }
                            let words = text?.trimmingCharacters(in: .whitespacesAndNewlines)
                            pausePreview?.text = words
                            pausePreview?.failed = text == nil
                            if let words, dictation == nil {
                                await self.prepareDecision(on: words, startedAt: startedAt, apps: apps)
                            }
                        }
                    }
                    if let preview = pausePreview, preview.pause == segmenter.pause {
                        // Dictated words can appear in pieces, so they never wait for the rest of the sentence.
                        let ending = preview.text.map { dictation == nil ? SpeechEnding($0) : .finished }
                        let needed = preview.failed ? SpeechEnding.unclear.pause : ending?.pause
                        if let needed, segmenter.pausedSeconds >= needed, let samples = segmenter.finish() {
                            completed.append(samples)
                            previewed = preview.text
                        }
                    }
                }
                continuousSpeaking = isSpeaking
                if isSpeaking { lastSpoke = .now }
                // A beat longer than the speech, so music doesn't jump up between two sentences.
                microphone.setOthersQuiet(config.lowerOtherSound && lastSpoke.map { ContinuousClock.now - $0 < .seconds(1) } ?? false)
                // Only silence counts toward the end of an explanation, however long the next part takes to say.
                if isSpeaking, let explanation, .now < explanation.until {
                    self.explanation?.until = .now + .seconds(20)
                }
                if !speaking, isSpeaking {
                    currentSpeechStart = .now
                    resumedSpeech.speechStarted(
                        at: .now,
                        joinsPending: inFlightContinuousDecision != nil || continuousMerger.hasBuffered || activeTranscription != nil || !pendingAudio.isEmpty)
                    // Never drop an in-flight local routing decision when the user pauses briefly and keeps speaking:
                    // cancel the superseded decision first, then hold its text so it merges with the continuation clause.
                    if localTurn != nil, localActionID == nil, let pendingDecision = inFlightContinuousDecision {
                        inFlightContinuousDecision = nil
                        localID = UUID()
                        localTurn?.cancel()
                        localTurn = nil
                        localActivity = nil
                        let priorFocus = bufferedContinuousFocus
                        if let displaced = continuousMerger.hold(
                            pendingDecision.text, latest: pendingDecision.latest,
                            startedAt: pendingDecision.startedAt, endedAt: pendingDecision.endedAt)
                        {
                            bufferedContinuousFocus = CapturedFocus(window: pendingDecision.focused)
                            enqueueDispatches([PendingDispatch(text: displaced, focused: priorFocus?.window, voice: nil, apps: nil, speechSpan: nil)])
                        } else if bufferedContinuousFocus == nil {
                            bufferedContinuousFocus = CapturedFocus(window: pendingDecision.focused)
                        }
                    }
                }

                // Queue completed spoken phrases before checking settled flush so a newly emitted clause is never outpaced.
                for utteranceSamples in completed {
                    speculationTask?.cancel()
                    speculationTask = nil
                    let focused = onStandby ? nil : focusedWindow()
                    preSwitchedDesktop = false
                    let preparedApps = cachedApps
                    cachedApps = nil
                    let capturedAt = ContinuousClock.now
                    let startedAt = currentSpeechStart ?? (capturedAt - .seconds(Double(utteranceSamples.count) / Double(WAV.sampleRate)))
                    currentSpeechStart = nil
                    guard engine != nil, engineState == .ready else { continue }
                    if onStandby, pendingAudio.count >= 3 { pendingAudio.removeFirst() }
                    pendingAudio.append(QueuedAudio(
                        samples: utteranceSamples, text: previewed, focused: focused, apps: preparedApps,
                        startedAt: startedAt, capturedAt: capturedAt, micStart: microphoneStart, onStandby: onStandby))
                    segmenter.resetIdle()
                    if drainTask == nil {
                        drainTask = Task {
                            defer {
                                drainTask = nil
                                if activeTranscription != nil {
                                    activeTranscription = nil
                                    if self.continuousVoice == .transcribing {
                                        self.continuousVoice = self.continuousSpeaking ? .speaking : .idle
                                    }
                                }
                            }
                            while !pendingAudio.isEmpty, !Task.isCancelled, self.assistantListening {
                                let item = pendingAudio.removeFirst()
                                guard let engine = self.engine, self.engineState == .ready else { continue }
                                let model = self.config.speechModel
                                let language = self.config.speechLanguage
                                let transcriptionID = UUID()
                                activeTranscription = transcriptionID
                                transcribing = item.samples
                                defer { transcribing = nil }
                                if !self.onStandby { self.continuousVoice = .transcribing }
                                do {
                                    var focused = item.focused
                                    var text = if let text = item.text { text } else {
                                        try await engine.transcribe(samples: item.samples, model: model, language: language, optional: false)
                                            .trimmingCharacters(in: .whitespacesAndNewlines)
                                    }
                                    if activeTranscription == transcriptionID {
                                        activeTranscription = nil
                                        if self.continuousVoice == .transcribing {
                                            self.continuousVoice = self.continuousSpeaking ? .speaking : .idle
                                        }
                                    }
                                    guard !Task.isCancelled, !text.isEmpty, self.assistantListening else { continue }
                                    if self.onStandby {
                                        guard let request = await self.decider?.returned(text, onCall: self.inCall()), self.onStandby, !Task.isCancelled else { continue }
                                        gate?.userReturned(byVoice: true)
                                        self.endStandby(at: item.capturedAt)
                                        guard !request.isEmpty else { continue }
                                        text = request
                                        focused = self.focusedWindow()
                                    } else if item.onStandby, let returnedAt = self.returnedAt, item.startedAt < returnedAt {
                                        continue
                                    }
                                    if self.onCall {
                                        let continues = calledAt.map { item.startedAt - $0 < .seconds(6) } ?? false
                                        calledAt = nil
                                        guard let speech = await self.decider?.addressed(text, continues: continues, answering: self.promptIsShowing || self.pendingQuestion != nil) else { continue }
                                        guard !Task.isCancelled, self.assistantListening else { continue }
                                        if speech.open { calledAt = item.capturedAt }
                                        text = speech.text
                                    }
                                    if self.continuousMerger.dropLeftover(text, startedAt: item.startedAt, endedAt: item.capturedAt) {
                                        self.logger.info("Dropped leftover speech fragment after earlier transcription failure")
                                        continue
                                    }
                                    self.speechIssue = nil
                                    self.logRouting {
                                        try $0.speech(item.samples, heard: text, model: model, language: language, config: self.config)
                                    }
                                    let elapsed = ContinuousClock.now - item.capturedAt
                                    self.logger.info("Continuous utterance (\(Double(item.samples.count) / Double(WAV.sampleRate), privacy: .public)s) transcribed in \(elapsed, privacy: .public)")
                                    let voiceInfo = HistoryEvent.Attempt.Speech(
                                        model: model, language: language, microphoneStart: item.micStart, releaseToText: elapsed, reusedPreview: item.text != nil)
                                    if (self.continuousSpeaking || !pendingAudio.isEmpty), !ContinuousUtteranceMerger.isUrgentStop(text) {
                                        let priorFocus = self.bufferedContinuousFocus
                                        if let displaced = self.continuousMerger.hold(text, startedAt: item.startedAt, endedAt: item.capturedAt) {
                                            self.bufferedContinuousFocus = CapturedFocus(window: focused)
                                            enqueueDispatches([PendingDispatch(
                                                text: displaced, focused: priorFocus?.window, voice: nil, apps: item.apps, speechSpan: nil)])
                                        } else if self.bufferedContinuousFocus == nil {
                                            self.bufferedContinuousFocus = CapturedFocus(window: focused)
                                        }
                                        continue
                                    }
                                    let priorFocus = self.bufferedContinuousFocus
                                    self.bufferedContinuousFocus = nil
                                    let ready = self.continuousMerger.take(next: text, startedAt: item.startedAt, endedAt: item.capturedAt)
                                    let isUrgent = ready.count == 1 && ContinuousUtteranceMerger.isUrgentStop(ready[0])
                                    let items = ready.enumerated().map { index, phrase in
                                        let isLast = index == ready.count - 1
                                        let clauseFocus: Task<ComputerWindow?, Never>? =
                                            if isUrgent { focused }
                                            else if ready.count == 1 { priorFocus != nil ? priorFocus?.window : focused }
                                            else { isLast ? focused : priorFocus?.window }
                                        return PendingDispatch(
                                            text: phrase, focused: clauseFocus, voice: isLast ? voiceInfo : nil,
                                            apps: item.apps, speechSpan: isLast ? (item.startedAt, item.capturedAt) : nil,
                                            latest: isLast ? text : nil)
                                    }
                                    enqueueDispatches(items, urgent: isUrgent)
                                } catch {
                                    if activeTranscription == transcriptionID {
                                        activeTranscription = nil
                                        if self.continuousVoice == .transcribing {
                                            self.continuousVoice = self.continuousSpeaking ? .speaking : .idle
                                        }
                                    }
                                    if !Task.isCancelled, self.assistantListening, !self.onStandby, !item.onStandby {
                                        self.continuousMerger.noteMissed(endedAt: item.capturedAt)
                                        self.bufferedContinuousFocus = nil
                                        self.speechIssue = SpeechIssue(message: "Missed part of what you said — please repeat. \(error.localizedDescription)")
                                        self.logger.error("Continuous transcription failed: \(error.localizedDescription, privacy: .public)")
                                    }
                                }
                            }
                            if !Task.isCancelled {
                                self.preparation?.cancel()
                                self.preparation = nil
                            }
                        }
                    }
                }

                if isSpeaking {
                    if continuousVoice != .speaking {
                        onCall = dictation == nil && inCall()
                    }
                    continuousVoice = .speaking
                } else if !onStandby, activeTranscription != nil || !pendingAudio.isEmpty {
                    continuousVoice = .transcribing
                } else {
                    continuousVoice = .idle
                }

                updateVoicePhase(speaking: isSpeaking, transcribing: continuousVoice == .transcribing)

                if !autoSleepWasEnabled, config.autoSleepListening {
                    segmenter.resetIdle()
                }
                autoSleepWasEnabled = config.autoSleepListening

                if activeTranscription != nil || !pendingAudio.isEmpty || !pendingDispatches.isEmpty || continuousMerger.hasBuffered
                    || assistantRequest != nil || localTurn != nil || !approvals.isEmpty || pendingQuestion != nil || onStandby
                {
                    segmenter.resetIdle()
                }

                let latest = continuousMerger.latest
                if let flushed = continuousMerger.flushIfSettled(
                    speaking: isSpeaking,
                    pendingTranscriptions: pendingAudio.count + (activeTranscription == nil ? 0 : 1))
                {
                    let flushedFocus = bufferedContinuousFocus
                    bufferedContinuousFocus = nil
                    enqueueDispatches([PendingDispatch(
                        text: flushed, focused: flushedFocus?.window, voice: nil, apps: nil, speechSpan: nil, latest: latest)])
                }

                // Speculative pre-warming while speaking (optional low-priority transcription never queues behind final utterances).
                if gate == nil, segmenter.isSpeaking, dictation == nil, config.localRouting, recordingPhase == .idle, meeting == nil,
                    let engine, let decider, speculationTask == nil, activeTranscription == nil, pendingAudio.isEmpty,
                    ContinuousClock.now - lastSpeculation >= .milliseconds(500)
                {
                    let partialSamples = segmenter.currentUtterance
                    if partialSamples.count >= (WAV.sampleRate * 3) / 5 {
                        lastSpeculation = .now
                        let model = config.speechModel
                        let language = config.speechLanguage
                        let apps = cachedApps ?? self.decisionApps()
                        cachedApps = apps
                        let cuAllowed = config.computerUse.hasAccess && config.computerUse.allowInteraction
                        speculationTask = Task {
                            defer { speculationTask = nil }
                            guard let partial = try? await engine.transcribe(samples: partialSamples, model: model, language: language, optional: true)
                                .trimmingCharacters(in: .whitespacesAndNewlines),
                                !partial.isEmpty, !Task.isCancelled, self.assistantListening
                            else { return }
                            let hint = await decider.speculate(
                                text: partial, apps: apps, computerUseAllowed: cuAllowed,
                                allowLocalBatch: self.config.computerUse.autonomy == .autonomous, timeout: .milliseconds(400))
                            guard !Task.isCancelled, self.assistantListening else { return }
                            await self.prepareClick(hint, focused: self.focusedWindow())
                            guard !Task.isCancelled else { return }
                            if hint.needsDesktop, !preSwitchedDesktop,
                                self.assistantState == .ready, self.assistantRequest == nil,
                                let session = self.assistant, let spec = self.assistantAgent
                            {
                                preSwitchedDesktop = true
                                await self.applyAssistantOptions(to: session, spec: spec, forDesktop: true)
                            }
                        }
                    }
                }

                if config.autoSleepListening,
                    completed.isEmpty,
                    continuousVoice == .idle,
                    segmenter.idleSeconds >= Double(config.autoSleepSeconds)
                {
                    logger.info("Continuous listening auto-slept after \(self.config.autoSleepSeconds)s of silence")
                    endListening()
                    break
                }
            }
        }
    }

    private func updateVoicePhase(speaking: Bool, transcribing: Bool) {
        voiceIndicator.update(
            speaking: speaking, transcribing: transcribing,
            deciding: continuousMerger.hasBuffered || inFlightContinuousDecision != nil,
            acting: localActionID != nil || dictation != nil)
        if voicePhase != voiceIndicator.phase { voicePhase = voiceIndicator.phase }
    }

    /// Takes no notice of speech until the user returns. Work under way goes on.
    private func beginStandby() {
        onStandby = true
        returnedAt = nil
        explanation = nil
        resumedSpeech = ResumedSpeech()
        continuousMerger.clear()
        bufferedContinuousFocus = nil
        preparation?.cancel()
        preparation = nil
        liveWindowBuffer.stop()
        chimes.play(.stopped)
    }

    func endStandby(at instant: ContinuousClock.Instant = .now) {
        guard onStandby else { return }
        onStandby = false
        returnedAt = instant
        chimes.play(.listening)
    }

    /// Stops listening along with the request under way and the ones waiting for it.
    func stopContinuousAssistant(keepingSpeech: Bool = false) {
        let listening = assistantListening || assistantListeningTask != nil
        endListening(keepingSpeech: keepingSpeech)
        guard listening else { return }
        clearQueue()
        cancelLocalTurn()
        if let request = assistantRequest { stopAssistantRequest(request.id) }
    }

    /// Stops listening and leaves work under way running. With `keepingSpeech`, asks about a long explanation that was
    /// cut off instead of dropping it.
    func endListening(keepingSpeech: Bool = false) {
        let unfinished = keepingSpeech && dictation == nil ? takeUnfinishedSpeech?() : nil
        takeUnfinishedSpeech = nil
        explanation = nil
        endDictation()
        guard assistantListening || assistantListeningTask != nil else { return }
        defer { if let unfinished { keep(unfinished.text, audio: unfinished.audio) } }
        if localActionID == nil { cancelLocalTurn() }
        continuousSpeaking = false
        continuousMerger.clear()
        bufferedContinuousFocus = nil
        inFlightContinuousDecision = nil
        assistantListeningTask?.cancel()
        assistantListeningTask = nil
        continuousVoice = .off
        resumedSpeech = ResumedSpeech()
        voiceIndicator = VoiceIndicator()
        voicePhase = .hidden
        onCall = false
        onStandby = false
        if assistantRequest == nil { liveWindowBuffer.stop() }
        if speech == .idle { stopSpeechCapture() }
    }

    private func keep(_ heard: [String], audio: [[Float]]) {
        guard !heard.isEmpty || !audio.isEmpty, let engine else { return }
        let focused = focusedWindow()
        Task {
            var parts = heard
            for samples in audio {
                let text = try? await engine.transcribe(samples: samples, model: config.speechModel, language: config.speechLanguage)
                parts.append(text?.trimmingCharacters(in: .whitespacesAndNewlines) ?? "")
            }
            let text = parts.filter { !$0.isEmpty }.joined(separator: " ")
            guard text.split(separator: " ").count >= 20, pendingQuestion == nil else { return }
            askAboutSpeech(text, focused: focused)
        }
    }

    private func inCall() -> Bool {
        recordingPhase == .recording || CallActivity.isActive()
    }

    private func othersReachMicrophone() -> Bool {
        CallActivity.othersArePlaying() && AudioInput.outputIsAudible
    }

    /// Holding the shortcut means the user is about to talk, so other apps go quiet right away.
    private func quietOthersForSpeech() {
        guard config.lowerOtherSound, othersReachMicrophone(), !inCall() else { return }
        microphone.setIsolated(true)
        microphone.setOthersQuiet(true)
    }

    private func startSpeechCapture(since pressed: ContinuousClock.Instant) throws {
        try microphone.start(deviceID: config.microphone)
        microphoneStart = .now - pressed
        chimes.play(.listening)
    }

    @discardableResult
    private func stopSpeechCapture() -> [Float] {
        guard microphone.isRunning else { return [] }
        let samples = microphone.stop(keepWarm: !config.turnOffMicWhenIdle)
        chimes.play(.stopped)
        return samples
    }

    private func syncMicStandby() {
        if config.turnOffMicWhenIdle || !config.setupComplete {
            microphone.stopStandby()
            return
        }
        guard speech == .idle, !assistantListening,
            AVCaptureDevice.authorizationStatus(for: .audio) == .authorized
        else { return }
        microphone.warmStandby(deviceID: config.microphone)
    }

    private func restartMicrophone() async {
        var attempts = 5
        while true {
            do {
                return try microphone.restartIfNeeded()
            } catch {
                attempts -= 1
                guard attempts > 0 else {
                    logger.error("Microphone didn't restart: \(error.localizedDescription, privacy: .public)")
                    guard microphone.isRunning else { return microphone.stopStandby() }
                    endListening(keepingSpeech: true)
                    speechIssue = SpeechIssue(message: "The microphone stopped. \(error.localizedDescription)")
                    return
                }
            }
            do { try await Task.sleep(for: .milliseconds(400)) } catch { return }
        }
    }

    func startSpeech(_ action: SpeechAction, autoSubmit: Bool = false) {
        if action == .assistant, autoSubmit {
            startContinuousAssistant()
            return
        }
        endListening()
        guard speech == .idle, !annotator.isActive else { return }
        let pressed = ContinuousClock.now
        speechIssue = nil
        showOverlay()
        if action == .assistant {
            speechPressedAt = pressed
            dismissHighlight()
            speechWindow = focusedWindow()
        }
        speech = .listening(action)
        stopWhenListening = false
        speechTask = Task {
            do {
                guard !Task.isCancelled else { return }
                let permission = AVCaptureDevice.authorizationStatus(for: .audio)
                let granted = permission == .notDetermined ? await AVCaptureDevice.requestAccess(for: .audio) : permission == .authorized
                guard !Task.isCancelled else { return }
                guard granted else {
                    throw HexEngineError(message: "Hexpert can't use the microphone. Allow it in System Settings › Privacy & Security › Microphone.")
                }
                guard engineState == .ready else {
                    throw HexEngineError(message: "The speech model isn’t ready. Check Settings › Voice.")
                }
                if permission == .notDetermined && stopWhenListening {
                    cancelSpeech()
                    speechIssue = SpeechIssue(message: "Microphone enabled. Try the shortcut again.")
                    return
                }
                try startSpeechCapture(since: pressed)
                quietOthersForSpeech()
            } catch {
                cancelSpeech()
                speechIssue = SpeechIssue(message: error.localizedDescription)
                return
            }
            if stopWhenListening { return finishSpeech(action) }
            guard let engine else { return }
            let model = config.speechModel
            let language = config.speechLanguage
            var lastSpeculation = ContinuousClock.now - .milliseconds(450)
            var speculationTask: Task<Void, Never>?
            var preSwitchedDesktop = false
            var lastPartial = ""
            var stablePartials = 0
            defer { speculationTask?.cancel() }
            while speech == .listening(action)
                && (autoSubmit || action == .assistant || (speechPreview == nil && recordingPhase == .idle && meeting == nil))
            {
                do { try await Task.sleep(for: .milliseconds(80)) } catch { return }
                guard !Task.isCancelled, speech == .listening(action) else { return }
                let samples = microphone.samples
                if speechPreview == nil, recordingPhase == .idle, meeting == nil {
                    speechPreview = SpeechPreview(samples: samples) { captured in
                        try await engine.transcribe(samples: captured, model: model, language: language)
                    }
                }
                if action == .assistant, config.localRouting, recordingPhase == .idle, meeting == nil,
                    let decider, speculationTask == nil,
                    samples.count >= (WAV.sampleRate * 3) / 5,
                    ContinuousClock.now - lastSpeculation >= .milliseconds(450)
                {
                    lastSpeculation = .now
                    let apps = speechApps ?? decisionApps()
                    speechApps = apps
                    let cuAllowed = config.computerUse.hasAccess && config.computerUse.allowInteraction
                    speculationTask = Task {
                        defer {
                            speculationTask = nil
                        }
                        guard let partial = try? await engine.transcribe(samples: samples, model: model, language: language, optional: true)
                            .trimmingCharacters(in: .whitespacesAndNewlines),
                            !partial.isEmpty, !Task.isCancelled, self.speech == .listening(.assistant)
                        else { return }
                        if partial.caseInsensitiveCompare(lastPartial) == .orderedSame {
                            stablePartials += 1
                        } else {
                            lastPartial = partial
                            stablePartials = 0
                        }
                        let hint = await decider.speculate(
                            text: partial, apps: apps, computerUseAllowed: cuAllowed,
                            allowLocalBatch: self.config.computerUse.autonomy == .autonomous, timeout: .milliseconds(400))
                        guard !Task.isCancelled, self.speech == .listening(.assistant) else { return }
                        await self.prepareClick(hint, focused: self.speechWindow)
                        guard !Task.isCancelled else { return }
                        if hint.needsDesktop, !preSwitchedDesktop,
                            self.assistantState == .ready, self.assistantRequest == nil,
                            let session = self.assistant, let spec = self.assistantAgent
                        {
                            preSwitchedDesktop = true
                            await self.applyAssistantOptions(to: session, spec: spec, forDesktop: true)
                        }
                    }
                }
                if autoSubmit {
                    let silence = stablePartials >= 1 ? 0.55 : 0.8
                    switch VoiceEndpointDetector.evaluate(samples: samples, silenceSeconds: silence) {
                    case .ended:
                        finishSpeech(action)
                        return
                    case .timedOut:
                        cancelSpeech()
                        return
                    case .waiting, .speaking:
                        break
                    }
                }
            }
        }
    }

    func finishSpeech(_ action: SpeechAction) {
        guard speech == .listening(action) else { return }
        guard microphone.isRunning else {
            stopWhenListening = true
            return
        }
        let released = ContinuousClock.now
        speechTask?.cancel()
        let samples = stopSpeechCapture()
        let preview = speechPreview
        speechPreview = nil
        let focused = speechWindow
        let preparedApps = speechApps
        speechApps = nil
        speechWindow = nil
        speech = .transcribing(action)
        speechTask = Task {
            defer {
                preview?.cancel()
                if !Task.isCancelled, action == .assistant {
                    preparation?.cancel()
                    preparation = nil
                }
                if !Task.isCancelled { speech = .idle }
            }
            guard !Task.isCancelled, samples.count > WAV.sampleRate / 4 else { return }
            guard let engine, engineState == .ready else {
                speechIssue = SpeechIssue(message: "The speech model isn’t ready. Check Settings › Voice.")
                return
            }
            do {
                let model = config.speechModel
                let language = config.speechLanguage
                let draft = await preview?.result(for: samples)
                guard !Task.isCancelled else { return }
                let text: String
                if let draft { text = draft }
                else { text = try await engine.transcribe(samples: samples, model: model, language: language) }
                guard !Task.isCancelled, !text.isEmpty else { return }
                let elapsed = ContinuousClock.now - released
                logger.info("Transcribed \(Double(samples.count) / Double(WAV.sampleRate), privacy: .public)s of speech in \(elapsed, privacy: .public)")
                switch action {
                case .assistant:
                    logRouting { try $0.speech(samples, heard: text, model: model, language: language, config: config) }
                    askAssistant(text, focused: focused, voice: .init(
                        model: model, language: language, microphoneStart: microphoneStart, releaseToText: elapsed, reusedPreview: draft != nil), preparedApps: preparedApps,
                        speechSpan: (speechPressedAt, released))
                case .dictation:
                    let text = await decider?.styled(text, as: config.dictationStyle, language: language) ?? text
                    guard !Task.isCancelled else { return }
                    do {
                        let inserted = try await DictationTarget.deliver(text, clipboard: .general)
                        if inserted == nil {
                            speechIssue = SpeechIssue(message: "Copied to clipboard", copied: true)
                        }
                    } catch {
                        guard !Task.isCancelled else { return }
                        speechIssue = SpeechIssue(message: error.localizedDescription, text: text)
                    }
                }
            } catch {
                if !Task.isCancelled { speechIssue = SpeechIssue(message: error.localizedDescription) }
            }
        }
    }

    func cancelSpeech() {
        preparation?.cancel()
        preparation = nil
        speechTask?.cancel()
        speechTask = nil
        speechPreview?.cancel()
        speechPreview = nil
        speechWindow?.cancel()
        speechWindow = nil
        speechApps = nil
        stopSpeechCapture()
        speech = .idle
    }

    // MARK: - Meeting

    private var followsHex: Bool {
        config.setupComplete && config.meetingsEnabled && config.followHexMeetings && recordingPhase == .idle
            && FileManager.default.isExecutableFile(atPath: config.hexPath)
    }

    private func checkMeeting() async {
        guard followsHex else {
            if recordingPhase == .idle, meeting != nil { endMeeting() }
            return
        }
        let source = hex
        let current: HexMeeting?
        do {
            current = try await source.recordingMeeting()
        } catch {
            logger.error("Couldn't ask Hex for meetings: \(error.localizedDescription, privacy: .public)")
            return
        }
        guard followsHex, source.executable == config.hexPath, current?.id != meeting?.id else { return }
        if meeting != nil { endMeeting() }
        guard let current else { return }
        startMeeting(current, transcriptURL: source.transcriptURL(for: current))
    }

    private func startMeeting(_ meeting: HexMeeting, transcriptURL: URL) {
        logger.info("Meeting started: \(meeting.id, privacy: .public)")
        self.meeting = meeting
        upcoming = nil
        transcript = RollingTranscript()
        transcriptModified = nil
        trigger = QuestionTrigger(myNames: config.myNames)
        cards.removeAll { $0.id != assistantRequest?.id }
        replies = ReplyBoard()
        record(
            .meeting(.init(title: meeting.title, startedAt: meeting.startedAt, transcript: transcriptURL)),
            meeting: meeting.id)
        let knowledge = Task { await loadKnowledge() }
        for spec in config.agents where spec.enabled { startAgent(spec, knowledge: knowledge) }
    }

    private func endMeeting() {
        logger.info("Meeting ended")
        meeting = nil
        for id in Set(sessions.keys).union(turns.keys) { stopAgent(id) }
    }

    private func readTranscript() {
        guard let meeting else { return }
        let url = hex.transcriptURL(for: meeting)
        let modified = (try? FileManager.default.attributesOfItem(atPath: url.path))?[.modificationDate] as? Date
        guard let modified, modified != transcriptModified,
            let contents = try? String(contentsOf: url, encoding: .utf8)
        else { return }
        transcriptModified = modified
        let newLines = transcript.update(with: contents)
        detectQuestion(in: newLines)
    }

    private func detectQuestion(in newLines: [TranscriptLine]) {
        guard !newLines.isEmpty, config.autoSuggest, recordingPhase != .finishing else { return }
        if let question = trigger.evaluate(transcript: transcript.cleaned, newLines: newLines, now: .now) {
            logger.info("Question (\(question.reasons.joined(separator: ","), privacy: .public)): \(question.question, privacy: .private)")
            ask(.question(question.question), reasons: question.reasons)
        }
    }

    // MARK: - Asking

    func ask(_ request: Request, reasons: [String] = []) {
        guard let meeting, config.meetingsEnabled, recordingPhase != .finishing else { return }
        let ready = config.agents.filter { agentStates[$0.id] == .ready }
        guard !ready.isEmpty else { return }
        let card = Card(
            meeting: meeting.id, request: request, answers: Dictionary(uniqueKeysWithValues: ready.map { ($0.id, Answer.waiting) }),
            privateMode: config.privateMode)
        cards.append(card)
        record(.request(.init(id: card.id, request: request, reasons: reasons, agents: ready.map(\.id))), meeting: meeting.id)

        let lines = transcript.cleaned
        let asked = ContinuousClock.now
        for spec in ready {
            guard let session = sessions[spec.id] else { continue }
            let unsent = lines.filter { !(sentLines[spec.id]?.contains($0.key) ?? false) }
            sentLines[spec.id, default: []].formUnion(unsent.map(\.key))
            let instructions = config.allInstructions
            let changed = sentInstructions[spec.id] == instructions ? nil : instructions
            sentInstructions[spec.id] = instructions
            let prompt = Prompts.ask(name: config.name, newLines: unsent, request: request, instructions: changed, privateMode: config.privateMode)
            let previous = turns[spec.id]
            turns[spec.id] = Task {
                await session.cancelTurn()
                await previous?.value
                _ = await stream(prompt, to: session, card: card, agent: spec.id, asked: asked)
            }
        }
    }

    private static func isCancellation(_ error: any Error) -> Bool {
        if error is CancellationError { return true }
        if case AgentError.cancelled = error { return true }
        return false
    }

    private struct StreamOutcome {
        let error: (any Error)?
        let producedOutput: Bool
        let answer: Answer
    }

    private func stream(
        _ prompt: String, to session: AgentSession, card: Card, agent: String, asked: ContinuousClock.Instant,
        assistantUpdates: AsyncThrowingStream<AgentSession.Update, any Error>? = nil
    ) async -> StreamOutcome {
        var failure: (any Error)?
        var text = ""
        var firstWords: Duration?
        var firstActivity: Duration?
        let answer: Answer
        var options: [String: String] = [:]
        do {
            let updates = if let assistantUpdates { assistantUpdates } else { try await session.prompt(prompt) }
            options = await session.turnOptions
            for try await update in updates {
                try Task.checkCancellation()
                if firstActivity == nil { firstActivity = .now - asked }
                switch update {
                case .activity(let label):
                    showActivity(label, for: card.id, agent: agent)
                case .text(let chunk):
                    if firstWords == nil {
                        let latency = ContinuousClock.now - asked
                        firstWords = latency
                        arrived(card: card.id, agent: agent, after: latency)
                    }
                    text += chunk
                    if !Prompts.abstain.hasPrefix(text) { setAnswer(.streaming(text), card: card.id, agent: agent) }
                }
            }
            if firstWords == nil, !Task.isCancelled, cards.last(where: { $0.id == card.id })?.learned.isEmpty == false {
                // A learned habit always shows, even when the assistant had nothing to add.
                text = "Got it."
                let latency = ContinuousClock.now - asked
                firstWords = latency
                arrived(card: card.id, agent: agent, after: latency)
            }
            let final = text.trimmingCharacters(in: .whitespacesAndNewlines)
            answer =
                if Task.isCancelled || !isCurrent(session) { .stopped(text) }
                // The question on screen already says what the assistant is waiting for.
                else if let request = assistantRequest, request.id == card.id, let question = pendingQuestion,
                    question.requestID == request.toolID { .abstained }
                else if let request = assistantRequest, request.id == card.id, pendingQuestion?.requestID != request.toolID,
                    let issue = computer?.issue(usedTools: request.usedTools) {
                    .unconfirmed(issue, final == Prompts.abstain || final == "…" ? "" : final)
                }
                else if final.isEmpty || final == Prompts.abstain || final == "…" { .abstained }
                else { .done(final) }
        } catch AgentError.cancelled {
            answer = .stopped(text)
        } catch {
            failure = error
            answer = Task.isCancelled || !isCurrent(session) ? .stopped(text) : .failed(error.localizedDescription)
        }
        let question = answer == .abstained && assistantRequest?.id == card.id && pendingQuestion?.requestID == assistantRequest?.toolID
            ? pendingQuestion?.question : nil
        finish(
            answer, card: card, agent: agent, prompt: prompt, options: options, text: question ?? (answer == .abstained ? "" : text), firstWords: firstWords,
            asked: asked, firstActivity: firstActivity)
        return StreamOutcome(error: failure, producedOutput: firstWords != nil || firstActivity != nil, answer: answer)
    }

    private func finish(
        _ answer: Answer, card: Card, agent: String, prompt: String, options: [String: String], text: String,
        firstWords: Duration?, asked: ContinuousClock.Instant, firstActivity: Duration? = nil
    ) {
        setAnswer(answer, card: card.id, agent: agent)
        if !answer.isStopped, cards.last(where: { $0.id == card.id })?.hasReply == true { replies.show(card.id, asked: !card.unprompted) }

        let (outcome, failure): (HistoryEvent.Attempt.Outcome, String?) =
            switch answer {
            case .done, .streaming, .waiting: (.answered, nil)
            case .abstained: (.abstained, nil)
            case .failed(let message): (.failed, message)
            case .unconfirmed(let issue, _): (.failed, issue.rawValue)
            case .stopped: (.stopped, nil)
            }
        record(
            .attempt(
                .init(
                    request: card.id, agent: agent, options: options, prompt: prompt, outcome: outcome, text: text,
                    error: failure, firstWords: firstWords, duration: .now - asked, speech: card.voice, firstActivity: firstActivity)),
            meeting: card.meeting, privateMode: card.privateMode)
    }

    private func isCurrent(_ session: AgentSession) -> Bool {
        assistant === session || sessions.values.contains { $0 === session }
    }

    private func arrived(card id: UUID, agent: String, after latency: Duration) {
        logger.info("\(agent, privacy: .public) first words after \(latency, privacy: .public)")
        guard let index = cards.firstIndex(where: { $0.id == id }) else { return }
        cards[index].arrived.append(agent)
        cards[index].latency[agent] = latency
    }

    private func setAnswer(_ answer: Answer, card id: UUID, agent: String) {
        guard let index = cards.firstIndex(where: { $0.id == id }) else { return }
        cards[index].answers[agent] = answer
    }

    private func logRouting(_ write: (RoutingLog) throws -> Void) {
        guard RoutingLog.isEnabled(config) else { return }
        do {
            try write(routingLog)
            if !hasRoutingLog { hasRoutingLog = true }
        } catch {
            logger.error("Couldn't save the routing log: \(error.localizedDescription, privacy: .public)")
        }
    }

    private func logRouting(_ answer: Answer, id: UUID) {
        let outcome: (RoutingLog.Outcome, String)? =
            switch answer {
            case .done(let detail): (.done, detail)
            case .failed(let detail): (.failed, detail)
            case .unconfirmed(let issue, _): (.failed, issue.rawValue)
            case .stopped(let detail): (.stopped, detail)
            case .waiting, .streaming, .abstained: nil
            }
        guard let (kind, detail) = outcome else { return }
        logRouting { try $0.outcome(kind, detail: detail, id: id, config: config) }
    }

    private func record(_ event: HistoryEvent, meeting: String, privateMode: Bool = false) {
        do {
            try history.append(event, meeting: meeting, privateMode: privateMode || config.privateMode)
        } catch {
            logger.error("Couldn't save history for \(meeting, privacy: .public): \(error.localizedDescription, privacy: .public)")
        }
    }

    // MARK: - Agents

    private func startAgent(_ spec: AgentSpec, knowledge: Task<Void, Never>? = nil) {
        agentStates[spec.id] = .starting
        sentLines[spec.id] = []
        let mcpServers = self.mcpServers
        let meetingID = meeting?.id
        let started = ContinuousClock.now
        turns[spec.id] = Task {
            do {
                let session = try await makeSession(spec, log: spec.id, tools: mcpServers.isEmpty ? [] : PermissionPolicy.hexTools)
                guard !Task.isCancelled else { return await session.stop() }
                sessions[spec.id] = session
                let options = try await session.start(cwd: ConfigFile.workspace, mcpServers: mcpServers)
                remember(options, byModel: await session.modelOptions, for: spec)
                await knowledge?.value
                guard sessions[spec.id] === session else { return }
                sentInstructions[spec.id] = config.allInstructions
                let primer = self.primer(searchMeetings: !mcpServers.isEmpty)
                try await session.prime(primer)
                guard sessions[spec.id] === session else { return }
                agentStates[spec.id] = .ready
                if let meetingID { record(.session(.init(agent: spec, primer: primer)), meeting: meetingID) }
                logger.info("\(spec.id, privacy: .public) ready after \(ContinuousClock.now - started, privacy: .public)")
            } catch {
                guard !Task.isCancelled else { return }
                agentStates[spec.id] = .failed(error.localizedDescription)
                logger.error("\(spec.id, privacy: .public) failed: \(error.localizedDescription, privacy: .public)")
            }
        }
    }

    private func stopAgent(_ id: String) {
        turns.removeValue(forKey: id)?.cancel()
        if let session = sessions.removeValue(forKey: id) {
            Task { await session.stop() }
        }
        agentStates[id] = .off
    }

    /// Reloads a provider's live status and model options without a separate Test prompt.
    func refreshProvider(_ id: String) {
        guard let spec = config.agents.first(where: { $0.id == id }) else { return }
        optionErrors[id] = nil
        probes[id] = nil
        limitedProviders.removeValue(forKey: id)
        if assistantAgent?.id == id, meeting == nil, spec.enabled {
            connectAssistant()
            return
        }
        loadOptions(spec)
    }

    /// Times a one-word answer from a fresh session.
    func test(_ id: String) {
        guard let spec = config.agents.first(where: { $0.id == id }), probes[id] != .running else { return }
        probes[id] = .running
        Task {
            do {
                let session = try await makeSession(spec, log: "\(id)-test")
                defer { Task { await session.stop() } }
                let options = try await session.start(cwd: ConfigFile.workspace, mcpServers: [], probeModels: true)
                remember(options, byModel: await session.modelOptions, replaceAllModels: true, for: spec)
                let latency = try await session.testConnection()
                guard config.agents.contains(spec) else { return }
                probes[id] = .answered(latency)
            } catch {
                guard config.agents.contains(spec) else { return }
                probes[id] = .failed(error.localizedDescription)
            }
        }
    }

    func shutdown() {
        monitor.shutdown()
        cancelLocalTurn()
        stopContinuousAssistant()
        microphone.stopStandby()
        control.clear()
        control.listen(false)
        knowledgeLoad?.cancel()
        calendarTask?.cancel()
        meetingListener?.stop()
        assistantStartup?.cancel()
        if let request = assistantRequest { stopAssistantRequest(request.id) }
        computer?.stop()
        for approval in approvals { answer(approval.id, approved: false) }
        cancelSpeech()
        for id in Array(sessions.keys) { stopAgent(id) }
        if let assistant { Task { await assistant.stop() } }
        assistant = nil
        decisionInstallTask?.cancel()
        decisionSyncTask?.cancel()
        if let decider { Task { await decider.stop() } }
        decider = nil
        if let engine { Task { await engine.stop() } }
        approvalListener?.stop()
    }
}

extension Coordinator {
    var canToggleRecording: Bool {
        config.setupComplete && config.meetingsEnabled && !annotator.isActive
            && (recordingPhase == .recording || (recordingPhase == .idle && meeting == nil))
    }

    func toggleRecording() {
        if recordingPhase == .recording { return stopRecording() }
        guard canToggleRecording else { return }
        Task { _ = try? await startRecording(title: "") }
    }

    func clearRecordingIssue() { recordingIssue = nil }

    private func startRecording(title: String) async throws -> MeetingRecording {
        reloadChangedConfig()
        guard recordingPhase == .idle, meeting == nil, !annotator.isActive, config.meetingsEnabled, config.setupComplete else {
            throw HexEngineError(message: "Hexpert isn't available to start another meeting.")
        }
        showOverlay()
        recordingPhase = .starting
        recordingIssue = nil
        upcoming = nil
        let source = MeetingCapture()
        capture = source
        let model = config.speechModel
        let language = config.speechLanguage
        do {
            guard let engine, engineState == .ready else {
                throw HexEngineError(message: "The speech model isn't ready. Check Settings › Voice.")
            }
            guard await AVCaptureDevice.requestAccess(for: .audio) else {
                throw HexEngineError(message: "Allow Hexpert to use the microphone in System Settings › Privacy & Security.")
            }
            guard capture === source else { throw CancellationError() }
            let audio = try await source.start(microphone: config.microphone)
            guard capture === source else { throw CancellationError() }
            let info = MeetingRecording(title: title)
            let archive = MeetingArchive.standard
            let recorder = try MeetingRecorder(archive: archive, recording: info)
            recordingPhase = .recording
            startMeeting(info.meeting, transcriptURL: archive.transcriptURL(info.id))
            recordingTask = Task {
                do {
                    let saved = try await recorder.record(
                        audio, transcribe: { wav in
                            try await engine.transcribe(wav, model: model, language: language, timeout: 12)
                        },
                        onLine: { line in await self.receive(line, for: info.id) },
                        onWarning: { message in await self.recordingWarning(message) },
                        onCaptureFailure: { message in
                            await source.stop()
                            await self.captureFailed(message)
                        })
                    if let message = saved.issue { recordingIssue = message }
                } catch {
                    await source.stop()
                    recordingIssue = "Couldn't finish saving the meeting. \(error.localizedDescription)"
                }
                endMeeting()
                capture = nil
                recordingTask = nil
                recordingPhase = .idle
                if model != config.speechModel || language != config.speechLanguage { reloadSpeechModel() }
            }
            return info
        } catch {
            await source.stop()
            if capture === source {
                recordingIssue = error.localizedDescription
                recordingPhase = .idle
                capture = nil
                if model != config.speechModel || language != config.speechLanguage { reloadSpeechModel() }
            }
            throw error
        }
    }

    private func receive(_ line: TranscriptLine, for id: UUID) {
        guard meeting?.id == id.uuidString else { return }
        transcript.append(line)
        detectQuestion(in: [line])
    }

    private func recordingWarning(_ message: String) {
        recordingIssue = message
    }

    private func captureFailed(_ message: String) {
        recordingPhase = .finishing
        recordingIssue = message
        showOverlay()
    }

    func stopRecording(reason: String? = nil) {
        guard let capture, recordingPhase == .recording || recordingPhase == .starting else { return }
        if recordingPhase == .starting {
            self.capture = nil
            recordingPhase = .idle
        } else {
            recordingPhase = .finishing
        }
        Task { await capture.stop(error: reason) }
    }

    var isStartingCapture: Bool { localBuffer.isStarting || liveWindowBuffer.isStarting }

    func closeCaptures() async {
        await localBuffer.close()
        await liveWindowBuffer.close()
    }

    func finishRecordingBeforeQuit() async {
        stopRecording()
        listensAfterAnnotation = false
        stopAnnotation()
        for _ in 0..<100 where annotator.isActive { try? await Task.sleep(for: .milliseconds(100)) }
        guard let task = recordingTask else { return }
        let timeout = Task {
            try await Task.sleep(for: .seconds(8))
            task.cancel()
        }
        await task.value
        timeout.cancel()
    }

    // MARK: - Annotations

    var canToggleAnnotation: Bool {
        guard config.setupComplete, config.annotations else { return false }
        return annotator.isRecording || (!annotator.isActive && recordingPhase == .idle)
    }

    func toggleAnnotation() {
        guard config.setupComplete, config.annotations else { return }
        if annotator.isActive { return stopAnnotation() }
        speechIssue = nil
        showOverlay()
        guard recordingPhase == .idle else {
            speechIssue = SpeechIssue(message: "Stop recording the meeting to start an annotation.")
            return
        }
        guard let engine, engineState == .ready else {
            speechIssue = SpeechIssue(message: "The speech model isn’t ready. Check Settings › Voice.")
            return
        }
        if let access = ComputerAccess.allCases.first(where: { !$0.granted }) {
            let page = SetupNeed.screenRecording.page(for: config).title
            speechIssue = SpeechIssue(message: "Allow \(access.rawValue) for Hexpert in Settings › \(page).")
            return
        }
        listensAfterAnnotation = assistantListening
        endListening()
        if speech != .idle { cancelSpeech() }
        let model = config.speechModel
        let language = config.speechLanguage
        annotator.start(
            microphone: config.microphone, hideFromSharing: config.hideFromSharing,
            transcribe: { try await engine.transcribe(samples: $0, model: model, language: language) },
            stops: { [decider] in await decider?.stopsAnnotation($0) ?? false },
            started: { self.chimes.play(.listening) },
            failed: { self.speechIssue = SpeechIssue(message: $0.localizedDescription) },
            changed: {
                self.updateStopGesture()
                self.hasAnnotations = FileManager.default.fileExists(atPath: ConfigFile.annotations.path)
                guard !self.annotator.isActive, self.listensAfterAnnotation else { return }
                self.listensAfterAnnotation = false
                self.startContinuousAssistant()
            })
    }

    private func stopAnnotation() {
        if annotator.isRecording { chimes.play(.stopped) }
        annotator.stop()
    }

    /// What to type into another tool, or tell the assistant, to hand over the annotation a request is about.
    private func annotationNote(for text: String) -> String? {
        guard config.annotations,
            annotator.saved != nil || text.localizedCaseInsensitiveContains("annotat") || text.localizedCaseInsensitiveContains("anota")
        else { return nil }
        do { return try annotator.handOff(in: ConfigFile.workspace) } catch {
            logger.error("Couldn't share the annotation: \(error.localizedDescription, privacy: .public)")
            return nil
        }
    }

    /// Recording needs a yes when the assistant asks, since a page it read could have told it to.
    private func annotate(_ request: AnnotationRequest) async throws {
        guard conversation.allowsTools(request.annotationRequest) else { throw CancellationError() }
        let approval = ApprovalRequest(
            summary: "Record your screen and microphone for an annotation?", verb: "Record", requestID: request.annotationRequest)
        guard try await requestApproval(approval, fromAssistant: true) else { throw HexEngineError(message: "They declined.") }
        guard !annotator.isActive else { return }
        toggleAnnotation()
        if let issue = speechIssue?.message { throw HexEngineError(message: issue) }
    }

    func copyAnnotation() {
        guard let saved = annotator.saved else { return }
        NSPasteboard.general.clearContents()
        guard NSPasteboard.general.setString(saved.markdown(), forType: .string) else { return }
        annotator.close()
        speechIssue = SpeechIssue(message: "Copied to clipboard", copied: true)
    }

    func trashAnnotation(_ folder: URL? = nil) {
        let shared = ConfigFile.workspace.appending(path: "annotations")
        let copy = folder.map { shared.appending(path: $0.lastPathComponent) } ?? shared
        do {
            for url in [folder ?? ConfigFile.annotations, copy] where FileManager.default.fileExists(atPath: url.path) {
                try FileManager.default.trashItem(at: url, resultingItemURL: nil)
            }
            annotator.forget()
        } catch {
            speechIssue = SpeechIssue(message: "Couldn’t move the notes to the Trash. \(error.localizedDescription)")
        }
        hasAnnotations = FileManager.default.fileExists(atPath: ConfigFile.annotations.path)
    }

    private func startMeetingListener() {
        do {
            meetingListener = try MeetingListener(store: ConfigFile.store) { [weak self] command in
                guard let self else { throw HexEngineError(message: "Hexpert quit.") }
                return try await self.handle(command)
            }
        } catch {
            logger.error("Meeting controls unavailable: \(error.localizedDescription, privacy: .public)")
        }
    }

    private func handle(_ command: MeetingCommand) async throws -> JSONValue {
        reloadChangedConfig()
        guard config.meetingsEnabled, config.setupComplete else { throw HexEngineError(message: "Meetings are off or setup is incomplete.") }
        switch command {
        case .status:
            let state: String = switch recordingPhase {
            case .idle: meeting == nil ? "idle" : "following"
            case .starting: "starting"
            case .recording: "recording"
            case .finishing: "finishing"
            }
            return [
                "state": .string(state), "id": meeting.map { .string($0.id) } ?? .null,
                "title": meeting.map { .string($0.title) } ?? .null, "issue": recordingIssue.map(JSONValue.string) ?? .null,
            ]
        case .record(let title, let fromAssistant, let requestID):
            guard !annotator.isActive else { throw HexEngineError(message: "An annotation is being recorded. Stop it first.") }
            guard canToggleRecording, recordingPhase == .idle else { throw HexEngineError(message: "A meeting is already in progress.") }
            let name = title.split(whereSeparator: \.isWhitespace).joined(separator: " ")
            let subject = name.isEmpty ? "this meeting" : "“\(name.prefix(100))”"
            try await confirmRecordingChange(
                "Record \(subject) with your microphone and Mac audio?", verb: "Record", fromAssistant: fromAssistant == true, requestID: requestID)
            return try await startRecording(title: name).summary
        case .stop(let id, let fromAssistant, let requestID):
            guard recordingPhase == .recording, let active = meeting, id == nil || id?.uuidString == active.id else {
                throw HexEngineError(message: "No matching Hexpert recording is running.")
            }
            try await confirmRecordingChange(
                "Stop recording “\(active.title.prefix(100))”?", verb: "Stop Recording", fromAssistant: fromAssistant == true, requestID: requestID)
            guard recordingPhase == .recording, meeting?.id == active.id else {
                throw HexEngineError(message: "The recording has already ended.")
            }
            stopRecording()
            await recordingTask?.value
            return ["state": "stopped", "id": .string(active.id), "issue": recordingIssue.map(JSONValue.string) ?? .null]
        }
    }

    private func confirmRecordingChange(_ summary: String, verb: String, fromAssistant: Bool, requestID: String?) async throws {
        guard !pendingMeetingCommand else { throw HexEngineError(message: "A recording request is already waiting for approval.") }
        pendingMeetingCommand = true
        defer { pendingMeetingCommand = false }
        guard try await requestApproval(ApprovalRequest(summary: summary, verb: verb, requestID: requestID), fromAssistant: fromAssistant) else {
            throw HexEngineError(message: "Recording request declined.")
        }
    }

    private func watchCalendar() {
        calendarTask?.cancel()
        calendarIssue = nil
        upcoming = nil
        guard config.setupComplete, config.meetingsEnabled, config.meetingReminders else { return }
        calendarTask = Task {
            let calendar = MeetingCalendar()
            while !Task.isCancelled {
                do {
                    let events = try await calendar.events(at: .now)
                    try Task.checkCancellation()
                    calendarIssue = nil
                    for _ in 0..<10 {
                        updateReminders(events, at: .now)
                        try await Task.sleep(for: .seconds(1))
                    }
                } catch is CancellationError {
                    return
                } catch {
                    guard !Task.isCancelled else { return }
                    upcoming = nil
                    calendarIssue = error.localizedDescription
                    try? await Task.sleep(for: .seconds(15))
                }
            }
        }
    }

    func updateReminders(_ meetings: [UpcomingMeeting], at now: Date) {
        guard config.meetingsEnabled, config.meetingReminders, recordingPhase == .idle, meeting == nil else { return }
        let next = reminders.next(in: meetings, at: now)
        if let next, upcoming?.id != next.id { showOverlay() }
        if next != upcoming { upcoming = next }
    }

    func dismissReminder() {
        if let upcoming { reminders.dismiss(upcoming) }
        upcoming = nil
    }

    func join(_ call: UpcomingMeeting, record: Bool) {
        guard call == upcoming, call.isDue(at: .now), config.meetingsEnabled, config.meetingReminders else { return }
        guard NSWorkspace.shared.open(call.url) else {
            recordingIssue = "Couldn't open the \(call.provider) link."
            return
        }
        dismissReminder()
        if record { Task { _ = try? await startRecording(title: call.title) } }
    }
}

extension HexEngine.Progress {
    fileprivate var engineState: EngineState {
        switch self {
        case .downloading(let fraction): .downloading(fraction)
        case .verifying, .loading: .loading
        }
    }
}
