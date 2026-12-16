import AppKit
import HexpertCore
import SwiftUI

struct MacIntegrationsPage: View {
    let coordinator: Coordinator

    var body: some View {
        Form {
            Section {
                ForEach(MacIntegration.allCases, id: \.self) { integration in
                    IntegrationRow(integration: integration, enabled: Binding(
                        get: { coordinator.config.macIntegrations[integration] == true },
                        set: { enabled in coordinator.update { $0.macIntegrations[integration] = enabled } }))
                }
            } footer: {
                Text("Testing Mail or Messages may open the app. macOS may ask for access.")
            }
        }
    }
}

private struct IntegrationRow: View {
    let integration: MacIntegration
    @Binding var enabled: Bool
    @State private var access: MacIntegration.Access?
    @State private var result: TestResult?

    private enum TestResult: Equatable {
        case running, passed, failed(String)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: SettingsRow.spacing) {
                icon
                VStack(alignment: .leading, spacing: 2) {
                    Text(integration.name).fontWeight(.semibold)
                    Text(actions).font(.caption).foregroundStyle(.secondary)
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                if enabled { status.font(.caption).fixedSize() }
                Button("Test") { result = .running }
                    .accessibilityLabel("Test \(integration.name)")
                    .disabled(!enabled || result == .running)
                Toggle(integration.name, isOn: $enabled)
                    .toggleStyle(.switch)
                    .labelsHidden()
            }
            if enabled, let problem {
                Text(problem).font(.callout).foregroundStyle(.secondary).padding(.leading, SettingsRow.iconWidth + SettingsRow.spacing)
            }
        }
        .task(id: enabled) {
            result = nil
            await refreshAccess()
        }
        .task(id: result == .running) {
            guard result == .running else { return }
            let outcome: TestResult
            do {
                try await ActionsMCP(approver: nil).test(integration)
                outcome = .passed
            } catch {
                outcome = .failed(error.localizedDescription)
            }
            await refreshAccess()
            if !Task.isCancelled { result = outcome }
        }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            Task { await refreshAccess() }
        }
    }

    private func refreshAccess() async {
        let current = enabled ? await integration.access() : nil
        guard !Task.isCancelled, current != access else { return }
        access = current
        if result != .running { result = nil }
    }

    @ViewBuilder private var icon: some View {
        if let url = NSWorkspace.shared.urlForApplication(withBundleIdentifier: integration.bundleIdentifier) {
            Image(nsImage: NSWorkspace.shared.icon(forFile: url.path)).resizable().frame(width: SettingsRow.iconWidth, height: SettingsRow.iconWidth)
        } else {
            SettingsTile(symbol: integration == .spotlight ? "magnifyingglass" : "app", color: .blue, size: SettingsRow.iconWidth)
        }
    }

    private var actions: String {
        switch integration {
        case .finder: "Move, copy, zip and trash files"
        case .spotlight: "Find files by name or content"
        case .contacts: "Find emails and phone numbers"
        case .mail: "Draft emails with attachments"
        case .messages: "Send iMessages with approval"
        case .shortcuts: "Run shortcuts with approval"
        }
    }

    @ViewBuilder private var status: some View {
        switch result {
        case .running: ProgressView().controlSize(.small)
        case .passed: Label(access == .limited ? "Limited" : "Passed", systemImage: "checkmark.circle.fill").foregroundStyle(.green)
        case .failed:
            Label(access == .denied || access == .restricted ? "Blocked" : "Failed", systemImage: "exclamationmark.triangle.fill")
                .foregroundStyle(.orange)
        case nil:
            switch access {
            case .allowed: Text("Allowed").foregroundStyle(.secondary)
            case .limited: Text("Limited").foregroundStyle(.secondary)
            case .notRequested: Text("Needs Access").foregroundStyle(.secondary)
            case .denied, .restricted: Text("Blocked").foregroundStyle(.orange)
            case .appClosed: Text("App Closed").foregroundStyle(.secondary)
            case nil: EmptyView()
            }
        }
    }

    private var problem: String? {
        if access == .denied {
            let pane = integration == .contacts ? "Contacts" : "Automation"
            return "Allow Hexpert in System Settings › Privacy & Security › \(pane)."
        }
        if access == .restricted { return "This Mac restricts access to \(integration.name)." }
        if case .failed(let message) = result { return message }
        return nil
    }
}
