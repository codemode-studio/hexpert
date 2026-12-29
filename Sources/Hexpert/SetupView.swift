import AppKit
import AVFoundation
import HexpertCore
import SwiftUI
import UniformTypeIdentifiers

struct SetupView: View {
    let coordinator: Coordinator
    let finish: () -> Void
    @State private var addingProvider = false
    @State private var micStatus = AVCaptureDevice.authorizationStatus(for: .audio)
    @State private var accessibilityGranted = ComputerAccess.accessibility.granted
    @State private var accessibilityRequested = false
    @State private var recordingGranted = ComputerAccess.recording.granted
    @State private var recordingRequested = false
    @State private var appsIssue: String?

    private static let loginCommands = ["claude": "claude auth login", "codex": "codex login"]

    var body: some View {
        Form {
            Section {
                HStack(alignment: .top, spacing: 14) {
                    Image(nsImage: NSApp.applicationIconImage).resizable().frame(width: 52, height: 52)
                    VStack(alignment: .leading, spacing: 4) {
                        Text("Set Up Hexpert").font(.title2.weight(.semibold))
                        Text("Private and local-first. Speech, dictation, and fast local actions run 100% on your Mac—no telemetry, no extra cloud account, and no API keys.")
                            .font(.callout)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
                .padding(.vertical, 2)
            }
            Section("On-Device Models") {
                speechRow
                decisionModelRow
            }
            Section {
                microphoneRow
                accessibilityRow
                screenRecordingRow
                computerUseRow
            } header: {
                Text("Permissions for Full Mac Control")
            } footer: {
                Text("Ask First checks with you before each action. Hands-Free works across apps without asking every time. Both exclude password fields and security apps.")
            }
            Section("Providers & Profile") {
                providersRow
                Toggle(isOn: coordinator.binding(\.privateMode)) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Private Mode")
                        Text(SettingsRow.privateModeHint)
                            .font(.callout)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
                Toggle("Open at Login", isOn: coordinator.binding(\.openAtLogin))
                StepRow(status: coordinator.config.name.isEmpty ? .todo : .done, title: "Your Name") {
                    TextField("Your Name", text: coordinator.binding(\.name)).labelsHidden().textFieldStyle(.roundedBorder).frame(width: 180)
                }
            }
        }
        .formStyle(.grouped)
        .sheet(isPresented: $addingProvider) {
            AddProviderSheet(coordinator: coordinator)
        }
        .onAppear {
            refreshPermissions()
            coordinator.chatGPT.refresh()
        }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            refreshPermissions()
        }
        .safeAreaInset(edge: .bottom) {
            HStack {
                Label("Audio, models, and history stay on this Mac.", systemImage: "lock.shield.fill")
                    .font(.callout)
                    .foregroundStyle(.secondary)
                Spacer()
                Button(startTitle, action: finish)
                    .buttonStyle(.borderedProminent)
                    .controlSize(.large)
                    .keyboardShortcut(.defaultAction)
                    .disabled(!ready)
            }
            .padding(.horizontal, 20)
            .padding(.vertical, 14)
            .background(.bar)
        }
    }

    private func refreshPermissions() {
        micStatus = AVCaptureDevice.authorizationStatus(for: .audio)
        accessibilityGranted = ComputerAccess.accessibility.granted
        recordingGranted = ComputerAccess.recording.granted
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
            case .off: Button("Download 740 MB") { coordinator.startEngine() }.buttonStyle(.borderedProminent)
            case .failed: Button("Try Again") { coordinator.startEngine() }
            default: EmptyView()
            }
        }
    }

    private var decisionModelRow: some View {
        let installed = coordinator.decisionModelState == .ready || coordinator.hasLocalDecisionModelFiles
        let status: StepStatus =
            switch coordinator.decisionModelState {
            case .ready: .done
            case .downloading, .verifying, .loading: .waiting
            case .failed: .failed
            case .notInstalled: installed ? .done : .todo
            }
        let detail: String =
            switch coordinator.decisionModelState {
            case .notInstalled:
                "Highly recommended. Navigates apps, clicks buttons, switches threads, and stops apps offline on Apple silicon in ~250 ms."
            default:
                coordinator.decisionModelDetail
            }
        return StepRow(status: status, title: "Local Decision Model (\(DecisionModelSpec.d1_2B.name))", badge: "Recommended", detail: detail) {
            switch coordinator.decisionModelState {
            case .notInstalled where !installed:
                Button("Download 1.1 GB") { coordinator.installDecisionModel() }
                    .buttonStyle(.borderedProminent)
            case .downloading(_, let fraction):
                HStack(spacing: 8) {
                    ProgressView(value: fraction).frame(width: 96)
                    Button("Cancel", action: coordinator.cancelDecisionModelInstall)
                }
            case .verifying:
                Button("Cancel", action: coordinator.cancelDecisionModelInstall)
            case .failed:
                Button("Try Again") { coordinator.installDecisionModel() }
            default:
                EmptyView()
            }
        }
    }

    private var microphoneRow: some View {
        let status: StepStatus =
            switch micStatus {
            case .authorized: .done
            case .denied, .restricted: .failed
            default: .todo
            }
        return StepRow(status: status, title: "Microphone", detail: "Listen for voice commands and local on-device dictation.") {
            switch micStatus {
            case .authorized:
                EmptyView()
            case .notDetermined:
                Button("Allow…") {
                    Task {
                        _ = await AVCaptureDevice.requestAccess(for: .audio)
                        refreshPermissions()
                    }
                }
            default:
                Button("Open Settings") {
                    if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Microphone") {
                        NSWorkspace.shared.open(url)
                    }
                }
            }
        }
    }

    private var accessibilityRow: some View {
        StepRow(
            status: accessibilityGranted ? .done : .todo,
            title: "Accessibility",
            detail: "Paste dictation into any app, use global shortcuts, and click or scroll inside apps."
        ) {
            if !accessibilityGranted {
                Button(accessibilityRequested ? "Open Settings" : "Allow…") {
                    if accessibilityRequested { ComputerAccess.accessibility.openSettings() }
                    else { ComputerAccess.accessibility.request() }
                    accessibilityRequested = true
                    refreshPermissions()
                }
            }
        }
    }

    private var screenRecordingRow: some View {
        StepRow(
            status: recordingGranted ? .done : .todo,
            title: "Screen & System Audio Recording",
            badge: recordingGranted ? nil : "Recommended",
            detail: "See windows locally to verify actions, self-correct when a dialog or UI gets in the way, and record meeting audio. Frames stay on this Mac unless escalated."
        ) {
            if !recordingGranted {
                Button(recordingRequested ? "Open Settings" : "Allow…") {
                    if recordingRequested { ComputerAccess.recording.openSettings() }
                    else { ComputerAccess.recording.request() }
                    recordingRequested = true
                    refreshPermissions()
                }
            }
        }
    }

    private var computerUseRow: some View {
        let settings = coordinator.config.computerUse
        let status: StepStatus = settings.hasAccess ? .done : .todo
        let detail: String =
            if !settings.enabled {
                "Opt in to let Hexpert navigate, click, scroll, and drive apps across your Mac."
            } else if settings.autonomy == .autonomous {
                MacControlPage.stopHint
            } else if settings.allowedApps.isEmpty {
                "Choose the apps Hexpert can use, or switch to Hands-Free for all of them."
            } else {
                "Asks first in \(settings.allowedApps.count) app\(settings.allowedApps.count == 1 ? "" : "s")."
            }
        return StepRow(status: status, title: "Let Hexpert Use Your Apps", detail: detail) {
            Toggle("Let Hexpert Use Your Apps", isOn: coordinator.binding(\.computerUse.enabled))
                .toggleStyle(.switch)
                .labelsHidden()
        } below: {
            if settings.enabled {
                HStack(spacing: 10) {
                    Picker("Mode", selection: coordinator.binding(\.computerUse.autonomy)) {
                        Text("Ask First").tag(ComputerUseSettings.Autonomy.supervised)
                        Text("Hands-Free").tag(ComputerUseSettings.Autonomy.autonomous)
                    }
                    .labelsHidden()
                    .pickerStyle(.segmented)
                    .frame(width: 210)
                    if settings.autonomy == .supervised {
                        Button("Choose Apps…", action: chooseApps)
                    }
                }
            }
            if let appsIssue {
                Text(appsIssue).font(.callout).foregroundStyle(.secondary)
            }
        }
    }

    private func chooseApps() {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.application]
        panel.allowsMultipleSelection = true
        panel.directoryURL = URL(fileURLWithPath: "/Applications")
        panel.sharingType = coordinator.config.hideFromSharing ? .none : .readOnly
        panel.prompt = "Allow Apps"
        guard panel.runModal() == .OK else { return }
        appsIssue = nil
        coordinator.update { config in
            config.computerUse.enabled = true
            for url in panel.urls {
                guard let id = Bundle(url: url)?.bundleIdentifier, id != Bundle.main.bundleIdentifier,
                    ComputerUseSettings.canAdd(id)
                else {
                    appsIssue = "Passwords, Keychain Access and other protected apps can’t be added."
                    continue
                }
                if !config.computerUse.allowedApps.contains(id) { config.computerUse.allowedApps.append(id) }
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
        let detail = hasDecisionModel
            ? "Optional for local-only use. Connect ChatGPT, Claude, or another provider for complex reasoning and coding."
            : "Uses your own local sign-ins (no API keys stored in Hexpert)."
        return StepRow(status: status, title: "Connect Cloud Providers", detail: detail) {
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
                if agent.isChatGPT, !coordinator.chatGPT.isSignedIn {
                    let idle = coordinator.chatGPT.state == .signedOut
                    if !idle {
                        ProviderIcon(id: agent.id, size: 16)
                        Text(agent.name)
                    }
                    ChatGPTSignIn(coordinator: coordinator)
                    if let step = coordinator.chatGPT.step, !idle || coordinator.chatGPT.issue != nil {
                        Text(step).foregroundStyle(coordinator.chatGPT.issue == nil ? AnyShapeStyle(.secondary) : AnyShapeStyle(.orange))
                    }
                } else {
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
                }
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

    private var hasDecisionModel: Bool {
        coordinator.decisionModelState == .ready || coordinator.hasLocalDecisionModelFiles
    }

    private var startTitle: String {
        let settings = coordinator.config.computerUse
        return settings.enabled && settings.autonomy == .autonomous ? "Start Hands-Free" : "Start Using Hexpert"
    }

    private var ready: Bool {
        let anyProvider = coordinator.config.agents.contains { agent in
            agent.enabled && { if case .answered = $0 { true } else { false } }(coordinator.probes[agent.id])
        }
        return coordinator.engineState == .ready && !coordinator.config.name.isEmpty && (anyProvider || hasDecisionModel)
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
    var badge: String?
    var detail: String?
    @ViewBuilder let action: Action
    @ViewBuilder var below: Below

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: 10) {
            mark.frame(width: 18)
            VStack(alignment: .leading, spacing: 6) {
                HStack(spacing: 6) {
                    Text(title).fontWeight(.medium)
                    if let badge {
                        Text(badge)
                            .font(.caption2.weight(.semibold))
                            .foregroundStyle(.green)
                            .padding(.horizontal, 6)
                            .padding(.vertical, 2)
                            .background(.green.opacity(0.14), in: .capsule)
                    }
                }
                if let detail {
                    Text(detail).font(.callout).foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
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
    init(status: StepStatus, title: String, badge: String? = nil, detail: String? = nil, @ViewBuilder action: () -> Action) {
        self.init(status: status, title: title, badge: badge, detail: detail, action: action, below: { EmptyView() })
    }
}
