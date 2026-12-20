import AppKit
import HexpertCore
import SwiftUI
import UniformTypeIdentifiers

struct ComputerUsePage: View {
    static let stopHint = "When the corners glow, move the pointer to take over. Press Esc twice to stop at any time."

    let coordinator: Coordinator
    @State private var issue: String?
    @State private var recordingGranted = ComputerAccess.recording.granted
    @State private var recordingRequested = false

    private var settings: ComputerUseSettings { coordinator.config.computerUse }

    private var assistantOptions: [SessionOption] {
        guard let id = coordinator.assistantAgent?.id else { return [] }
        return coordinator.agentOptions[id] ?? []
    }

    private var modelOption: SessionOption? { assistantOptions.first { $0.category == "model" } }

    private var selectedModel: String? {
        guard let agent = coordinator.assistantAgent, let modelOption, let model = settings.model else { return nil }
        return agent.selectableModelChoices(in: modelOption).contains(where: { $0.value == model }) ? model : nil
    }

    private var effectiveModel: String? {
        guard let agent = coordinator.assistantAgent else { return nil }
        return selectedModel ?? modelOption.map { agent.defaultModelValue(in: $0) }
    }

    private var effectiveOptions: [SessionOption] {
        guard let id = coordinator.assistantAgent?.id else { return [] }
        return coordinator.options(for: id, model: effectiveModel)
    }

    private var effortOption: SessionOption? { effectiveOptions.first { $0.category == "thought_level" } }
    private var speedOption: SessionOption? { effectiveOptions.first { $0.category == "speed" } }

    private var selectedEffort: String? {
        guard let effortOption, let effort = settings.effort else { return nil }
        return effortOption.choices.contains(where: { $0.value == effort }) ? effort : nil
    }

    private var usesCustomModel: Bool { modelOption == nil || selectedModel != nil }

    private var effectiveEffort: String? {
        if usesCustomModel, let custom = selectedEffort { return custom }
        guard let agent = coordinator.assistantAgent, let opt = effortOption else { return nil }
        return agent.options[opt.id] ?? opt.currentValue
    }

    private var effectiveFastMode: Bool {
        if usesCustomModel { return settings.fastMode }
        guard let agent = coordinator.assistantAgent, let opt = speedOption else { return true }
        return (agent.options[opt.id] ?? opt.currentValue).lowercased() == "on"
    }

    private var showsSlowSpeedHint: Bool {
        let slowEffort = effectiveEffort.map { !["low", "minimal", "default", "none"].contains($0.lowercased()) } ?? false
        let fastModeOff = speedOption != nil && !effectiveFastMode
        return settings.enabled && (slowEffort || fastModeOff)
    }

    var body: some View {
        Form {
            Section {
                Toggle(isOn: coordinator.binding(\.computerUse.enabled)) {
                    RowLabel("Enable Computer Use", symbol: "cursorarrow.motionlines")
                }
                Picker(selection: coordinator.binding(\.computerUse.autonomy)) {
                    Text("Supervised").tag(ComputerUseSettings.Autonomy.supervised)
                    Text("Autonomous (Hands-Free)").tag(ComputerUseSettings.Autonomy.autonomous)
                } label: {
                    RowLabel("Control Mode", symbol: "wand.and.sparkles")
                }
                .disabled(!settings.enabled)
                Toggle(isOn: coordinator.binding(\.computerUse.allowInteraction)) {
                    RowLabel("Allow Interaction", symbol: "hand.tap")
                }
                .disabled(!settings.enabled)
                if !coordinator.config.hideFromSharing {
                    Toggle(isOn: coordinator.binding(\.computerUse.showCursor)) {
                        RowLabel("Show Assistant Cursor", symbol: "cursorarrow")
                    }
                    .disabled(!settings.enabled || !settings.allowInteraction)
                }
                if settings.enabled, !recordingGranted {
                    HStack(alignment: .center, spacing: 10) {
                        Image(systemName: "rectangle.dashed.badge.record")
                            .foregroundStyle(.orange)
                            .font(.callout)
                        VStack(alignment: .leading, spacing: 2) {
                            Text("Enable Screen Recording for visual self-correction")
                                .font(.callout.weight(.medium))
                            Text("Lets Hexpert inspect live window frames locally and retry automatically if a dialog or control misses.")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                        Spacer(minLength: 8)
                        Button(recordingRequested ? "Open Settings" : "Allow…") {
                            if recordingRequested { ComputerAccess.recording.openSettings() }
                            else { ComputerAccess.recording.request() }
                            recordingRequested = true
                            recordingGranted = ComputerAccess.recording.granted
                        }
                        .controlSize(.small)
                    }
                    .padding(.vertical, 2)
                }
            } footer: {
                if settings.autonomy == .autonomous {
                    Text("Hexpert works in the background when possible. \(Self.stopHint) Password fields and security apps stay off-limits.")
                } else if settings.allowInteraction {
                    Text("Your assistant provider can read text in allowed apps. Hexpert asks before each click, text entry, scroll or screenshot.")
                } else {
                    Text("Your assistant provider can read text in allowed apps. Hexpert asks before sharing a screenshot.")
                }
            }
            if let agent = coordinator.assistantAgent, modelOption != nil || effortOption != nil || speedOption != nil {
                Section {
                    LabeledContent {
                        HStack(spacing: 6) {
                            if let modelOption {
                                let current = selectedModel
                                let choices = agent.visibleModelChoices(in: modelOption, preserving: current)
                                Picker("Model", selection: Binding(
                                    get: { current },
                                    set: { new in coordinator.update { $0.computerUse.model = new } }
                                )) {
                                    Text("Same as Assistant").tag(String?.none)
                                    ForEach(choices, id: \.value) { choice in
                                        Text(choice.name).tag(String?.some(choice.value))
                                    }
                                }
                                .labelsHidden()
                                .fixedSize()
                                .help("Model for Computer Use")
                            }
                            if usesCustomModel, let effortOption {
                                Picker("Reasoning Effort", selection: Binding(
                                    get: { selectedEffort },
                                    set: { new in coordinator.update { $0.computerUse.effort = new } }
                                )) {
                                    Text("Default").tag(String?.none)
                                    ForEach(effortOption.choices, id: \.value) { choice in
                                        Text(choice.name).tag(String?.some(choice.value))
                                    }
                                }
                                .labelsHidden()
                                .fixedSize()
                                .help("Reasoning effort")
                            }
                            if usesCustomModel, speedOption != nil {
                                Picker("Speed", selection: coordinator.binding(\.computerUse.fastMode)) {
                                    Text("Fast").tag(true)
                                    Text("Standard").tag(false)
                                }
                                .labelsHidden()
                                .fixedSize()
                                .help("Speed tier")
                            }
                        }
                    } label: {
                        RowLabel("Model", symbol: "cpu")
                    }
                    if showsSlowSpeedHint {
                        HStack(alignment: .top, spacing: 8) {
                            Image(systemName: "exclamationmark.triangle.fill")
                                .foregroundStyle(.orange)
                                .font(.callout)
                            Text("Higher effort or Standard speed can make desktop actions slower.")
                                .font(.callout)
                                .foregroundStyle(.secondary)
                        }
                        .padding(.vertical, 2)
                    }
                } header: {
                    Text("Model & Speed")
                } footer: {
                    Text("Use a lighter, faster model for desktop control while keeping your primary model for meetings and reasoning.")
                }
                .disabled(!settings.enabled)
            }
            if settings.autonomy == .supervised {
                Section("Allowed Apps") {
                    ForEach(settings.allowedApps, id: \.self) { appRow($0) }
                    Button(action: chooseApps) { RowLabel("Add Apps…", symbol: "plus") }
                        .buttonStyle(.borderless)
                    if let issue { Text(issue).foregroundStyle(.secondary) }
                }
            } else {
                Section("App Scope") {
                    RowLabel(
                        "All Non-Protected Apps",
                        symbol: "macwindow.on.rectangle",
                        detail: "Password managers, Terminal, and System Settings are always excluded.")
                }
                .disabled(!settings.enabled)
            }
            Section("Mac Permissions") {
                ForEach(ComputerAccess.allCases, id: \.self) { permission in
                    PermissionRow(permission: permission)
                }
            }
            if !FileManager.default.isExecutableFile(atPath: ComputerAccess.helper.path) {
                Text("The Computer Use helper is missing. Reinstall Hexpert.").foregroundStyle(.secondary)
            } else if let message = coordinator.computerIssue {
                Text(message).foregroundStyle(.secondary)
            }
        }
        .onAppear { recordingGranted = ComputerAccess.recording.granted }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            recordingGranted = ComputerAccess.recording.granted
        }
    }

    private func appRow(_ id: String) -> some View {
        let url = NSWorkspace.shared.urlForApplication(withBundleIdentifier: id)
        let name = url.map {
            let displayName = FileManager.default.displayName(atPath: $0.path)
            return displayName.hasSuffix(".app") ? String(displayName.dropLast(4)) : displayName
        } ?? id
        return HStack(spacing: SettingsRow.spacing) {
            if let url {
                Image(nsImage: NSWorkspace.shared.icon(forFile: url.path)).resizable().frame(width: SettingsRow.iconWidth, height: SettingsRow.iconWidth)
            } else {
                Image(systemName: "app.dashed").frame(width: SettingsRow.iconWidth, height: SettingsRow.height)
            }
            Text(name)
            Spacer()
            Button {
                coordinator.update { $0.computerUse.allowedApps.removeAll { $0 == id } }
            } label: {
                Image(systemName: "minus.circle")
            }
            .buttonStyle(.borderless)
            .foregroundStyle(.secondary)
            .accessibilityLabel("Remove \(name)")
        }
    }

    private func chooseApps() {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.application]
        panel.allowsMultipleSelection = true
        panel.directoryURL = URL(fileURLWithPath: "/Applications")
        panel.sharingType = coordinator.config.hideFromSharing ? .none : .readOnly
        panel.prompt = "Add Apps"
        guard panel.runModal() == .OK else { return }
        issue = nil
        coordinator.update { config in
            for url in panel.urls {
                guard let id = Bundle(url: url)?.bundleIdentifier, id != Bundle.main.bundleIdentifier,
                    ComputerUseSettings.canAdd(id)
                else {
                    issue = "Protected security and system apps can’t be added."
                    continue
                }
                if !config.computerUse.allowedApps.contains(id) { config.computerUse.allowedApps.append(id) }
            }
        }
    }
}

struct PermissionRow: View {
    let permission: ComputerAccess
    @State private var granted = false
    @State private var requested = false

    var body: some View {
        LabeledContent {
            if granted {
                Label("Allowed", systemImage: "checkmark.circle.fill").foregroundStyle(.green)
            } else {
                Button(requested ? "Open Settings" : "Allow…") {
                    if requested { permission.openSettings() } else { permission.request() }
                    requested = true
                    granted = permission.granted
                }
                .accessibilityLabel("Allow \(permission.rawValue)")
            }
        } label: {
            RowLabel(permission.rawValue, symbol: permission == .accessibility ? "accessibility" : "rectangle.dashed.badge.record",
                     detail: permission == .recording ? "Verify actions visually, self-correct on misses, and capture screenshots" : nil)
        }
        .onAppear { granted = permission.granted }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            granted = permission.granted
        }
    }
}
