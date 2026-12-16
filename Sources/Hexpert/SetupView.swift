import AppKit
import HexpertCore
import SwiftUI

struct SetupView: View {
    let coordinator: Coordinator
    let finish: () -> Void
    @State private var addingProvider = false

    private static let loginCommands = ["claude": "claude auth login", "codex": "codex login"]

    var body: some View {
        Form {
            Section {
                HStack(spacing: 14) {
                    Image(nsImage: NSApp.applicationIconImage).resizable().frame(width: 52, height: 52)
                    Text("Set Up Hexpert").font(.title2.weight(.semibold))
                }
            }
            Section {
                speechRow
                providersRow
                StepRow(status: coordinator.config.name.isEmpty ? .todo : .done, title: "Your Name") {
                    TextField("Your Name", text: coordinator.binding(\.name)).labelsHidden().textFieldStyle(.roundedBorder).frame(width: 180)
                }
            }
        }
        .formStyle(.grouped)
        .sheet(isPresented: $addingProvider) {
            AddProviderSheet(coordinator: coordinator)
        }
        .safeAreaInset(edge: .bottom) {
            Button("Start Using Hexpert", action: finish)
                .buttonStyle(.borderedProminent)
                .controlSize(.large)
                .keyboardShortcut(.defaultAction)
                .disabled(!ready)
                .frame(maxWidth: .infinity, alignment: .trailing)
                .padding([.horizontal, .bottom], 20)
        }
    }

    private var speechRow: some View {
        let status: StepStatus =
            switch coordinator.engineState {
            case .off: .todo
            case .starting, .downloading, .loading: .waiting
            case .ready: .done
            case .failed: .failed
            }
        return StepRow(status: status, title: "Download Speech Model", detail: coordinator.engineState.detail(model: coordinator.speechModelName)) {
            switch coordinator.engineState {
            case .off: Button("Download 731 MB") { coordinator.startEngine() }.buttonStyle(.borderedProminent)
            case .failed: Button("Try Again") { coordinator.startEngine() }
            default: EmptyView()
            }
        }
    }

    private var providersRow: some View {
        let agents = coordinator.config.agents.filter(\.enabled)
        let results = agents.map { coordinator.probes[$0.id] }
        let status: StepStatus =
            if results.contains(where: { $0 == .running }) { .waiting }
            else if !agents.isEmpty, results.allSatisfy({ if case .answered = $0 { true } else { false } }) { .done }
            else if results.contains(where: { if case .failed = $0 { true } else { false } }) { .failed }
            else { .todo }
        return StepRow(status: status, title: "Connect Providers") {
            if status == .todo || status == .failed {
                Button(status == .todo ? "Check" : "Check Again") { check(agents) }
                    .disabled(agents.isEmpty)
            }
        } below: {
            VStack(alignment: .leading, spacing: 6) {
                ForEach(coordinator.config.agents) { agent in
                    providerLine(agent)
                }
                Button("Add Provider…") { addingProvider = true }
                    .buttonStyle(.link)
                    .disabled(status == .waiting)
            }
        }
    }

    private func providerLine(_ agent: AgentSpec) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            HStack(spacing: 6) {
                Toggle(isOn: Binding(
                    get: { agent.enabled },
                    set: { on in coordinator.updateAgent(agent.id) { $0.enabled = on } }
                )) {
                    HStack(spacing: 6) {
                        ProviderIcon(id: agent.id, size: 16)
                        Text(agent.name)
                    }
                }
                .toggleStyle(.checkbox)
                .disabled(coordinator.probes[agent.id] == .running)
                switch agent.enabled ? coordinator.probes[agent.id] : nil {
                case .running: Text("Checking…").foregroundStyle(.secondary)
                case .answered: Text("Connected").foregroundStyle(.secondary)
                case .failed: Text("Connection Failed").foregroundStyle(.orange)
                case nil: EmptyView()
                }
            }
            if agent.enabled, case .failed(let message) = coordinator.probes[agent.id] {
                Text(message).foregroundStyle(.secondary).lineLimit(2)
                if let command = Self.loginCommands[agent.id] {
                    Text("Run `\(command)` in Terminal.")
                }
            }
        }
        .font(.callout)
    }

    private var ready: Bool {
        let anyProvider = coordinator.config.agents.contains { agent in
            agent.enabled && { if case .answered = coordinator.probes[agent.id] { true } else { false } }()
        }
        return coordinator.engineState == .ready && anyProvider && !coordinator.config.name.isEmpty
    }

    private func check(_ agents: [AgentSpec]) {
        for agent in agents {
            if case .answered = coordinator.probes[agent.id] { continue }
            coordinator.test(agent.id)
        }
    }
}

private enum StepStatus { case todo, waiting, done, failed }

/// One item on the setup checklist: its status, title and action, with optional details underneath.
private struct StepRow<Action: View, Below: View>: View {
    let status: StepStatus
    let title: String
    var detail: String?
    @ViewBuilder let action: Action
    @ViewBuilder var below: Below

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: 10) {
            mark.frame(width: 18)
            VStack(alignment: .leading, spacing: 6) {
                Text(title).fontWeight(.medium)
                if let detail { Text(detail).font(.callout).foregroundStyle(.secondary) }
                below
            }
            Spacer(minLength: 12)
            action
        }
        .padding(.vertical, 4)
    }

    @ViewBuilder private var mark: some View {
        switch status {
        case .todo: Image(systemName: "circle").foregroundStyle(.tertiary)
        case .waiting: ProgressView().controlSize(.small)
        case .done: Image(systemName: "checkmark.circle.fill").foregroundStyle(.green)
        case .failed: Image(systemName: "exclamationmark.circle.fill").foregroundStyle(.orange)
        }
    }
}

extension StepRow where Below == EmptyView {
    init(status: StepStatus, title: String, detail: String? = nil, @ViewBuilder action: () -> Action) {
        self.init(status: status, title: title, detail: detail, action: action, below: { EmptyView() })
    }
}
