import AppKit
import HexpertCore
import SwiftUI

struct HistoryPage: View {
    let coordinator: Coordinator
    @State private var meetings: [MeetingHistory]?

    var body: some View {
        NavigationStack {
            if let meetings, meetings.isEmpty {
                ContentUnavailableView("No History Yet", systemImage: "clock")
            } else {
                Form {
                    ForEach(meetings ?? []) { meeting in
                        NavigationLink {
                            MeetingPage(meeting: meeting, coordinator: coordinator)
                        } label: {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(coordinator.config.display(meeting.title))
                                Text(summary(meeting)).font(.caption).foregroundStyle(.secondary)
                            }
                        }
                    }
                }
            }
        }
        .task(id: coordinator.meeting?.id) { meetings = await HistoryLog(folder: ConfigFile.history).meetings() }
    }

    private func summary(_ meeting: MeetingHistory) -> String {
        let count = meeting.requests.count
        let date = meeting.startedAt.formatted(date: .abbreviated, time: .shortened)
        return count == 0 ? date : "\(date) · \(count == 1 ? "1 request" : "\(count) requests")"
    }
}

private struct MeetingPage: View {
    let meeting: MeetingHistory
    let coordinator: Coordinator
    @State private var recording: MeetingRecording?
    @State private var transcript = ""
    @State private var expanded = false

    var body: some View {
        Form {
            if let recording {
                Section {
                    LabeledContent {
                        Button("Show in Finder") {
                            NSWorkspace.shared.activateFileViewerSelecting([MeetingArchive.standard.directory(recording.id)])
                        }
                    } label: {
                        HStack(spacing: 8) {
                            RowLabel("Recording", symbol: "waveform")
                            if let end = recording.endedAt {
                                let duration = Duration.seconds(end.timeIntervalSince(recording.startedAt))
                                Text(duration.formatted(.time(pattern: duration >= .seconds(3600) ? .hourMinuteSecond : .minuteSecond)))
                                    .monospacedDigit()
                                    .foregroundStyle(.secondary)
                            }
                        }
                    }
                    if let issue = recording.issue {
                        Label(coordinator.config.display(issue), systemImage: "exclamationmark.triangle").foregroundStyle(.orange)
                    }
                    if !transcript.isEmpty {
                        DisclosureGroup("Transcript", isExpanded: $expanded) {
                            Text(coordinator.config.display(transcript)).textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading)
                        }
                    }
                }
            } else if meeting.requests.isEmpty {
                Text("No questions").foregroundStyle(.secondary)
            }
            ForEach(meeting.requests) { entry in
                Section {
                    let attempts = entry.attempts.filter { $0.outcome != .abstained }
                    if attempts.isEmpty {
                        Text("Nothing to suggest").foregroundStyle(.secondary)
                    }
                    ForEach(Array(attempts.enumerated()), id: \.offset) { _, attempt in
                        AttemptRow(
                            attempt: attempt, privateMode: coordinator.config.privateMode,
                            name: coordinator.config.agents.first { $0.id == attempt.agent }?.name ?? attempt.agent)
                    }
                } header: {
                    header(entry)
                }
            }
        }
        .formStyle(.grouped)
        .navigationTitle(coordinator.config.display(meeting.title))
        .task(id: coordinator.meeting?.id) {
            guard let id = UUID(uuidString: meeting.id), let saved = try? MeetingArchive.standard.recording(id) else { return }
            recording = saved
            let lines = (try? await MeetingArchive.standard.transcript(id)) ?? []
            transcript = lines.map(\.formatted).joined(separator: "\n")
            expanded = meeting.requests.isEmpty
        }
    }

    private func header(_ entry: MeetingHistory.Entry) -> some View {
        let (title, detail) = entry.request.heading
        let visible = coordinator.config.privateMode ? nil : detail
        return HStack(alignment: .firstTextBaseline) {
            Text("\(Text(title).fontWeight(.semibold))\(visible.map { " · \($0)" } ?? "")")
                .frame(maxWidth: .infinity, alignment: .leading)
            Text(entry.at.formatted(date: .omitted, time: .shortened)).foregroundStyle(.secondary).monospacedDigit()
        }
    }
}

private struct AttemptRow: View {
    let attempt: HistoryEvent.Attempt
    let privateMode: Bool
    let name: String

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: SettingsRow.spacing) {
                ProviderIcon(id: attempt.agent, size: SettingsRow.iconWidth)
                Text(name).fontWeight(.semibold)
                Spacer()
                Text(status).font(.caption).foregroundStyle(.secondary).monospacedDigit()
            }
            content
        }
    }

    private var status: String {
        if attempt.outcome == .stopped { return "Stopped" }
        let seconds = attempt.firstWordsSeconds ?? attempt.seconds
        return Duration.seconds(seconds).responseTime
    }

    @ViewBuilder private var content: some View {
        let suggestion = Suggestion(attempt.text)
        if privateMode {
            if attempt.outcome == .failed {
                Text(PrivateText(attempt.error ?? "Failed").masked).foregroundStyle(.red)
            } else if attempt.outcome != .stopped {
                MaskedText(text: attempt.text)
            }
        } else if attempt.outcome == .failed {
            Text(attempt.error ?? "Failed").foregroundStyle(.red)
        } else if !suggestion.say.isEmpty {
            MarkdownText(markdown: suggestion.say)
            if let note = suggestion.note {
                Label(note, systemImage: "lightbulb").foregroundStyle(.secondary)
            }
        }
    }
}
