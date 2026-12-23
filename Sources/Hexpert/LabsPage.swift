import HexpertCore
import SwiftUI

/// Experimental features. One leaves for its own page once it's ready for everyone, or goes away.
struct LabsPage: View {
    let coordinator: Coordinator

    var body: some View {
        Form {
            if FileManager.default.isExecutableFile(atPath: coordinator.config.hexPath) {
                Section {
                    Toggle(isOn: coordinator.binding(\.followHexMeetings)) { RowLabel("Follow Recordings in the Hex App", symbol: "link") }
                        .disabled(!coordinator.config.meetingsEnabled)
                }
            }
            Section {
                Toggle(isOn: coordinator.binding(\.routingLog)) {
                    RowLabel(
                        "Log Routing Decisions", symbol: "list.bullet.rectangle",
                        detail: "Records what Hexpert hears, including speech it ignores, on this Mac only.")
                }
                .disabled(!coordinator.config.localRouting)
                if coordinator.config.localRouting, coordinator.config.routingLog {
                    Toggle(isOn: coordinator.binding(\.routingAudio)) {
                        RowLabel(
                            "Save Voice Recordings", symbol: "waveform",
                            detail: "Keeps the last \(RoutingLog.maxClips) clips, including overheard speech, on this Mac only.")
                    }
                }
                if coordinator.hasRoutingLog {
                    LabeledContent {
                        Button("Delete All", role: .destructive, action: coordinator.deleteRoutingLog)
                    } label: {
                        RowLabel("Saved Logs", symbol: "folder")
                    }
                }
            }
        }
    }
}
