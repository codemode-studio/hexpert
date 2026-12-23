import AppKit
import HexpertCore
import SwiftUI

/// A Mac app Hexpert works with directly, with its switch and whatever keeps it from working.
struct IntegrationRow: View {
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
                    Text(integration.name)
                    Text(actions).font(.caption).foregroundStyle(.secondary)
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                if result == .running {
                    ProgressView().controlSize(.small)
                } else if enabled, access == .notRequested {
                    Button("Allow…") { result = .running }.accessibilityLabel("Allow \(integration.name)")
                }
                Toggle(integration.name, isOn: $enabled)
                    .toggleStyle(.switch)
                    .labelsHidden()
            }
            if enabled, let problem {
                Text(problem).font(.callout).foregroundStyle(.orange).padding(.leading, SettingsRow.iconWidth + SettingsRow.spacing)
            }
        }
        .contextMenu { Button("Test") { result = .running }.disabled(!enabled || result == .running) }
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
