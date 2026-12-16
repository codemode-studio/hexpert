import AppKit
import HexpertCore
import SwiftUI
import UniformTypeIdentifiers

struct ComputerUsePage: View {
    let coordinator: Coordinator
    @State private var issue: String?

    private var settings: ComputerUseSettings { coordinator.config.computerUse }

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
            } footer: {
                if settings.autonomy == .autonomous {
                    Text("Hands-free control across non-protected apps without per-action popups. Move your mouse or press Esc twice to stop immediately. Password fields and security apps stay off-limits.")
                } else if settings.allowInteraction {
                    Text("Your assistant provider can read text in allowed apps. Hexpert asks before each click, text entry, scroll or screenshot.")
                } else {
                    Text("Your assistant provider can read text in allowed apps. Hexpert asks before sharing a screenshot.")
                }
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
            .disabled(!settings.enabled)
            if !FileManager.default.isExecutableFile(atPath: ComputerAccess.helper.path) {
                Text("The Computer Use helper is missing. Reinstall Hexpert.").foregroundStyle(.secondary)
            } else if let message = coordinator.computerIssue {
                Text(message).foregroundStyle(.secondary)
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
                    issue = "Protected apps and apps in Mac Integrations can’t be added."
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
                     detail: permission == .recording ? "Only needed for screenshots" : nil)
        }
        .onAppear { granted = permission.granted }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            granted = permission.granted
        }
    }
}
