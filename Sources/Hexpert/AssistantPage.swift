import HexpertCore
import SwiftUI

struct AssistantPage: View {
    let coordinator: Coordinator
    @State private var expanded: Set<String> = []
    @State private var adding = false

    private var enabledAgents: [AgentSpec] { coordinator.config.agents.filter(\.enabled) }

    private var provider: Binding<String?> {
        Binding(
            get: {
                let config = coordinator.config
                return config.assistant == config.assistantAgent?.id ? config.assistant : nil
            },
            set: { id in coordinator.update { $0.assistant = id } })
    }

    private var preferredProvider: Binding<String> {
        Binding(
            get: { coordinator.config.preferredAssistantAgent?.id ?? enabledAgents.first?.id ?? "" },
            set: { id in coordinator.update { $0.preferredAssistant = id } })
    }

    var body: some View {
        let picksAutomatically = provider.wrappedValue == nil && enabledAgents.count > 1
        Form {
            SetupSection(page: .assistant, coordinator: coordinator)
            if !enabledAgents.isEmpty {
                Section {
                    Picker(selection: provider) {
                        Text("Automatic").tag(String?.none)
                        ForEach(enabledAgents) { Text($0.name).tag(String?.some($0.id)) }
                    } label: {
                        RowLabel("Answer With", symbol: "sparkles")
                    }
                    if picksAutomatically {
                        Picker(selection: preferredProvider) {
                            ForEach(enabledAgents) { Text($0.name).tag($0.id) }
                        } label: {
                            RowLabel("Try First", symbol: "star")
                        }
                    }
                } footer: {
                    if picksAutomatically, let first = coordinator.config.preferredAssistantAgent?.name {
                        Text("If \(first) fails or reaches its usage limit, another provider answers and receives your request, profile, memory and earlier work.")
                    }
                }
            }
            Section {
                ForEach(coordinator.config.agents) { agent in
                    ProviderRow(coordinator: coordinator, agent: agent, expanded: Binding(
                        get: { expanded.contains(agent.id) },
                        set: { if $0 { expanded.insert(agent.id) } else { expanded.remove(agent.id) } }))
                }
                Button { adding = true } label: { RowLabel("Add Provider…", symbol: "plus") }
                    .buttonStyle(.borderless)
            } header: {
                Text("Providers")
            } footer: {
                if coordinator.config.meetingsEnabled, enabledAgents.count > 1 {
                    Text("During a meeting, every provider that’s on receives the transcript.")
                }
            }
            Section("On This Mac") {
                Toggle(isOn: coordinator.binding(\.localRouting)) {
                    RowLabel("Handle Simple Commands on This Mac", symbol: "bolt", detail: "Opens and switches apps instantly, without a provider.")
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
                        RowLabel("Local Model", symbol: "cpu", detail: coordinator.decisionModelDetail)
                    }
                }
            }
        }
        .sheet(isPresented: $adding) {
            AddProviderSheet(coordinator: coordinator) { expanded.insert($0.id) }
        }
        .onAppear {
            coordinator.ensureOptionsLoaded()
            coordinator.chatGPT.refresh()
        }
    }
}

/// A provider with its switch, opening to its model, sign-in problems and removal.
private struct ProviderRow: View {
    let coordinator: Coordinator
    let agent: AgentSpec
    @Binding var expanded: Bool
    @State private var showsModels = false

    private static let loginHints: [String: String] = [
        "claude": "Run `claude auth login` in Terminal, then check again.",
        "codex": "Run `codex login` in Terminal, then check again.",
        "grok": "Run `grok` in Terminal to sign in, then check again.",
    ]

    private var modelOption: SessionOption? {
        coordinator.agentOptions[agent.id]?.first { $0.category == "model" }
    }

    @ViewBuilder var body: some View {
        let status = ProviderStatus.resolve(for: agent, coordinator: coordinator)
        let models = modelOption.map { agent.selectableModelChoices(in: $0) } ?? []
        HStack(spacing: 10) {
            DisclosureRow(expanded: $expanded) {
                ProviderIcon(id: agent.id, size: SettingsRow.iconWidth)
                VStack(alignment: .leading, spacing: 1) {
                    Text(agent.name).lineLimit(1)
                    Text(status.shortLabel)
                        .font(.caption)
                        .foregroundStyle(status.isError ? AnyShapeStyle(.orange) : AnyShapeStyle(.secondary))
                        .lineLimit(1)
                }
            }
            if agent.isChatGPT, !coordinator.chatGPT.isSignedIn {
                ChatGPTSignIn(coordinator: coordinator)
            } else {
                if status.isLoading { ProgressView().controlSize(.small) }
                Toggle("Enable \(agent.name)", isOn: Binding(
                    get: { agent.enabled },
                    set: { on in coordinator.updateAgent(agent.id) { $0.enabled = on } }
                ))
                .labelsHidden()
            }
        }
        .onChange(of: status.isError) { if status.isError, agent.isChatGPT { coordinator.chatGPT.refresh() } }
        if expanded {
            if agent.enabled {
                if status.isError {
                    VStack(alignment: .leading, spacing: 4) {
                        Text(status.detail).textSelection(.enabled)
                        if let hint = Self.loginHints[agent.id] { Text(.init(hint)).foregroundStyle(.secondary) }
                    }
                    .font(.callout)
                }
                if coordinator.agentOptions[agent.id]?.contains(where: { ["model", "thought_level", "speed"].contains($0.category) }) == true {
                    ProviderOptionPickers(coordinator: coordinator, agent: agent)
                }
                if models.count > 1 {
                    DisclosureRow(expanded: $showsModels) { RowLabel("Models in Menus") }
                    if showsModels {
                        ForEach(models, id: \.value) { choice in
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
                            Toggle(choice.name, isOn: enabled)
                        }
                    }
                }
            }
            if case .signedIn(let email) = coordinator.chatGPT.state, agent.isChatGPT {
                LabeledContent {
                    Link("Manage Usage", destination: ChatGPTConnection.usage)
                    Button("Sign Out", action: coordinator.signOutOfChatGPT)
                } label: {
                    RowLabel("Using ChatGPT Plan", detail: email)
                }
            }
            HStack {
                if agent.enabled, !agent.isChatGPT || coordinator.chatGPT.isSignedIn {
                    Button("Check Again") { coordinator.refreshProvider(agent.id) }.disabled(status.isLoading)
                }
                Spacer()
                Button("Remove Provider", role: .destructive) { coordinator.removeProvider(agent) }
            }
        }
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

private struct ProviderStatus {
    let shortLabel: String
    let detail: String
    let isReady: Bool
    let isLoading: Bool
    let isError: Bool

    static func resolve(for agent: AgentSpec, coordinator: Coordinator) -> Self {
        if agent.isChatGPT, let step = coordinator.chatGPT.step {
            return Self(shortLabel: step, detail: step, isReady: false, isLoading: false, isError: coordinator.chatGPT.issue != nil)
        }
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
            let short = modelOption.flatMap { option in option.choices.first { $0.value == agent.defaultModelValue(in: option) }?.name } ?? "Ready"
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
