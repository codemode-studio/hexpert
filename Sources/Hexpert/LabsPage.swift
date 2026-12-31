import AppKit
import HexpertCore
import SwiftUI

/// Experimental features. One leaves for its own page once it's ready for everyone, or goes away.
struct LabsPage: View {
    let coordinator: Coordinator

    var body: some View {
        Form {
            SetupSection(page: .labs, coordinator: coordinator)
            Section {
                Toggle(isOn: coordinator.binding(\.annotations)) {
                    RowLabel(
                        "Annotations", symbol: "pencil.and.scribble",
                        detail: "Records your screen while you talk, and notes what you point at. Hold ⌥ to draw.")
                }
                if coordinator.config.annotations { ShortcutRecorderRow(coordinator: coordinator, slot: .annotation) }
                if coordinator.hasAnnotations {
                    LabeledContent {
                        Button("Show in Finder") { NSWorkspace.shared.open(ConfigFile.annotations) }
                        Button("Move All to Trash", role: .destructive) { coordinator.trashAnnotation() }
                            .disabled(coordinator.annotator.isActive)
                    } label: {
                        RowLabel("Saved Annotations", symbol: "folder")
                    }
                }
            }
            Section {
                Toggle(isOn: coordinator.binding(\.repliesAvoidContent)) {
                    RowLabel(
                        "Keep Replies Off Content", symbol: "rectangle.dashed",
                        detail: "Moves replies to an empty spot nearby, and again when the window changes.")
                }
            }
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
