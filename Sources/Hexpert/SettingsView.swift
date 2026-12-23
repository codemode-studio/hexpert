import AppKit
import HexpertCore
import ServiceManagement
import SwiftUI

enum SettingsPage: Identifiable {
    case assistant, speech, providers, integrations, computer, knowledge, meetings, presets, history

    static let groups: [[Self]] = [
        [.assistant, .speech, .providers],
        [.integrations, .computer, .knowledge],
        [.meetings, .presets],
        [.history],
    ]

    var id: Self { self }

    var title: String {
        switch self {
        case .assistant: "Assistant"
        case .integrations: "Mac Integrations"
        case .computer: "Computer Use"
        case .meetings: "Meetings"
        case .speech: "Speech"
        case .providers: "Providers"
        case .presets: "Meeting Presets"
        case .knowledge: "Knowledge Base"
        case .history: "History"
        }
    }

    var symbol: String {
        switch self {
        case .assistant: "waveform"
        case .integrations: "macwindow"
        case .computer: "cursorarrow.motionlines"
        case .meetings: "person.2.fill"
        case .speech: "mic.fill"
        case .providers: "sparkles"
        case .presets: "text.book.closed.fill"
        case .knowledge: "book.fill"
        case .history: "clock.fill"
        }
    }

    var color: Color {
        switch self {
        case .assistant: .indigo
        case .integrations: .blue
        case .computer: .purple
        case .meetings: .green
        case .speech: .teal
        case .providers: Color(red: 0.37, green: 0.36, blue: 0.9)
        case .presets: Color(red: 0.75, green: 0.35, blue: 0.95)
        case .knowledge: .orange
        case .history: .blue
        }
    }

    var keywords: String {
        switch self {
        case .assistant: "name about profile provider preferred fallback default model private mode privacy screen sharing spaces position overlay general open at login startup launch keyboard shortcuts hotkey stop escape automatic local routing log voice recordings audio decision model d1 llama"
        case .integrations: "actions permissions finder files spotlight search contacts mail messages imessage shortcuts automation"
        case .computer: "cua accessibility screen recording screenshots cursor allowed apps click type scroll permissions controls"
        case .meetings: "hex recording microphone system audio calendar reminders video join earlier search suggest automatically keyboard shortcuts hotkey"
        case .speech: "dictation dictate text talk voice microphone model parakeet whisper language auto keyboard shortcuts hotkey push to talk hold accessibility idle sleep silence continuous noise"
        case .providers: "claude codex grok gemini antigravity copilot cursor acp registry harness model effort test agent"
        case .presets: (["instructions"] + InstructionPreset.all.map(\.name)).joined(separator: " ")
        case .knowledge: "memory memories remember forget erase delete files folders facts context resume notes"
        case .history: "meetings calls questions answers past previous transcript"
        }
    }
}

struct SettingsView: View {
    @Bindable var coordinator: Coordinator
    let showTitle: (String) -> Void
    @State private var search = ""

    var body: some View {
        let page = coordinator.settingsPage
        NavigationSplitView {
            List(selection: $coordinator.settingsPage) {
                ForEach(groups, id: \.self) { group in
                    Section {
                        ForEach(group) { row($0) }
                    }
                }
            }
            .searchable(text: $search, placement: .sidebar, prompt: "Search Settings")
            .navigationSplitViewColumnWidth(220)
            .onChange(of: groups) { _, groups in
                let pages = groups.joined()
                if page.map(pages.contains) != true { coordinator.settingsPage = pages.first }
            }
        } detail: {
            Group {
                switch page {
                case nil: ContentUnavailableView.search(text: search)
                case .assistant: AssistantPage(coordinator: coordinator)
                case .integrations: MacIntegrationsPage(coordinator: coordinator)
                case .computer: ComputerUsePage(coordinator: coordinator)
                case .meetings: MeetingsPage(coordinator: coordinator)
                case .speech: SpeechPage(coordinator: coordinator)
                case .providers: ProvidersPage(coordinator: coordinator)
                case .presets: PresetsPage(coordinator: coordinator)
                case .knowledge: KnowledgePage(coordinator: coordinator)
                case .history: HistoryPage(coordinator: coordinator)
                }
            }
            .formStyle(.grouped)
        }
        .onChange(of: page, initial: true) {
            if let page, !groups.joined().contains(page) { search = "" }
            showTitle(page?.title ?? "Settings")
        }
    }

    private var groups: [[SettingsPage]] {
        let groups = SettingsPage.groups.map { group in
            group.filter { $0 != .presets || coordinator.config.meetingsEnabled }
        }
        let query = search.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !query.isEmpty else { return groups }
        let matches = groups.joined().filter { "\($0.title) \($0.keywords)".localizedCaseInsensitiveContains(query) }
        return matches.isEmpty ? [] : [matches]
    }

    private func row(_ page: SettingsPage) -> some View {
        Label { Text(page.title) } icon: { SettingsTile(symbol: page.symbol, color: page.color) }
            .tag(page)
    }
}

/// The name of a setting, dimmed so the values beside it stand out.
enum SettingsRow {
    static let height: CGFloat = 24
    static let iconWidth: CGFloat = 24
    static let spacing: CGFloat = 8
    static let privateModeHint = "Masks sensitive details in replies and History, and hides action approvals until reviewed."
}

struct RowLabel: View {
    let text: String
    let symbol: String?
    let detail: String?

    init(_ text: String, symbol: String? = nil, detail: String? = nil) {
        self.text = text
        self.symbol = symbol
        self.detail = detail
    }

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: SettingsRow.spacing) {
            if let symbol {
                Image(systemName: symbol)
                    .frame(width: SettingsRow.iconWidth)
                    .foregroundStyle(.secondary)
                    .accessibilityHidden(true)
            }
            VStack(alignment: .leading, spacing: 2) {
                Text(text).foregroundStyle(Color.primary.opacity(0.7))
                if let detail {
                    Text(detail).font(.callout).foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        }
        .frame(minHeight: SettingsRow.height)
    }
}

struct SettingsTile: View {
    let symbol: String
    let color: Color
    var size: CGFloat = 22

    var body: some View {
        RoundedRectangle(cornerRadius: size * 0.27, style: .continuous)
            .fill(color.gradient)
            .frame(width: size, height: size)
            .overlay {
                Image(systemName: symbol).font(.system(size: size * 0.5, weight: .semibold)).foregroundStyle(.white)
            }
    }
}

extension Coordinator {
    func binding<Value>(_ keyPath: WritableKeyPath<OverlayConfig, Value>) -> Binding<Value> {
        Binding(get: { self.config[keyPath: keyPath] }, set: { value in self.update { $0[keyPath: keyPath] = value } })
    }
}

// MARK: - Assistant

private struct AssistantPage: View {
    let coordinator: Coordinator

    private var enabledAgents: [AgentSpec] { coordinator.config.agents.filter(\.enabled) }
    private var orderedEnabledAgents: [AgentSpec] { coordinator.config.orderedEnabledAgents }

    private var provider: Binding<String?> {
        Binding(
            get: {
                let config = coordinator.config
                return config.assistant == config.assistantAgent?.id ? config.assistant : nil
            },
            set: { id in coordinator.update { $0.assistant = id } })
    }

    private var isAutomatic: Bool { provider.wrappedValue == nil }

    private var preferredProvider: Binding<String> {
        Binding(
            get: { coordinator.config.preferredAssistantAgent?.id ?? enabledAgents.first?.id ?? "" },
            set: { id in coordinator.update { $0.preferredAssistant = id } })
    }

    private var activeAgent: AgentSpec? { coordinator.assistantAgent }

    private func roleBadge(for agent: AgentSpec) -> ProviderRoleBadge? {
        let preferredID = coordinator.config.preferredAssistantAgent?.id
        let activeID = coordinator.assistantAgent?.id
        if agent.id == preferredID {
            return ProviderRoleBadge(title: "Preferred", color: .accentColor)
        }
        if agent.id == activeID {
            return ProviderRoleBadge(title: "Active", color: .green)
        }
        return ProviderRoleBadge(title: "Fallback", color: .secondary)
    }

    var body: some View {
        Form {
            Section {
                Picker(selection: provider) {
                    Text("Automatic").tag(String?.none)
                    ForEach(enabledAgents) { Text($0.name).tag(String?.some($0.id)) }
                } label: {
                    RowLabel("Provider", symbol: "sparkles",
                             detail: coordinator.assistantState.help(coordinator.assistantAgent?.name ?? "The assistant"))
                }
                if isAutomatic, enabledAgents.count > 1 {
                    Picker(selection: preferredProvider) {
                        ForEach(enabledAgents) { agent in
                            Text(agent.name).tag(agent.id)
                        }
                    } label: {
                        RowLabel(
                            "Preferred Provider",
                            symbol: "star",
                            detail: "Tried first in Automatic mode before falling back to another enabled provider.")
                    }
                }
                if !isAutomatic, let agent = activeAgent {
                    ProviderModelRow(coordinator: coordinator, agent: agent, roleBadge: nil, showIcon: false)
                } else if isAutomatic, enabledAgents.count == 1, let agent = enabledAgents.first {
                    ProviderModelRow(coordinator: coordinator, agent: agent, roleBadge: nil, showIcon: false)
                }
            } footer: {
                if isAutomatic, enabledAgents.count > 1 {
                    let first = coordinator.config.preferredAssistantAgent?.name ?? enabledAgents[0].name
                    Text("If \(first) fails or reaches its usage limit, Automatic can switch to another enabled provider and share your request, profile, knowledge and earlier work.")
                }
            }
            if isAutomatic, enabledAgents.count > 1 {
                Section {
                    ForEach(orderedEnabledAgents) { agent in
                        ProviderModelRow(
                            coordinator: coordinator,
                            agent: agent,
                            roleBadge: roleBadge(for: agent),
                            showIcon: true)
                    }
                } header: {
                    Text("Default Models")
                } footer: {
                    Text("Each provider uses its own default model, effort, and speed whenever Automatic selects it.")
                }
            }
            Section {
                LabeledContent { KeyCaps(["esc", "esc"]) } label: {
                    RowLabel("Stop Request", symbol: "stop.circle")
                }
                Toggle(isOn: coordinator.binding(\.localRouting)) {
                    RowLabel("Fast Local Actions", symbol: "bolt", detail: "Open or stop apps and control recording locally without calling a provider.")
                }
                if coordinator.config.localRouting {
                    LabeledContent {
                        switch coordinator.decisionModelState {
                        case .notInstalled:
                            Button("Download \(DecisionModelSpec.d1_2B.name) (1.1 GB)") {
                                coordinator.installDecisionModel()
                            }
                        case .downloading(_, let fraction):
                            HStack(spacing: 8) {
                                ProgressView(value: fraction).frame(width: 110)
                                Button("Cancel", action: coordinator.cancelDecisionModelInstall)
                            }
                        case .verifying:
                            HStack(spacing: 8) {
                                ProgressView().controlSize(.small)
                                Button("Cancel", action: coordinator.cancelDecisionModelInstall)
                            }
                        case .loading:
                            ProgressView().controlSize(.small)
                        case .ready:
                            HStack(spacing: 10) {
                                Label("Ready", systemImage: "checkmark.circle.fill").foregroundStyle(.green)
                                Button("Remove", role: .destructive, action: coordinator.removeDecisionModel)
                            }
                        case .failed:
                            HStack(spacing: 8) {
                                Button("Try Again") { coordinator.installDecisionModel() }
                                if coordinator.hasLocalDecisionModelFiles {
                                    Button("Remove", role: .destructive, action: coordinator.removeDecisionModel)
                                }
                            }
                        }
                    } label: {
                        RowLabel("Local Decision Model", symbol: "cpu", detail: coordinator.decisionModelDetail)
                    }
                    Toggle(isOn: coordinator.binding(\.routingLog)) {
                        RowLabel(
                            "Log Routing Decisions", symbol: "list.bullet.rectangle",
                            detail: "Records what Hexpert hears, including speech it ignores, on this Mac only.")
                    }
                    if coordinator.config.routingLog {
                        Toggle(isOn: coordinator.binding(\.routingAudio)) {
                            RowLabel(
                                "Save Voice Recordings", symbol: "waveform",
                                detail: "Keeps the last \(RoutingLog.maxClips) clips, including overheard speech, on this Mac only.")
                        }
                    }
                    if coordinator.hasRoutingLog {
                        LabeledContent {
                            Button("Delete All", role: .destructive, action: coordinator.deleteRoutingLog)
                        } label: {
                            RowLabel("Saved Routing Logs", symbol: "folder")
                        }
                    }
                }
            }
            Section("General") {
                Toggle(isOn: coordinator.binding(\.openAtLogin)) {
                    RowLabel("Open at Login", symbol: "power", detail: coordinator.loginItemIssue)
                }
                if coordinator.loginItemNeedsApproval {
                    LabeledContent {
                        Button("Open System Settings", action: SMAppService.openSystemSettingsLoginItems)
                    } label: {
                        RowLabel("Turned off in System Settings", symbol: "exclamationmark.triangle")
                    }
                }
            }
            Section("Profile") {
                TextField(text: coordinator.binding(\.name)) { RowLabel("Name", symbol: "person") }
                VStack(alignment: .leading, spacing: 8) {
                    RowLabel("About You", symbol: "text.alignleft")
                    TextEditor(text: coordinator.binding(\.about))
                        .font(.body)
                        .frame(minHeight: 72)
                        .scrollContentBackground(.hidden)
                        .padding(8)
                        .background(.quaternary.opacity(0.5), in: .rect(cornerRadius: 8))
                }
            }
            Section("Overlay") {
                ShortcutRecorderRow(coordinator: coordinator, slot: .overlay)
                Picker(selection: coordinator.binding(\.position)) {
                    ForEach(OverlayPosition.allCases, id: \.self) { Text($0.title).tag($0) }
                } label: {
                    RowLabel("Position", symbol: "macwindow")
                }
                Toggle(isOn: coordinator.binding(\.privateMode)) {
                    RowLabel("Private Mode", symbol: "lock", detail: SettingsRow.privateModeHint)
                }
                Toggle(isOn: coordinator.binding(\.hideFromSharing)) { RowLabel("Hide from screen sharing", symbol: "eye.slash") }
                Toggle(isOn: coordinator.binding(\.allSpaces)) { RowLabel("Show on every Space and over full-screen apps", symbol: "square.on.square") }
            }
        }
        .onAppear {
            coordinator.ensureOptionsLoaded()
            coordinator.syncLoginItem()
        }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in coordinator.syncLoginItem() }
    }
}

private struct ProviderRoleBadge {
    let title: String
    let color: Color
}

private struct ProviderModelRow: View {
    let coordinator: Coordinator
    let agent: AgentSpec
    let roleBadge: ProviderRoleBadge?
    let showIcon: Bool

    private var options: [SessionOption] { coordinator.agentOptions[agent.id] ?? [] }
    private var modelOption: SessionOption? { options.first { $0.category == "model" } }
    private var effortOption: SessionOption? { options.first { $0.category == "thought_level" } }
    private var speedOption: SessionOption? { options.first { $0.category == "speed" } }
    private var hasAnyOption: Bool { modelOption != nil || effortOption != nil || speedOption != nil }
    private var hasFetchedOptions: Bool { coordinator.agentOptions[agent.id] != nil }

    private var isLoading: Bool {
        coordinator.loadingOptions.contains(agent.id)
            || (coordinator.meeting == nil && coordinator.assistantAgent?.id == agent.id && coordinator.assistantState == .starting)
    }

    private var optionError: String? {
        if coordinator.meeting == nil, coordinator.assistantAgent?.id == agent.id,
           case .failed(let message) = coordinator.assistantState {
            return message
        }
        return coordinator.optionErrors[agent.id]
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(spacing: SettingsRow.spacing) {
                if showIcon {
                    ProviderIcon(id: agent.id, size: 20)
                        .frame(width: SettingsRow.iconWidth)
                    Text(agent.name)
                        .fontWeight(.medium)
                    if let roleBadge {
                        Text(roleBadge.title)
                            .font(.caption2.weight(.semibold))
                            .foregroundStyle(roleBadge.color)
                            .padding(.horizontal, 6)
                            .padding(.vertical, 2)
                            .background(roleBadge.color.opacity(0.14), in: .capsule)
                    }
                } else {
                    RowLabel("Default Model", symbol: "cpu")
                }
                Spacer(minLength: 8)
                if isLoading, !hasAnyOption {
                    HStack(spacing: 6) {
                        ProgressView().controlSize(.small)
                        Text("Loading models…")
                            .font(.callout)
                            .foregroundStyle(.secondary)
                    }
                } else if let error = optionError, !hasAnyOption {
                    HStack(spacing: 8) {
                        Text("Unavailable")
                            .font(.callout)
                            .foregroundStyle(.secondary)
                            .help(error)
                        Button("Retry") { coordinator.refreshProvider(agent.id) }
                            .controlSize(.small)
                    }
                } else if !hasAnyOption {
                    HStack(spacing: 8) {
                        Text(hasFetchedOptions ? "No selectable models" : "Models not loaded")
                            .font(.callout)
                            .foregroundStyle(.secondary)
                        if !hasFetchedOptions {
                            Button("Load") { coordinator.refreshProvider(agent.id) }
                                .controlSize(.small)
                        }
                    }
                }
            }
            if hasAnyOption {
                ProviderOptionPickers(coordinator: coordinator, agent: agent, inForm: true)
                    .padding(.leading, SettingsRow.iconWidth + SettingsRow.spacing)
            }
        }
        .padding(.vertical, 2)
    }
}

private struct ProviderOptionPickers: View {
    let coordinator: Coordinator
    let agent: AgentSpec
    var inForm = false

    private var baseOptions: [SessionOption] { coordinator.agentOptions[agent.id] ?? [] }
    private var modelOption: SessionOption? { baseOptions.first { $0.category == "model" } }
    private var currentModel: String? { modelOption.map { agent.defaultModelValue(in: $0) } }
    private var options: [SessionOption] { coordinator.options(for: agent.id, model: currentModel) }
    private var effortOption: SessionOption? { options.first { $0.category == "thought_level" } }
    private var speedOption: SessionOption? { options.first { $0.category == "speed" } }
    private var pickerLeadingInset: CGFloat { inForm ? -8 : 0 }

    private func selectedValue(in option: SessionOption) -> String {
        if let saved = agent.options[option.id], option.choices.contains(where: { $0.value == saved }) {
            return saved
        }
        return option.currentValue
    }

    var body: some View {
        HStack(alignment: .top, spacing: 14) {
            if let modelOption, let currentModel {
                let choices = agent.visibleModelChoices(in: modelOption, preserving: currentModel)
                VStack(alignment: .leading, spacing: 3) {
                    Text("Model")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Picker("Model", selection: Binding(
                        get: { currentModel },
                        set: { new in coordinator.updateAgent(agent.id) { $0.options[modelOption.id] = new } }
                    )) {
                        ForEach(choices, id: \.value) { Text($0.name).tag($0.value) }
                    }
                    .labelsHidden()
                    .fixedSize()
                    .padding(.leading, pickerLeadingInset)
                    .help("Default model for \(agent.name)")
                }
            }
            if let effortOption {
                VStack(alignment: .leading, spacing: 3) {
                    Text("Effort")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Picker("Reasoning Effort", selection: Binding(
                        get: { selectedValue(in: effortOption) },
                        set: { new in coordinator.updateAgent(agent.id) { $0.options[effortOption.id] = new } }
                    )) {
                        ForEach(effortOption.choices, id: \.value) { Text($0.name).tag($0.value) }
                    }
                    .labelsHidden()
                    .fixedSize()
                    .padding(.leading, pickerLeadingInset)
                    .help("Reasoning effort for \(agent.name)")
                }
            }
            if let speedOption {
                VStack(alignment: .leading, spacing: 3) {
                    Text("Speed")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Picker("Speed", selection: Binding(
                        get: { selectedValue(in: speedOption) },
                        set: { new in coordinator.updateAgent(agent.id) { $0.options[speedOption.id] = new } }
                    )) {
                        ForEach(speedOption.choices, id: \.value) { choice in
                            Text(SpeedChoiceLabel.text(for: choice)).tag(choice.value)
                        }
                    }
                    .labelsHidden()
                    .fixedSize()
                    .padding(.leading, pickerLeadingInset)
                    .help("Speed tier for \(agent.name)")
                }
            }
        }
    }
}

private struct MeetingsPage: View {
    let coordinator: Coordinator

    var body: some View {
        Form {
            Section {
                Toggle(isOn: coordinator.binding(\.meetingsEnabled)) {
                    HStack(spacing: SettingsRow.spacing) {
                        SettingsTile(symbol: SettingsPage.meetings.symbol, color: SettingsPage.meetings.color, size: SettingsRow.iconWidth)
                        Text("Meetings").fontWeight(.semibold)
                    }
                    .frame(minHeight: SettingsRow.height)
                }
                .toggleStyle(.switch)
                .accessibilityLabel("Meetings")
            } footer: {
                if coordinator.recordingPhase == .recording { Text("Turning off Meetings stops this recording.") }
            }
            if coordinator.config.meetingsEnabled {
                Section {
                    LabeledContent {
                        if coordinator.meeting != nil, coordinator.recordingPhase == .idle {
                            Text("Recording in Hex").foregroundStyle(.secondary)
                        } else {
                            Button(coordinator.recordingPhase.action, action: coordinator.toggleRecording)
                                .disabled(!coordinator.canToggleRecording)
                        }
                    } label: {
                        RowLabel(coordinator.meeting?.title ?? "Microphone & System Audio", symbol: "waveform")
                            .lineLimit(2)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    if let issue = coordinator.recordingIssue {
                        Label(issue, systemImage: "exclamationmark.triangle").foregroundStyle(.orange)
                    }
                } footer: {
                    Text("Both audio tracks and the transcript are saved on this Mac.")
                }
                Section {
                    Toggle(isOn: coordinator.binding(\.meetingReminders)) {
                        RowLabel("Remind me 1 minute before video calls", symbol: "calendar")
                    }
                    if let issue = coordinator.calendarIssue {
                        LabeledContent {
                            Button("Open System Settings") {
                                if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Calendars") {
                                    NSWorkspace.shared.open(url)
                                }
                            }
                        } label: {
                            Text(issue).foregroundStyle(.secondary)
                        }
                    }
                } footer: {
                    if !coordinator.config.meetingReminders {
                        Text("macOS requires Full Calendar Access to read meeting links.")
                    }
                }
                Section {
                    ShortcutRecorderRow(coordinator: coordinator, slot: .record)
                    ShortcutRecorderRow(coordinator: coordinator, slot: .suggest)
                    Toggle(isOn: coordinator.binding(\.autoSuggest)) { RowLabel("Suggest answers automatically", symbol: "text.bubble") }
                    Toggle(isOn: coordinator.binding(\.searchMeetings)) {
                        RowLabel("Let providers search past meetings", symbol: "clock.arrow.circlepath")
                    }
                    if FileManager.default.isExecutableFile(atPath: coordinator.config.hexPath) {
                        Toggle(isOn: coordinator.binding(\.followHexMeetings)) {
                            RowLabel("Follow recordings in the Hex app", symbol: "link")
                        }
                    }
                }
            }
        }
    }
}

extension EngineState {
    func detail(model: String) -> String {
        switch self {
        case .off, .ready: "\(model), on this Mac"
        case .starting: "Starting \(model)"
        case .downloading(let fraction): "Downloading \(model) · \(fraction.formatted(.percent.precision(.fractionLength(0))))"
        case .loading: "Loading \(model)"
        case .failed(let message): message
        }
    }
}

extension OverlayPosition {
    var title: String {
        switch self {
        case .topLeft: "Top Left"
        case .topCenter: "Top Center"
        case .topRight: "Top Right"
        case .bottomLeft: "Bottom Left"
        case .bottomCenter: "Bottom Center"
        case .bottomRight: "Bottom Right"
        }
    }
}

// MARK: - Providers

private struct ProvidersPage: View {
    let coordinator: Coordinator
    @State private var selected: String?
    @State private var adding = false

    private var activeID: String? {
        if let selected, coordinator.config.agents.contains(where: { $0.id == selected }) { return selected }
        return coordinator.config.agents.first?.id
    }

    private var activeAgent: AgentSpec? {
        guard let activeID else { return nil }
        return coordinator.config.agents.first { $0.id == activeID }
    }

    var body: some View {
        HStack(spacing: 0) {
            VStack(spacing: 0) {
                ScrollView {
                    LazyVStack(spacing: 4) {
                        ForEach(coordinator.config.agents) { agent in
                            ProviderListItem(
                                coordinator: coordinator,
                                agent: agent,
                                selected: agent.id == activeID
                            ) {
                                selected = agent.id
                            }
                        }
                        Button { adding = true } label: {
                            HStack(spacing: 8) {
                                Image(systemName: "plus")
                                    .font(.system(size: 12, weight: .medium))
                                Text("Add provider")
                                    .font(.callout)
                                Spacer()
                            }
                            .foregroundStyle(.secondary)
                            .padding(.horizontal, 10)
                            .padding(.vertical, 8)
                            .contentShape(.rect)
                        }
                        .buttonStyle(.plain)
                    }
                    .padding(10)
                }
            }
            .frame(width: 225)
            Divider()
            if let agent = activeAgent {
                ProviderDetailPane(coordinator: coordinator, agent: agent) {
                    if selected == agent.id { selected = nil }
                }
            } else {
                ContentUnavailableView(
                    "No Providers",
                    systemImage: "sparkles",
                    description: Text("Add an ACP provider or run Hexpert 100% locally with the on-device decision model.")
                )
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
        .sheet(isPresented: $adding) {
            AddProviderSheet(coordinator: coordinator) { spec in
                selected = spec.id
            }
        }
    }
}

private struct ProviderListItem: View {
    let coordinator: Coordinator
    let agent: AgentSpec
    let selected: Bool
    let select: () -> Void

    private var status: ProviderStatus { ProviderStatus.resolve(for: agent, coordinator: coordinator) }

    var body: some View {
        HStack(spacing: 10) {
            ProviderIcon(id: agent.id, size: 20)
            VStack(alignment: .leading, spacing: 2) {
                Text(agent.name)
                    .font(.callout.weight(.semibold))
                    .lineLimit(1)
                Text(status.shortLabel)
                    .font(.caption)
                    .foregroundStyle(status.isError ? .red : .secondary)
                    .lineLimit(1)
            }
            Spacer(minLength: 4)
            Toggle("Enable \(agent.name)", isOn: Binding(
                get: { agent.enabled },
                set: { on in coordinator.updateAgent(agent.id) { $0.enabled = on } }
            ))
            .toggleStyle(.switch)
            .controlSize(.small)
            .labelsHidden()
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 8)
        .background(
            RoundedRectangle(cornerRadius: 8, style: .continuous)
                .fill(selected ? Color.accentColor.opacity(0.14) : Color.clear)
        )
        .overlay(
            RoundedRectangle(cornerRadius: 8, style: .continuous)
                .strokeBorder(selected ? Color.accentColor.opacity(0.7) : Color.clear, lineWidth: 1)
        )
        .contentShape(.rect)
        .onTapGesture(perform: select)
    }
}

private struct ProviderDetailPane: View {
    let coordinator: Coordinator
    let agent: AgentSpec
    let onRemoved: () -> Void

    private static let loginHints: [String: String] = [
        "claude": "Run `claude auth login` in Terminal, then refresh.",
        "codex": "Run `codex login` in Terminal, then refresh.",
        "grok": "Run `grok` in Terminal to sign in, then refresh.",
    ]

    private var status: ProviderStatus { ProviderStatus.resolve(for: agent, coordinator: coordinator) }
    private var modelOption: SessionOption? {
        coordinator.agentOptions[agent.id]?.first { $0.category == "model" }
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 18) {
                HStack(spacing: 10) {
                    ProviderIcon(id: agent.id, size: 22)
                    Text(agent.name)
                        .font(.title3.weight(.semibold))
                    Spacer()
                    Button {
                        coordinator.refreshProvider(agent.id)
                    } label: {
                        Image(systemName: "arrow.clockwise")
                            .font(.system(size: 12, weight: .medium))
                    }
                    .buttonStyle(.borderless)
                    .foregroundStyle(.secondary)
                    .disabled(status.isLoading || !agent.enabled)
                    .help("Refresh provider status and models")
                    .accessibilityLabel("Refresh \(agent.name)")
                }

                Divider()

                VStack(alignment: .leading, spacing: 6) {
                    Text("Status")
                        .font(.subheadline.weight(.semibold))
                    HStack(spacing: 8) {
                        if status.isLoading {
                            ProgressView().controlSize(.small)
                        } else if status.isReady {
                            Circle().fill(.green).frame(width: 7, height: 7)
                        } else if status.isError {
                            Image(systemName: "exclamationmark.triangle.fill")
                                .font(.caption)
                                .foregroundStyle(.red)
                        } else {
                            Circle().fill(.secondary.opacity(0.4)).frame(width: 7, height: 7)
                        }
                        Text(status.detail)
                            .font(.callout)
                            .foregroundStyle(status.isError ? .red : .secondary)
                            .textSelection(.enabled)
                    }
                    if status.isError, let hint = Self.loginHints[agent.id] {
                        Text(hint)
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }

                let options = coordinator.agentOptions[agent.id] ?? []
                let hasDefaultOptions = options.contains { ["model", "thought_level", "speed"].contains($0.category) }
                if agent.enabled, hasDefaultOptions {
                    Divider()

                    VStack(alignment: .leading, spacing: 10) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text("Default Model")
                                .font(.subheadline.weight(.semibold))
                            Text("Used whenever \(agent.name) handles an Assistant request.")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                        ProviderOptionPickers(coordinator: coordinator, agent: agent)
                    }
                }

                Divider()

                let selectableChoices = modelOption.map { agent.selectableModelChoices(in: $0) } ?? []
                VStack(alignment: .leading, spacing: 10) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Models")
                            .font(.subheadline.weight(.semibold))
                        if !selectableChoices.isEmpty {
                            Text("Choose which models appear in Assistant and Computer Use selectors.")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                    }
                    if !selectableChoices.isEmpty {
                        VStack(spacing: 0) {
                            ForEach(Array(selectableChoices.enumerated()), id: \.element.value) { index, choice in
                                let enabled = Binding(
                                    get: { agent.isModelEnabled(choice.value) },
                                    set: { isOn in
                                        coordinator.updateAgent(agent.id) { spec in
                                            if isOn {
                                                spec.disabledModels.removeAll { $0 == choice.value }
                                            } else if !spec.disabledModels.contains(choice.value) {
                                                spec.disabledModels.append(choice.value)
                                            }
                                        }
                                    }
                                )
                                HStack {
                                    Text(choice.name)
                                        .font(.callout)
                                        .foregroundStyle(agent.isModelEnabled(choice.value) ? .primary : .secondary)
                                    Spacer()
                                    Toggle(choice.name, isOn: enabled)
                                        .labelsHidden()
                                        .toggleStyle(.switch)
                                        .controlSize(.small)
                                }
                                .padding(.horizontal, 12)
                                .padding(.vertical, 8)
                                if index < selectableChoices.count - 1 {
                                    Divider().padding(.leading, 12)
                                }
                            }
                        }
                        .background(.quaternary.opacity(0.35), in: .rect(cornerRadius: 10))
                        .overlay {
                            RoundedRectangle(cornerRadius: 10)
                                .strokeBorder(.primary.opacity(0.07), lineWidth: 0.5)
                        }
                    } else if status.isLoading {
                        Text("Loading available models…")
                            .font(.callout)
                            .foregroundStyle(.secondary)
                    } else if !agent.enabled {
                        Text("Turn on \(agent.name) to load its available models.")
                            .font(.callout)
                            .foregroundStyle(.secondary)
                    } else {
                        Text("No selectable models reported by this provider.")
                            .font(.callout)
                            .foregroundStyle(.secondary)
                    }
                }

                if coordinator.config.meetingsEnabled {
                    Divider()
                    Text("Your assistant uses one provider. All enabled providers receive meeting context during a call.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }

                Divider()

                HStack {
                    Spacer()
                    Button("Remove Provider", role: .destructive) {
                        onRemoved()
                        coordinator.update { config in
                            config.agents.removeAll { $0.id == agent.id }
                            if config.assistant == agent.id { config.assistant = nil }
                            if config.preferredAssistant == agent.id { config.preferredAssistant = nil }
                        }
                    }
                }
            }
            .padding(20)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
    }
}

private struct ProviderStatus {
    let shortLabel: String
    let detail: String
    let isReady: Bool
    let isLoading: Bool
    let isError: Bool

    static func resolve(for agent: AgentSpec, coordinator: Coordinator) -> Self {
        guard agent.enabled else {
            return Self(shortLabel: "Off", detail: "Disabled", isReady: false, isLoading: false, isError: false)
        }
        let runtimeState: AgentState =
            if coordinator.meeting == nil, coordinator.assistantAgent?.id == agent.id { coordinator.assistantState }
            else { coordinator.agentStates[agent.id] ?? .off }
        let loading = coordinator.loadingOptions.contains(agent.id) || runtimeState == .starting
        if loading {
            return Self(shortLabel: "Checking…", detail: "Connecting to \(agent.name)…", isReady: false, isLoading: true, isError: false)
        }
        if case .failed(let message) = runtimeState {
            return Self(shortLabel: "Not connected", detail: message, isReady: false, isLoading: false, isError: true)
        }
        if let message = coordinator.optionErrors[agent.id] {
            return Self(shortLabel: "Not connected", detail: message, isReady: false, isLoading: false, isError: true)
        }
        let modelOption = coordinator.agentOptions[agent.id]?.first(where: { $0.category == "model" })
        let modelChoices = modelOption.map { agent.selectableModelChoices(in: $0) } ?? []
        if runtimeState == .ready || !modelChoices.isEmpty {
            let total = modelChoices.count
            let active = modelChoices.filter { agent.isModelEnabled($0.value) }.count
            let short = total > 0 ? "Ready · \(active) \(active == 1 ? "model" : "models")" : "Ready"
            let detail: String =
                if total == 0 { "Connected and ready" }
                else if active == total { "Connected · \(total) \(total == 1 ? "model" : "models") available" }
                else { "Connected · \(active) of \(total) models enabled" }
            return Self(shortLabel: short, detail: detail, isReady: true, isLoading: false, isError: false)
        }
        return Self(shortLabel: "Enabled", detail: "Enabled · connects automatically when needed", isReady: true, isLoading: false, isError: false)
    }
}

enum SpeedChoiceLabel {
    static func text(for choice: SessionOption.Choice) -> String {
        switch choice.value.lowercased() {
        case "off", "false", "standard": "Standard"
        case "on", "true", "fast": "Fast"
        default: choice.name
        }
    }
}

// MARK: - Presets

private struct PresetsPage: View {
    let coordinator: Coordinator
    @State private var showPreset = false

    var body: some View {
        Form {
            Section {
                row(nil)
                ForEach(InstructionPreset.all) { row($0) }
            }
            Section("Instructions") {
                if let preset = InstructionPreset.named(coordinator.config.preset) {
                    DisclosureGroup(isExpanded: $showPreset) {
                        PresetText(markdown: preset.instructions).padding(.top, 6)
                    } label: {
                        RowLabel("\(preset.name) Instructions")
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .contentShape(.rect)
                            .onTapGesture { withAnimation { showPreset.toggle() } }
                    }
                }
                VStack(alignment: .leading, spacing: 8) {
                    RowLabel("Your Instructions")
                    TextEditor(text: coordinator.binding(\.instructions))
                        .font(.body)
                        .frame(minHeight: 72)
                        .scrollContentBackground(.hidden)
                        .padding(8)
                        .background(.quaternary.opacity(0.5), in: .rect(cornerRadius: 8))
                }
            }
        }
        .onChange(of: coordinator.config.preset) { showPreset = false }
    }

    private func row(_ preset: InstructionPreset?) -> some View {
        let selected = coordinator.config.preset == preset?.id
        return Button {
            coordinator.update { $0.preset = preset?.id }
        } label: {
            HStack(spacing: SettingsRow.spacing) {
                PresetIcon(preset: preset, size: SettingsRow.iconWidth)
                VStack(alignment: .leading, spacing: 2) {
                    Text(preset?.name ?? "No Preset").fontWeight(.semibold)
                    Text(preset?.summary ?? "Only your own instructions").font(.caption).foregroundStyle(.secondary)
                }
                Spacer()
                if selected {
                    Image(systemName: "checkmark").fontWeight(.semibold).foregroundStyle(.tint)
                }
            }
            .frame(minHeight: SettingsRow.height)
            .contentShape(.rect)
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(selected ? .isSelected : [])
    }
}

struct PresetIcon: View {
    let preset: InstructionPreset?
    let size: CGFloat

    var body: some View {
        SettingsTile(symbol: preset?.symbol ?? "nosign", color: color, size: size)
            .accessibilityHidden(true)
    }

    private var color: Color {
        guard let preset, let index = InstructionPreset.all.firstIndex(of: preset) else { return Color(white: 0.56) }
        return KnowledgePage.palette[index % KnowledgePage.palette.count]
    }
}

// MARK: - Knowledge Base

private struct KnowledgePage: View {
    let coordinator: Coordinator
    @State private var dropping = false
    @State private var showingEarlierWork = false
    @State private var habitIssue: String?

    static let budget = 120_000
    static let palette: [Color] = [
        Color(red: 0.75, green: 0.35, blue: 0.95), Color(red: 1, green: 0.27, blue: 0.23), Color(red: 0.04, green: 0.52, blue: 1),
        Color(red: 0.39, green: 0.82, blue: 1), .orange, Color(red: 0.19, green: 0.69, blue: 0.78), .yellow, .pink,
    ]
    static let factsColor = Color(red: 0.19, green: 0.82, blue: 0.35)
    static let instructionsColor = Color(red: 0.37, green: 0.36, blue: 0.9)

    var body: some View {
        Form {
            Section {
                meter
            } footer: {
                Text(coordinator.config.meetingsEnabled
                    ? "Changes to enabled sources and quick facts go to your assistant provider right away and to meeting providers when a recording starts."
                    : "Changes to enabled sources and quick facts go to your assistant provider right away.")
            }
            Section {
                ForEach(Array(sources.enumerated()), id: \.element.id) { index, source in
                    SourceRow(
                        coordinator: coordinator, source: source, color: color(index),
                        documents: coordinator.knowledgeDocuments[source.id])
                }
                dropZone
            } header: {
                HStack {
                    Text("Sources")
                    Spacer()
                    Button("Add Files", systemImage: "doc") { choose(folders: false) }
                    Button("Add Folder", systemImage: "folder") { choose(folders: true) }
                }
            }
            if !coordinator.habits.isEmpty {
                Section("Habits") {
                    ForEach(coordinator.habits.reversed()) { habit($0) }
                    if let habitIssue { Label(habitIssue, systemImage: "exclamationmark.triangle").foregroundStyle(.orange) }
                }
            }
            Section("Earlier work") {
                Toggle(isOn: coordinator.binding(\.rememberWork)) {
                    RowLabel(
                        "Remember Between Sessions", symbol: "clock.arrow.circlepath",
                        detail: "Shares your recent requests, their results and the habits Hexpert learns with your assistant provider.")
                }
                Button("Show Earlier Work") { showingEarlierWork = true }
            }
            Section("Quick facts") {
                TextEditor(text: coordinator.binding(\.facts))
                    .font(.body)
                    .frame(minHeight: 90)
                    .scrollContentBackground(.hidden)
            }
        }
        .sheet(isPresented: $showingEarlierWork) { EarlierWorkSheet(coordinator: coordinator) }
        .onDisappear { coordinator.refreshAfterErasing() }
    }

    private func habit(_ habit: Habit) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            VStack(alignment: .leading, spacing: 4) {
                Text(coordinator.config.display(habit.text))
                Text("“\(coordinator.config.display(habit.said))”").font(.callout).foregroundStyle(.secondary).lineLimit(2)
            }
            .textSelection(.enabled)
            .frame(maxWidth: .infinity, alignment: .leading)
            Button("Erase", systemImage: "trash") {
                do {
                    try coordinator.eraseHabit(habit.id)
                    habitIssue = nil
                } catch {
                    habitIssue = "Couldn't erase it. \(error.localizedDescription)"
                }
            }
            .labelStyle(.iconOnly)
            .buttonStyle(.borderless)
        }
    }

    private var sources: [KnowledgeSource] { coordinator.config.knowledge }

    private func color(_ index: Int) -> Color { Self.palette[index % Self.palette.count] }

    private func tokens(_ source: KnowledgeSource) -> Int {
        (coordinator.knowledgeDocuments[source.id] ?? []).reduce(0) { $0 + $1.tokens }
    }

    private var meter: some View {
        let segments = sources.enumerated().filter { $0.element.enabled }.map { (color($0.offset), tokens($0.element), $0.element) }
        let factsTokens = coordinator.config.facts.count / 4
        let instructionsTokens = coordinator.config.allInstructions.count / 4
        let used = segments.reduce(factsTokens + instructionsTokens) { $0 + $1.1 }
        return VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .firstTextBaseline) {
                Text("Estimated context size").fontWeight(.semibold)
                Spacer()
                Text("\(used.tokenCount) of \(Self.budget.tokenCount) tokens")
                    .font(.caption)
                    .monospacedDigit()
                    .foregroundStyle(used > Self.budget ? .orange : .secondary)
            }
            GeometryReader { proxy in
                HStack(spacing: 0) {
                    Self.instructionsColor.frame(width: proxy.size.width * min(1, Double(instructionsTokens) / Double(Self.budget)))
                    ForEach(segments, id: \.2.id) { segment in
                        segment.0.frame(width: proxy.size.width * min(1, Double(segment.1) / Double(Self.budget)))
                    }
                    Self.factsColor.frame(width: proxy.size.width * min(1, Double(factsTokens) / Double(Self.budget)))
                }
            }
            .frame(height: 8)
            .background(.quaternary)
            .clipShape(.capsule)
            FlowLayout(spacing: 14) {
                if instructionsTokens > 0 { legend(Self.instructionsColor, "Meeting instructions") }
                ForEach(segments, id: \.2.id) { segment in legend(segment.0, name(segment.2)) }
                legend(Self.factsColor, "Quick facts")
            }
        }
        .padding(.vertical, 4)
    }

    private func legend(_ color: Color, _ title: String) -> some View {
        HStack(spacing: 5) {
            RoundedRectangle(cornerRadius: 2).fill(color).frame(width: 8, height: 8)
            Text(title).lineLimit(1)
        }
        .font(.caption)
        .foregroundStyle(.secondary)
    }

    private var dropZone: some View {
        Label("Drop files or folders", systemImage: "plus")
            .foregroundStyle(dropping ? .primary : .secondary)
            .frame(maxWidth: .infinity, minHeight: 52)
            .background(dropping ? Color.accentColor.opacity(0.08) : .clear, in: .rect(cornerRadius: 10))
            .overlay {
                RoundedRectangle(cornerRadius: 10)
                    .strokeBorder(dropping ? Color.accentColor : .secondary.opacity(0.4), style: StrokeStyle(lineWidth: 1.5, dash: [5, 4]))
            }
            .dropDestination(for: URL.self) { urls, _ in
                add(urls)
                return true
            } isTargeted: { dropping = $0 }
    }

    private func choose(folders: Bool) {
        let panel = NSOpenPanel()
        panel.canChooseFiles = !folders
        panel.canChooseDirectories = folders
        panel.allowsMultipleSelection = true
        panel.prompt = folders ? "Add Folder" : "Add Files"
        guard panel.runModal() == .OK else { return }
        add(panel.urls)
    }

    private func add(_ urls: [URL]) {
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        coordinator.update { config in
            for url in urls where url.isFileURL {
                let path = url.path.hasPrefix(home) ? "~" + url.path.dropFirst(home.count) : url.path
                guard !config.knowledge.contains(where: { $0.path == path }) else { continue }
                config.knowledge.append(KnowledgeSource(path: path))
            }
        }
    }
}

/// A preset's Markdown, with its "## " lines shown as headings.
private struct PresetText: View {
    let markdown: String

    var body: some View {
        Text(styled)
            .font(.callout)
            .lineSpacing(3)
            .foregroundStyle(.secondary)
            .textSelection(.enabled)
            .frame(maxWidth: .infinity, alignment: .leading)
    }

    private var styled: AttributedString {
        var text = AttributedString()
        for line in markdown.split(separator: "\n") {
            let isHeading = line.hasPrefix("## ")
            if !text.characters.isEmpty { text += AttributedString(isHeading ? "\n\n" : "\n") }
            var part = AttributedString(String(isHeading ? line.dropFirst(3) : line))
            if isHeading { part.font = .callout.weight(.semibold) }
            text += part
        }
        return text
    }
}

private func name(_ source: KnowledgeSource) -> String { (source.path as NSString).lastPathComponent }

private struct SourceRow: View {
    let coordinator: Coordinator
    let source: KnowledgeSource
    let color: Color
    let documents: [KnowledgeDocument]?

    var body: some View {
        Toggle(isOn: Binding(get: { source.enabled }, set: { on in update { $0.enabled = on } })) {
            HStack(spacing: SettingsRow.spacing) {
                SettingsTile(symbol: isFolder ? "folder.fill" : "doc.text.fill", color: color, size: SettingsRow.iconWidth)
                VStack(alignment: .leading, spacing: 2) {
                    Text(name(source)).lineLimit(1)
                    Text(detail).font(.caption).foregroundStyle(.secondary).lineLimit(1)
                }
            }
            .frame(minHeight: SettingsRow.height)
        }
        .contextMenu {
            Button("Show in Finder") { NSWorkspace.shared.activateFileViewerSelecting([url]) }
            Button("Remove Source", role: .destructive) { remove() }
        }
    }

    private var url: URL { URL(fileURLWithPath: (source.path as NSString).expandingTildeInPath) }

    private var isFolder: Bool { (try? url.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true }

    private var detail: String {
        guard let documents else { return "Reading…" }
        guard !documents.isEmpty else { return isFolder ? "No readable files" : "Can't read this file" }
        let tokens = documents.reduce(0) { $0 + $1.tokens }.tokenCount + " tokens"
        return isFolder ? "\(source.path) · \(documents.count) files · \(tokens)" : tokens
    }

    private func update(_ change: (inout KnowledgeSource) -> Void) {
        coordinator.update { config in
            guard let index = config.knowledge.firstIndex(where: { $0.id == source.id }) else { return }
            change(&config.knowledge[index])
        }
    }

    private func remove() {
        coordinator.update { $0.knowledge.removeAll { $0.id == source.id } }
    }
}

extension Int {
    fileprivate var tokenCount: String {
        self >= 1000 ? (Double(self) / 1000).formatted(.number.precision(.fractionLength(0...1))) + "k" : "\(self)"
    }
}

/// Lays children out in rows, wrapping to the next row when one is full.
private struct FlowLayout: Layout {
    var spacing: CGFloat = 8

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        rows(width: proposal.width ?? .infinity, subviews: subviews).size
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        for (index, point) in rows(width: bounds.width, subviews: subviews).origins.enumerated() {
            subviews[index].place(at: CGPoint(x: bounds.minX + point.x, y: bounds.minY + point.y), proposal: .unspecified)
        }
    }

    private func rows(width: CGFloat, subviews: Subviews) -> (origins: [CGPoint], size: CGSize) {
        var origins: [CGPoint] = []
        var x: CGFloat = 0, y: CGFloat = 0, rowHeight: CGFloat = 0, widest: CGFloat = 0
        for subview in subviews {
            let size = subview.sizeThatFits(.unspecified)
            if x > 0, x + size.width > width {
                x = 0
                y += rowHeight + 6
                rowHeight = 0
            }
            origins.append(CGPoint(x: x, y: y))
            x += size.width + spacing
            rowHeight = max(rowHeight, size.height)
            widest = max(widest, x - spacing)
        }
        return (origins, CGSize(width: widest, height: y + rowHeight))
    }
}
