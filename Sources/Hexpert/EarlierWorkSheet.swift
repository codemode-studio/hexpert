import HexpertCore
import SwiftUI

/// What the assistant is told about earlier requests, newest first, with a way to delete any of it.
struct EarlierWorkSheet: View {
    let coordinator: Coordinator

    @Environment(\.dismiss) private var dismiss
    @State private var requests: [MeetingHistory.Entry]?
    @State private var confirming = false
    @State private var issue: String?

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("Earlier Work").font(.title3.weight(.semibold))
            if let requests, requests.isEmpty {
                ContentUnavailableView("No Earlier Work", systemImage: "clock.arrow.circlepath")
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                Form {
                    ForEach(days, id: \.date) { day in
                        Section(day.date.formatted(date: .complete, time: .omitted)) {
                            ForEach(day.requests) { row($0) }
                        }
                    }
                }
                .formStyle(.grouped)
                .scrollContentBackground(.hidden)
            }
            if let issue {
                Label(issue, systemImage: "exclamationmark.triangle").foregroundStyle(.orange)
            }
            HStack {
                Button("Erase All", role: .destructive) { confirming = true }
                    .buttonStyle(.glass)
                    .disabled(requests?.isEmpty != false)
                Spacer()
                Button("Done") { dismiss() }
                    .buttonStyle(.glassProminent)
                    .keyboardShortcut(.defaultAction)
            }
        }
        .padding(20)
        .frame(width: 600, height: 560)
        .background(SheetSharing(hidden: coordinator.config.hideFromSharing))
        .task { requests = await coordinator.sharedEarlierWork() }
        .onDisappear { coordinator.refreshAfterErasing() }
        .alert("Erase all earlier work?", isPresented: $confirming) {
            Button("Erase All", role: .destructive) { erase(nil) }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("This deletes every assistant request and reply from History. Meetings stay.")
        }
    }

    private var days: [(date: Date, requests: [MeetingHistory.Entry])] {
        Dictionary(grouping: requests ?? []) { Calendar.current.startOfDay(for: $0.at) }
            .map { (date: $0.key, requests: $0.value.reversed()) }
            .sorted { $0.date > $1.date }
    }

    private func row(_ entry: MeetingHistory.Entry) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text(entry.at.formatted(date: .omitted, time: .shortened))
                .font(.caption).monospacedDigit().foregroundStyle(.secondary)
                .frame(width: 56, alignment: .leading)
            VStack(alignment: .leading, spacing: 4) {
                Text(coordinator.config.display(entry.request.heading.detail ?? "")).lineLimit(3)
                Text(coordinator.config.display(result(of: entry))).font(.callout).foregroundStyle(.secondary).lineLimit(4)
            }
            .textSelection(.enabled)
            .frame(maxWidth: .infinity, alignment: .leading)
            Button("Erase", systemImage: "trash") { erase(entry.id) }
                .labelStyle(.iconOnly)
                .buttonStyle(.borderless)
        }
    }

    private func result(of entry: MeetingHistory.Entry) -> String {
        guard let attempt = entry.result else { return "No result" }
        return switch attempt.outcome {
        case .failed: attempt.error ?? "Failed"
        case .stopped: "Stopped"
        case .answered, .abstained: Suggestion(attempt.text).say
        }
    }

    private func erase(_ id: UUID?) {
        do {
            try coordinator.eraseEarlierWork(id)
            issue = nil
        } catch {
            issue = "Couldn't erase it. \(error.localizedDescription)"
        }
        Task { requests = await coordinator.sharedEarlierWork() }
    }
}
