import AppKit
import HexpertCore
import SwiftUI

struct MeetingsPage: View {
    let coordinator: Coordinator
    @State private var showsPreset = false
    @State private var showsInstructions = false

    var body: some View {
        let preset = InstructionPreset.named(coordinator.config.preset)
        Form {
            SetupSection(page: .meetings, coordinator: coordinator)
            Section {
                Toggle(isOn: coordinator.binding(\.meetingsEnabled)) { RowLabel("Meetings", symbol: "person.2") }
            } footer: {
                if coordinator.recordingPhase == .recording { Text("Turning off Meetings stops this recording.") }
            }
            if coordinator.config.meetingsEnabled {
                Section {
                    Toggle(isOn: coordinator.binding(\.meetingReminders)) { RowLabel("Remind Me Before Video Calls", symbol: "calendar") }
                    Toggle(isOn: coordinator.binding(\.autoSuggest)) { RowLabel("Suggest Answers Automatically", symbol: "text.bubble") }
                }
                Section("Instructions") {
                    Picker(selection: coordinator.binding(\.preset)) {
                        Text("None").tag(String?.none)
                        ForEach(InstructionPreset.all) { Text($0.name).tag(String?.some($0.id)) }
                    } label: {
                        RowLabel("Preset", symbol: preset?.symbol ?? "text.book.closed", detail: preset?.summary)
                    }
                    if let preset {
                        DisclosureRow(expanded: $showsPreset) { RowLabel("\(preset.name) Instructions") }
                        if showsPreset { PresetText(markdown: preset.instructions) }
                    }
                    DisclosureRow(expanded: $showsInstructions) { RowLabel("Your Instructions") }
                    if showsInstructions { SettingsTextEditor(text: coordinator.binding(\.instructions)) }
                }
                Section("Shortcuts") {
                    ShortcutRecorderRow(coordinator: coordinator, slot: .record)
                    ShortcutRecorderRow(coordinator: coordinator, slot: .suggest)
                }
                Section {
                    LabeledContent {
                        Button("Show in Finder") { NSWorkspace.shared.open(MeetingArchive.standard.folder) }
                            .disabled(!FileManager.default.fileExists(atPath: MeetingArchive.standard.folder.path))
                    } label: {
                        RowLabel("Recordings and Transcripts", symbol: "waveform")
                    }
                    Toggle(isOn: coordinator.binding(\.searchMeetings)) {
                        RowLabel("Let Providers Search Past Meetings", symbol: "clock.arrow.circlepath")
                    }
                }
            }
        }
        .onChange(of: coordinator.config.preset) { showsPreset = false }
    }
}

struct PresetIcon: View {
    let preset: InstructionPreset?
    let size: CGFloat

    var body: some View {
        SettingsTile(symbol: preset?.symbol ?? "nosign", color: color, size: size)
            .accessibilityHidden(true)
    }

    private var color: Color {
        guard let preset, let index = InstructionPreset.all.firstIndex(of: preset) else { return Color(white: 0.56) }
        return MemoryPage.palette[index % MemoryPage.palette.count]
    }
}

/// A preset's Markdown, with its "## " lines shown as headings.
private struct PresetText: View {
    let markdown: String

    var body: some View {
        Text(styled)
            .font(.callout)
            .lineSpacing(3)
            .foregroundStyle(.secondary)
            .textSelection(.enabled)
            .frame(maxWidth: .infinity, alignment: .leading)
    }

    private var styled: AttributedString {
        var text = AttributedString()
        for line in markdown.split(separator: "\n") {
            let isHeading = line.hasPrefix("## ")
            if !text.characters.isEmpty { text += AttributedString(isHeading ? "\n\n" : "\n") }
            var part = AttributedString(String(isHeading ? line.dropFirst(3) : line))
            if isHeading { part.font = .callout.weight(.semibold) }
            text += part
        }
        return text
    }
}
