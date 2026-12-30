import HexpertCore
import SwiftUI

/// Connected providers in the order they answer, then the ones that can be connected.
struct ProvidersPage: View {
    let coordinator: Coordinator
    @State private var opened: String?
    @State private var adding = false

    private var connected: [AgentSpec] { coordinator.config.orderedEnabledAgents }

    private var ready: [AgentSpec] {
        let saved = coordinator.config.agents
        let found = saved.filter { !$0.enabled }
            + coordinator.installedProviders.filter { preset in !saved.contains { $0.id == preset.id } }
        return found.filter(\.isChatGPT) + found.filter { !$0.isChatGPT }
    }

    var body: some View {
        Form {
            if let agent = connected.first(where: { $0.id == opened }) {
                ProviderDetails(coordinator: coordinator, agent: agent, isFirst: agent.id == connected.first?.id) { opened = nil }
            } else {
                list
            }
        }
        .sheet(isPresented: $adding) {
            AddProviderSheet(coordinator: coordinator) { spec in
                if spec.isChatGPT { coordinator.continueWithChatGPT() } else { coordinator.update { $0.connect(spec) } }
            }
        }
        .task { await coordinator.findInstalledProviders() }
        .onAppear {
            coordinator.ensureOptionsLoaded()
            coordinator.chatGPT.refresh()
        }
    }

    @ViewBuilder private var list: some View {
        SetupSection(page: .providers, coordinator: coordinator)
        if !connected.isEmpty {
            Section {
                ProviderOrder(coordinator: coordinator, agents: connected) { opened = $0 }
            } footer: {
                VStack(alignment: .leading, spacing: 6) { notes }
            }
        }
        if !ready.isEmpty {
            Section("Ready to Connect") {
                ForEach(ready) { agent in
                    HStack(spacing: 10) {
                        ProviderEntry(coordinator: coordinator, agent: agent, summaryLines: 4)
                        if ProviderStatus(agent, coordinator: coordinator).signsInHere {
                            ChatGPTSignIn(coordinator: coordinator)
                        } else {
                            if !coordinator.installedProviders.contains(where: { $0.id == agent.id }) {
                                Button("Remove") { coordinator.update { config in config.agents.removeAll { $0.id == agent.id } } }
                                    .buttonStyle(.borderless)
                                    .accessibilityLabel("Remove \(agent.name)")
                            }
                            Button("Connect") { coordinator.update { $0.connect(agent) } }
                                .accessibilityLabel("Connect \(agent.name)")
                        }
                    }
                }
            }
        }
        Section {
            Button { adding = true } label: { RowLabel("Add Provider…", symbol: "plus") }
                .buttonStyle(.borderless)
        }
    }

    @ViewBuilder private var notes: some View {
        if connected.count > 1 {
            if let pinned = connected.first(where: { $0.id == coordinator.config.assistant }) {
                HStack {
                    Text("Only \(pinned.name) answers.")
                    Spacer()
                    Button("Let the Others Take Over") { coordinator.update { $0.assistant = nil } }
                }
            } else {
                Text("If one fails or reaches its limit, the next one answers and receives your request, profile, memory and earlier work.")
            }
            if coordinator.config.meetingsEnabled {
                Text("During a meeting, all of them receive the transcript.")
            }
        }
    }
}

/// A provider's logo and name, with how it's doing underneath.
private struct ProviderEntry: View {
    let coordinator: Coordinator
    let agent: AgentSpec
    var tile: CGFloat = 32
    var font = Font.body.weight(.semibold)
    var summaryLines = 1

    var body: some View {
        let status = ProviderStatus(agent, coordinator: coordinator)
        HStack(spacing: 12) {
            ProviderIcon(id: agent.id, size: tile)
                .overlay { RoundedRectangle(cornerRadius: tile * 0.27, style: .continuous).strokeBorder(.white.opacity(0.14)) }
            VStack(alignment: .leading, spacing: 1) {
                Text(agent.name).font(font).lineLimit(1)
                if let summary = status.summary {
                    Text(summary)
                        .font(.callout)
                        .foregroundStyle(status.problem == nil ? AnyShapeStyle(.secondary) : AnyShapeStyle(.orange))
                        .lineLimit(summaryLines)
                }
            }
            Spacer(minLength: 0)
        }
        .onChange(of: status.problem) {
            if agent.isChatGPT, agent.enabled, status.problem != nil { coordinator.chatGPT.refresh() }
        }
    }
}

private struct AnswersFirst: View {
    var body: some View {
        Text("Answers first")
            .font(.caption.weight(.semibold))
            .foregroundStyle(.tint)
            .padding(.horizontal, 8)
            .padding(.vertical, 3)
            .background(.tint.opacity(0.14), in: .capsule)
            .fixedSize()
    }
}

/// The order, changed by dragging a handle.
private struct ProviderOrder: View {
    let coordinator: Coordinator
    let agents: [AgentSpec]
    let open: (String) -> Void
    @State private var dragged: Int?
    @State private var offset: CGFloat = 0
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    private static let height: CGFloat = 54

    private var target: Int? { dragged.map { $0 + Int((offset / Self.height).rounded()) } }

    /// Where a row sits while another one is dragged past it.
    private func place(_ index: Int) -> Int {
        guard let dragged, let target else { return index }
        if index == dragged { return target }
        if index > dragged, index <= target { return index - 1 }
        if index < dragged, index >= target { return index + 1 }
        return index
    }

    private func move(_ index: Int, to target: Int) {
        guard target != index, agents.indices.contains(target) else { return }
        var ids = agents.map(\.id)
        ids.insert(ids.remove(at: index), at: target)
        coordinator.update { $0.setAnswerOrder(ids) }
    }

    var body: some View {
        VStack(spacing: 0) {
            ForEach(Array(agents.enumerated()), id: \.element.id) { index, agent in
                row(agent, at: index)
                    .frame(height: Self.height)
                    .background {
                        if dragged == index {
                            RoundedRectangle(cornerRadius: 9, style: .continuous)
                                .fill(.background)
                                .shadow(color: .black.opacity(0.22), radius: 8, y: 3)
                                .overlay {
                                    RoundedRectangle(cornerRadius: 9, style: .continuous).fill(.quaternary.opacity(0.6)).strokeBorder(.separator)
                                }
                                .padding(.horizontal, -8)
                        }
                    }
                    .overlay(alignment: .top) {
                        if index > 0, dragged == nil { Divider().padding(.leading, agents.count > 1 ? 72 : 44) }
                    }
                    .offset(y: dragged == index ? offset : CGFloat(place(index) - index) * Self.height)
                    .zIndex(dragged == index ? 1 : 0)
                    .animation(dragged == nil || dragged == index || reduceMotion ? nil : .easeOut(duration: 0.18), value: target)
            }
        }
        .coordinateSpace(.named("order"))
        .padding(.vertical, -4)
    }

    private func row(_ agent: AgentSpec, at index: Int) -> some View {
        HStack(spacing: 4) {
            if agents.count > 1 { handle(agent, at: index).padding(.leading, -10) }
            Button { open(agent.id) } label: {
                HStack(spacing: 10) {
                    ProviderEntry(coordinator: coordinator, agent: agent)
                    if place(index) == 0, agents.count > 1 { AnswersFirst() }
                    Image(systemName: "chevron.right").font(.caption.weight(.semibold)).foregroundStyle(.tertiary)
                }
                .frame(maxHeight: .infinity)
                .contentShape(.rect)
            }
            .buttonStyle(.plain)
        }
        .contextMenu {
            if index > 0 { Button("Answer First") { move(index, to: 0) } }
            Button("Disconnect") { coordinator.disconnectProvider(agent) }
        }
    }

    private func handle(_ agent: AgentSpec, at index: Int) -> some View {
        Image(systemName: "line.3.horizontal")
            .foregroundStyle(.tertiary)
            .frame(width: 34)
            .frame(maxHeight: .infinity)
            .contentShape(.rect)
            .pointerStyle(dragged == index ? .grabActive : .grabIdle)
            .gesture(
                DragGesture(minimumDistance: 0, coordinateSpace: .named("order"))
                    .onChanged { drag in
                        dragged = index
                        offset = min(max(drag.translation.height, -CGFloat(index) * Self.height), CGFloat(agents.count - 1 - index) * Self.height)
                    }
                    .onEnded { _ in
                        let target = target
                        dragged = nil
                        offset = 0
                        if let target { move(index, to: target) }
                    })
            .accessibilityLabel("Move \(agent.name)")
            .accessibilityValue("\(index + 1) of \(agents.count)")
            .accessibilityAdjustableAction { move(index, to: $0 == .increment ? index - 1 : index + 1) }
    }
}

private struct ProviderDetails: View {
    let coordinator: Coordinator
    let agent: AgentSpec
    let isFirst: Bool
    let close: () -> Void
    @State private var showsModels = false

    private static let signInCommands = ["claude": "claude auth login", "codex": "codex login", "grok": "grok"]

    private var modelOption: SessionOption? { option("model", in: coordinator.agentOptions[agent.id] ?? []) }

    private func option(_ category: String, in options: [SessionOption]) -> SessionOption? {
        options.first { $0.category == category }
    }

    var body: some View {
        let status = ProviderStatus(agent, coordinator: coordinator)
        Section {
            HStack(spacing: 10) {
                ProviderEntry(coordinator: coordinator, agent: agent, tile: 42, font: .title3.weight(.semibold), summaryLines: 4)
                if status.isLoading { ProgressView().controlSize(.small) }
                if !isFirst {
                    Button("Answer First") {
                        coordinator.update { config in
                            config.setAnswerOrder([agent.id] + config.orderedEnabledAgents.map(\.id).filter { $0 != agent.id })
                        }
                    }
                } else if coordinator.config.orderedEnabledAgents.count > 1 {
                    AnswersFirst()
                }
            }
            .padding(.vertical, 4)
        } header: {
            Button(action: close) { Label("Providers", systemImage: "chevron.left") }
                .buttonStyle(.borderless)
                .keyboardShortcut("[", modifiers: .command)
        }
        if let problem = status.problem, !status.signsInHere {
            Section {
                LabeledContent {
                    Button("Check Again") { coordinator.refreshProvider(agent.id) }.disabled(status.isLoading)
                } label: {
                    if status.needsSignIn, let command = Self.signInCommands[agent.id] {
                        RowLabel("Run \(command) in Terminal to sign in", detail: problem)
                    } else {
                        RowLabel(problem)
                    }
                }
                .textSelection(.enabled)
            }
        }
        options
        if case .signedIn(let email) = coordinator.chatGPT.state, agent.isChatGPT {
            Section {
                LabeledContent {
                    Link("Manage Usage", destination: ChatGPTConnection.usage)
                } label: {
                    RowLabel("Using ChatGPT Plan", detail: email)
                }
            }
        }
        Section {
            HStack {
                if status.signsInHere { ChatGPTSignIn(coordinator: coordinator) }
                Button(agent.isChatGPT && coordinator.chatGPT.isSignedIn ? "Sign Out" : "Disconnect") {
                    coordinator.disconnectProvider(agent)
                    close()
                }
            }
        }
    }

    @ViewBuilder private var options: some View {
        let model = modelOption.map { agent.defaultModelValue(in: $0) }
        let current = coordinator.options(for: agent.id, model: model)
        let models = modelOption.map { agent.selectableModelChoices(in: $0) } ?? []
        if modelOption != nil || !current.isEmpty {
            Section {
                if let modelOption, let model {
                    picker("Model", modelOption, value: model, choices: agent.visibleModelChoices(in: modelOption, preserving: model), title: agent.modelTitle)
                }
                if let effort = option("thought_level", in: current) {
                    picker("Effort", effort, value: selected(in: effort), choices: effort.choices) { $0.name }
                }
                if let speed = option("speed", in: current) {
                    picker("Speed", speed, value: selected(in: speed), choices: speed.choices, title: SpeedChoiceLabel.text)
                }
                if models.count > 1 {
                    DisclosureRow(expanded: $showsModels) {
                        RowLabel("Models in Menus", detail: "\(models.count { agent.isModelEnabled($0.value) }) of \(models.count)")
                    }
                    if showsModels {
                        ForEach(models, id: \.value) { choice in
                            Toggle(choice.name, isOn: Binding(
                                get: { agent.isModelEnabled(choice.value) },
                                set: { on in
                                    coordinator.updateAgent(agent.id) { spec in
                                        spec.disabledModels.removeAll { $0 == choice.value }
                                        if !on { spec.disabledModels.append(choice.value) }
                                    }
                                }))
                        }
                    }
                }
            }
        }
    }

    private func selected(in option: SessionOption) -> String {
        let saved = agent.options[option.id]
        return option.choices.contains { $0.value == saved } ? saved ?? option.currentValue : option.currentValue
    }

    private func picker(
        _ name: String, _ option: SessionOption, value: String, choices: [SessionOption.Choice], title: @escaping (SessionOption.Choice) -> String
    ) -> some View {
        Picker(selection: Binding(
            get: { value },
            set: { new in coordinator.updateAgent(agent.id) { $0.options[option.id] = new } }
        )) {
            ForEach(choices, id: \.value) { Text(title($0)).tag($0.value) }
        } label: {
            RowLabel(name)
        }
    }
}

/// How a provider is doing, in the few words its row has room for.
private struct ProviderStatus {
    var summary: String?
    /// The provider's own words about what went wrong.
    var problem: String?
    var isLoading = false
    /// Whether the way forward is Hexpert's own ChatGPT button.
    var signsInHere = false

    var needsSignIn: Bool { problem.map(ProviderSignIn.isNeeded) ?? false }

    init(_ agent: AgentSpec, coordinator: Coordinator) {
        let account = coordinator.chatGPT
        let signedOut = agent.isChatGPT && !account.isSignedIn
        guard agent.enabled else {
            signsInHere = signedOut
            if signedOut { (summary, problem) = (account.step, account.issue) }
            return
        }
        let state: AgentState =
            if coordinator.meeting == nil, coordinator.assistantAgent?.id == agent.id { coordinator.assistantState }
            else { coordinator.agentStates[agent.id] ?? .off }
        if coordinator.loadingOptions.contains(agent.id) || state == .starting {
            summary = "Connecting…"
            isLoading = true
            return
        }
        if signedOut {
            signsInHere = true
            summary = account.step ?? "Sign in again"
            if account.state == .signedOut { problem = summary }
            return
        }
        if case .failed(let message) = state { problem = message } else { problem = coordinator.optionErrors[agent.id] }
        if problem != nil {
            summary = needsSignIn ? "Sign in again" : "Couldn’t connect"
            return
        }
        let model = coordinator.agentOptions[agent.id]?.first { $0.category == "model" }
        let value = model.map { agent.defaultModelValue(in: $0) }
        let effort = coordinator.options(for: agent.id, model: value).first { $0.category == "thought_level" }
        let names = [
            model?.choices.first { $0.value == value }?.name,
            effort.flatMap { effort in
                (effort.choices.first { $0.value == agent.options[effort.id] } ?? effort.choices.first { $0.value == effort.currentValue })?.name
            },
        ].compactMap(\.self)
        summary = names.isEmpty ? "Connected" : names.joined(separator: " · ")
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
