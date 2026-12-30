import AppKit
import HexpertCore
import SwiftUI
import UniformTypeIdentifiers

struct MacControlPage: View {
    static let stopHint = "When the corners glow, move the pointer to take over. Press Esc twice to stop at any time."

    let coordinator: Coordinator
    @State private var issue: String?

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

    var body: some View {
        let actsAlone = settings.autonomy == .autonomous
        Form {
            SetupSection(page: .control, coordinator: coordinator)
            Section {
                Toggle(isOn: coordinator.binding(\.computerUse.enabled)) {
                    RowLabel("Let Hexpert Use Your Apps", symbol: "cursorarrow.motionlines")
                }
                if settings.enabled {
                    Picker(selection: coordinator.binding(\.computerUse.autonomy)) {
                        Text("Ask First").tag(ComputerUseSettings.Autonomy.supervised)
                        Text("Hands-Free").tag(ComputerUseSettings.Autonomy.autonomous)
                    } label: {
                        RowLabel("When Hexpert Acts", symbol: "checkmark.shield")
                    }
                    .pickerStyle(.segmented)
                }
                if !FileManager.default.isExecutableFile(atPath: ComputerAccess.helper.path) {
                    Label("The Computer Use helper is missing. Reinstall Hexpert.", systemImage: "exclamationmark.triangle").foregroundStyle(.orange)
                } else if let message = coordinator.computerIssue {
                    Label(message, systemImage: "exclamationmark.triangle").foregroundStyle(.orange)
                }
            } footer: {
                if settings.enabled {
                    if actsAlone {
                        Text("\(Self.stopHint) Password fields, Passwords and Keychain Access stay off limits.")
                    } else if settings.allowInteraction {
                        Text("Your assistant provider can read text in allowed apps. Hexpert asks before each click, text entry, scroll or screenshot.")
                    } else {
                        Text("Your assistant provider can read text in allowed apps. Hexpert asks before sharing a screenshot.")
                    }
                }
            }
            if settings.enabled {
                if !actsAlone {
                    Section("Allowed Apps") {
                        ForEach(settings.allowedApps, id: \.self) { appRow($0) }
                        Button(action: chooseApps) { RowLabel("Add Apps…", symbol: "plus") }
                            .buttonStyle(.borderless)
                        if let issue { Text(issue).foregroundStyle(.secondary) }
                    }
                }
                AdvancedSection {
                    if let agent = coordinator.assistantAgent, modelOption != nil || effortOption != nil || speedOption != nil {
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
                                            Text(agent.modelTitle(choice)).tag(String?.some(choice.value))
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
                    }
                    Toggle(isOn: coordinator.binding(\.computerUse.allowInteraction)) {
                        RowLabel("Click and Type", symbol: "hand.tap")
                    }
                    if !coordinator.config.hideFromSharing {
                        Toggle(isOn: coordinator.binding(\.computerUse.showCursor)) {
                            RowLabel("Show Hexpert’s Cursor", symbol: "cursorarrow")
                        }
                        .disabled(!settings.allowInteraction)
                    }
                }
            }
            Section("Built-in Apps") {
                ForEach(MacIntegration.allCases, id: \.self) { integration in
                    IntegrationRow(integration: integration, enabled: Binding(
                        get: { coordinator.config.macIntegrations[integration] == true },
                        set: { enabled in coordinator.update { $0.macIntegrations[integration] = enabled } }))
                }
            }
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
                    issue = "Passwords, Keychain Access and other protected apps can’t be added."
                    continue
                }
                if !config.computerUse.allowedApps.contains(id) { config.computerUse.allowedApps.append(id) }
            }
        }
    }
}
