import AppKit
import HexpertCore
import ServiceManagement
import SwiftUI

struct GeneralPage: View {
    let coordinator: Coordinator
    let checkForUpdates: () -> Void

    var body: some View {
        Form {
            Section {
                TextField(text: coordinator.binding(\.name)) { RowLabel("Name", symbol: "person") }
                VStack(alignment: .leading, spacing: 8) {
                    RowLabel("About You", symbol: "text.alignleft")
                    SettingsTextEditor(text: coordinator.binding(\.about))
                }
            }
            Section {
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
                LabeledContent {
                    Button("Check for Updates…", action: checkForUpdates)
                } label: {
                    RowLabel("Version \(Self.version)", symbol: "arrow.triangle.2.circlepath")
                }
            }
            Section("Bubble") {
                Picker(selection: coordinator.binding(\.position)) {
                    ForEach(OverlayPosition.allCases, id: \.self) { Text($0.title).tag($0) }
                } label: {
                    RowLabel("Position", symbol: "macwindow")
                }
                ShortcutRecorderRow(coordinator: coordinator, slot: .overlay)
                Toggle(isOn: coordinator.binding(\.allSpaces)) { RowLabel("Show on every Space and over full-screen apps", symbol: "square.on.square") }
            }
            Section("Privacy") {
                Toggle(isOn: coordinator.binding(\.privateMode)) {
                    RowLabel("Private Mode", symbol: "lock", detail: SettingsRow.privateModeHint)
                }
                Toggle(isOn: coordinator.binding(\.hideFromSharing)) { RowLabel("Hide from screen sharing", symbol: "eye.slash") }
            }
        }
        .onAppear { coordinator.syncLoginItem() }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in coordinator.syncLoginItem() }
    }

    private static let version = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "dev"
}

struct SettingsTextEditor: View {
    @Binding var text: String

    var body: some View {
        TextEditor(text: $text)
            .font(.body)
            .frame(height: 72)
            .scrollContentBackground(.hidden)
            .padding(8)
            .background(.quaternary.opacity(0.5), in: .rect(cornerRadius: 8))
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
