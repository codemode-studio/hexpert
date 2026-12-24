import HexpertCore
import SwiftUI

/// What Hexpert keeps doing. Monitors start and change only by asking for it.
struct MonitorsPage: View {
    let coordinator: Coordinator

    var body: some View {
        let monitors = coordinator.monitor.monitors
        if monitors.isEmpty {
            ContentUnavailableView(
                "Nothing is being watched or scheduled", systemImage: "eye",
                description: Text("Ask Hexpert, like “Tell me when this build finishes” or “Every weekday at 9, summarize my inbox”."))
        } else {
            TimelineView(.periodic(from: .now, by: 10)) { timeline in
                Form {
                    Section {
                        ForEach(monitors) { MonitorRow(coordinator: coordinator, monitor: $0, now: max(timeline.date, .now)) }
                    } footer: {
                        Text("Ask Hexpert to add or change one.")
                    }
                }
            }
        }
    }
}

private struct MonitorRow: View {
    let coordinator: Coordinator
    let monitor: Monitor
    let now: Date

    var body: some View {
        let title = coordinator.config.display(monitor.title)
        let about = coordinator.config.display(monitor.about)
        HStack(spacing: 12) {
            VStack(alignment: .leading, spacing: 4) {
                Text(title)
                Text(about).font(.callout).foregroundStyle(.secondary).lineLimit(2).help(about)
                HStack(spacing: 8) {
                    Text("\(monitor.rhythm) · \(next)")
                        .monospacedDigit()
                        .foregroundStyle(.secondary)
                    if let result = monitor.lastResult { ResultBadge(result: result) }
                }
                .font(.callout)
                .padding(.top, 2)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            Toggle(title, isOn: Binding(get: { !monitor.isPaused }, set: { coordinator.monitor.setPaused(!$0, monitor.id) }))
                .labelsHidden()
                .disabled(isDue || monitor.isOverdue(at: now))
            Menu("Actions for \(title)", systemImage: "ellipsis") {
                Button(monitor.isWatch ? "Check Now" : "Run Now", systemImage: "play") { coordinator.monitor.runNow(monitor.id) }
                    .disabled(isDue || monitor.isPaused && monitor.isWatch)
                Divider()
                Button("Delete", systemImage: "trash", role: .destructive) { coordinator.monitor.stop(monitor.id) }
            }
            .labelStyle(.iconOnly)
            .menuStyle(.borderlessButton)
            .menuIndicator(.hidden)
            .fixedSize()
        }
        .padding(.vertical, 4)
    }

    private var isDue: Bool { coordinator.monitor.isDue(monitor.id) }

    private var next: String {
        if isDue { return "Due now" }
        if monitor.isPaused { return monitor.isOverdue(at: now) ? "Time passed" : "Paused" }
        let minutes = max(1, Int((monitor.nextCheck.timeIntervalSince(now) / 60).rounded(.up)))
        let unit = minutes < 120 ? 1 : minutes < 2_880 ? 60 : 1_440
        return "Next \(monitor.isWatch ? "check" : "run") in \(Monitor.span((minutes + unit / 2) / unit * unit))"
    }
}

private struct ResultBadge: View {
    let result: Monitor.Result

    var body: some View {
        Text(title)
            .foregroundStyle(color)
            .padding(.horizontal, 6)
            .padding(.vertical, 1)
            .background(color.opacity(0.12), in: .rect(cornerRadius: 5))
    }

    private var title: String {
        switch result {
        case .succeeded: "Succeeded"
        case .failed: "Failed"
        case .stopped: "Stopped"
        }
    }

    private var color: Color {
        switch result {
        case .succeeded: .green
        case .failed: .orange
        case .stopped: .secondary
        }
    }
}

extension Monitor {
    fileprivate var isWatch: Bool { if case .window = trigger { true } else { false } }

    fileprivate var about: String {
        guard case .window(let watch) = trigger else { return task ?? "" }
        let sign = switch watch.plan.sign {
        case .disappears(let text): "When “\(text)” is no longer shown in \(watch.window.app)"
        case .appears(let text): "When “\(text)” is shown in \(watch.window.app)"
        }
        return [sign, task].compactMap(\.self).joined(separator: ": ")
    }

    fileprivate var rhythm: String {
        switch trigger {
        case .window(let watch): return "Every \(Self.span(watch.plan.minutes))"
        case .schedule(.every(let minutes)): return "Every \(Self.span(minutes))"
        case .schedule(.once(let time)): return time.formatted(date: .abbreviated, time: .shortened)
        case .schedule(.daily(let hour, let minute, let weekdays)):
            let calendar = Calendar.current
            let time = calendar.date(bySettingHour: hour, minute: minute, second: 0, of: .now)?.formatted(date: .omitted, time: .shortened) ?? ""
            let days = Set(weekdays)
            if days.isEmpty || days.count == 7 { return "Every day at \(time)" }
            if days == [2, 3, 4, 5, 6] { return "Weekdays at \(time)" }
            return "\(days.sorted().map { calendar.shortWeekdaySymbols[$0 - 1] }.joined(separator: ", ")) at \(time)"
        }
    }

    fileprivate static func span(_ minutes: Int) -> String {
        if minutes % 1_440 == 0 { return "\(minutes / 1_440) d" }
        if minutes % 60 == 0 { return "\(minutes / 60) h" }
        return "\(minutes) min"
    }
}
