import Foundation

/// Something Hexpert keeps doing after the assistant's turn ends: watching a window, or running a task on a schedule.
package struct Monitor: Codable, Sendable, Equatable, Identifiable {
    package enum Trigger: Codable, Sendable, Equatable {
        case window(WindowWatch)
        case schedule(MonitorSchedule)
    }

    package enum Result: String, Codable, Sendable {
        case succeeded, failed, stopped
    }

    package let id: String
    package let title: String
    package let trigger: Trigger
    /// What the user asked to have done each time. Without one, Hexpert only tells them.
    package let task: String?
    package let repeats: Bool
    package fileprivate(set) var nextCheck: Date
    /// Saw the change once, and looks again before saying so.
    fileprivate var confirming = false
    /// Off after telling about a change, until the window goes back to how it was.
    fileprivate var armed = true
    fileprivate var minutesLost = 0
    fileprivate var saidLost = false
    /// Wakes in a row that failed or came too early.
    fileprivate var misses = 0
    fileprivate var pausedAt: Date?
    package fileprivate(set) var lastResult: Result?

    package var isPaused: Bool { pausedAt != nil }

    /// A one-time task whose moment went by while it was paused.
    package func isOverdue(at now: Date) -> Bool {
        if isPaused, case .schedule(.once(let time)) = trigger { time <= now } else { false }
    }
}

package enum MonitorSchedule: Codable, Sendable, Equatable {
    case every(minutes: Int)
    case once(Date)
    /// Weekdays count from 1 for Sunday, as in `Calendar`. None means every day.
    case daily(hour: Int, minute: Int, weekdays: [Int])

    package static let minuteRange = 1...10_080
    private static let dailyGrace: TimeInterval = 600
    private static let onceGrace: TimeInterval = 3_600

    package func next(after date: Date, in calendar: Calendar = .current) -> Date? {
        switch self {
        case .every(let minutes): return date.addingTimeInterval(TimeInterval(minutes * 60))
        case .once(let time): return time > date ? time : nil
        case .daily(let hour, let minute, let weekdays):
            let times = (weekdays.isEmpty ? [nil] : weekdays.map(Optional.some)).compactMap { weekday in
                calendar.nextDate(after: date, matching: DateComponents(hour: hour, minute: minute, weekday: weekday), matchingPolicy: .nextTime)
            }
            return times.min()
        }
    }

    /// A morning summary makes no sense in the evening, so work whose time passed while the Mac slept or Hexpert was closed doesn't run.
    func isMissed(due: Date, at now: Date) -> Bool {
        switch self {
        case .every: false
        case .daily: now.timeIntervalSince(due) > Self.dailyGrace
        case .once: now.timeIntervalSince(due) > Self.onceGrace
        }
    }
}

/// Decides when each monitor is checked and what is worth telling. It keeps no clock and reads nothing itself.
package struct MonitorEngine: Sendable {
    package enum Observation: Equatable {
        case due
        case window(WindowWatch.Check, showing: String)
        case closed, blocked
    }

    package enum News: Equatable {
        case due
        case happened(showing: String)
        /// The work a prompt watch belongs to is over.
        case finished(showing: String)
        case lost, missed, closed, blocked, gaveUp

        fileprivate var ends: Bool { [.missed, .closed, .blocked, .gaveUp].contains(self) }
    }

    package enum Outcome {
        /// The assistant did it.
        case done
        /// Hexpert only told the user, or the assistant is asking them something.
        case told
        case nothingYet, failed, stopped
    }

    private static let maxMonitors = 20
    /// Agents drop their status for a moment between two steps.
    private static let confirmation: TimeInterval = 10
    /// How long a watched thing can be out of sight before the user hears about it, once.
    private static let patience = 30
    private static let earlyLimit = 10
    private static let failureLimit = 3
    /// A window unseen for this long has moved on, so whatever it shows now says nothing about what the user was waiting for.
    private static let staleAfter: TimeInterval = 86_400

    package private(set) var monitors: [Monitor]
    private var requested: Set<Monitor.ID> = []

    package init(_ monitors: [Monitor] = []) { self.monitors = monitors }

    /// Makes every watched window due right away after Hexpert was closed, and returns what it dropped because it was closed for too long.
    package mutating func relaunch(at now: Date) -> [Monitor] {
        let outdated = monitors.filter { monitor in
            guard !monitor.isPaused else { return false }
            return switch monitor.trigger {
            case .window: now.timeIntervalSince(monitor.nextCheck) > Self.staleAfter
            case .schedule(.once): now.timeIntervalSince(monitor.nextCheck) > Self.staleAfter
            case .schedule: false
            }
        }
        monitors.removeAll { monitor in outdated.contains { $0.id == monitor.id } }
        for index in monitors.indices {
            guard case .window = monitors[index].trigger else { continue }
            monitors[index].nextCheck = now
            monitors[index].confirming = false
        }
        return outdated
    }

    package func due(at now: Date) -> [Monitor] {
        monitors.filter { requested.contains($0.id) || !$0.isPaused && $0.nextCheck <= now }.sorted { $0.nextCheck < $1.nextCheck }
    }

    package mutating func add(_ trigger: Monitor.Trigger, title: String, task: String?, repeats: Bool, at now: Date) throws -> Monitor {
        let next: Date
        switch trigger {
        case .window(let watch):
            next = now.addingTimeInterval(TimeInterval(watch.plan.minutes * 60))
            monitors.removeAll { if case .window(let other) = $0.trigger { watch.replaces(other) } else { false } }
        case .schedule(let schedule):
            guard let time = schedule.next(after: now) else { throw ToolError("That time has already passed.") }
            next = time
        }
        guard monitors.count < Self.maxMonitors else { throw ToolError("Hexpert is already keeping up with \(monitors.count) things. Stop one first.") }
        let number = (monitors.compactMap { Int($0.id.dropFirst()) }.max() ?? 0) + 1
        let monitor = Monitor(id: "m\(number)", title: title, trigger: trigger, task: task, repeats: repeats, nextCheck: next)
        monitors.append(monitor)
        return monitor
    }

    @discardableResult package mutating func remove(_ id: Monitor.ID) -> Monitor? {
        requested.remove(id)
        return monitors.firstIndex { $0.id == id }.map { monitors.remove(at: $0) }
    }

    /// A one-time task whose moment has passed stays paused.
    package mutating func setPaused(_ paused: Bool, _ id: Monitor.ID, at now: Date) {
        guard let index = monitors.firstIndex(where: { $0.id == id }), monitors[index].isPaused != paused else { return }
        guard !paused else { return monitors[index].pausedAt = now }
        switch monitors[index].trigger {
        case .window: monitors[index].nextCheck = now
        case .schedule(let schedule):
            guard let next = schedule.next(after: now) else { return }
            monitors[index].nextCheck = next
        }
        monitors[index].confirming = false
        monitors[index].minutesLost = 0
        monitors[index].pausedAt = nil
    }

    /// Makes a monitor due right away, also while it's paused.
    package mutating func runNow(_ id: Monitor.ID) {
        if monitors.contains(where: { $0.id == id }) { requested.insert(id) }
    }

    package func isRequested(_ id: Monitor.ID) -> Bool { requested.contains(id) }

    /// Plans the next check and returns what to wake the assistant or tell the user about, if anything.
    package mutating func observe(_ id: Monitor.ID, _ observation: Observation, at now: Date) -> News? {
        guard let index = monitors.firstIndex(where: { $0.id == id }) else { return nil }
        let asked = requested.remove(id) != nil
        switch monitors[index].trigger {
        case .schedule(let schedule):
            let due = monitors[index].nextCheck
            // Until the run is over, a one-time task stays planned in case Hexpert quits halfway.
            monitors[index].nextCheck = schedule.next(after: now) ?? now.addingTimeInterval(600)
            guard !asked, schedule.isMissed(due: due, at: now) else { return .due }
            if case .once = schedule { return .missed }
            return nil
        case .window(let watch):
            monitors[index].nextCheck = now.addingTimeInterval(TimeInterval(watch.plan.minutes * 60))
            switch observation {
            case .due: return nil
            case .closed: return .closed
            case .blocked: return .blocked
            case .window(.waiting, _):
                if watch.plan.during != nil { monitors[index].misses = 0 }
                monitors[index].armed = true
                monitors[index].confirming = false
                monitors[index].minutesLost = 0
                return nil
            case .window(.outOfView, _):
                monitors[index].confirming = false
                monitors[index].minutesLost += watch.plan.minutes
                guard monitors[index].minutesLost >= Self.patience, !monitors[index].saidLost else { return nil }
                monitors[index].saidLost = true
                return .lost
            case .window(let check, let content):
                monitors[index].minutesLost = 0
                guard monitors[index].armed || check == .ended else { return nil }
                guard monitors[index].confirming else {
                    monitors[index].confirming = true
                    monitors[index].nextCheck = now.addingTimeInterval(Self.confirmation)
                    return nil
                }
                monitors[index].confirming = false
                if watch.plan.during != nil {
                    // The next prompt can be up before this one was seen gone, so it looks again soon, and ever later while one stays.
                    monitors[index].nextCheck = now.addingTimeInterval(Self.confirmation * Double(1 << min(monitors[index].misses, Self.earlyLimit)))
                }
                return check == .ended ? .finished(showing: content) : .happened(showing: content)
            }
        }
    }

    /// Records how a wake went. Returns `gaveUp` when the monitor ended because it kept failing.
    package mutating func finish(_ id: Monitor.ID, _ news: News, _ outcome: Outcome) -> News? {
        guard news != .lost, let index = monitors.firstIndex(where: { $0.id == id }) else { return nil }
        var isWindow: Bool { if case .window = monitors[index].trigger { true } else { false } }
        let answersPrompts = if case .window(let watch) = monitors[index].trigger { watch.plan.during != nil } else { false }
        let workEnded = if case .finished = news { outcome != .nothingYet } else { false }
        switch outcome {
        case .done, .told, .stopped: monitors[index].misses = answersPrompts ? monitors[index].misses + 1 : 0
        case .nothingYet: monitors[index].misses = isWindow ? monitors[index].misses + 1 : 0
        case .failed: monitors[index].misses += 1
        }
        switch outcome {
        case .done: monitors[index].lastResult = .succeeded
        case .nothingYet: if !isWindow { monitors[index].lastResult = .succeeded }
        case .told: monitors[index].lastResult = nil
        case .failed: monitors[index].lastResult = .failed
        case .stopped: monitors[index].lastResult = .stopped
        }
        let keepsWaiting = isWindow && outcome == .nothingYet
        if news.ends || workEnded || !monitors[index].repeats && !keepsWaiting {
            monitors.remove(at: index)
            return nil
        }
        if monitors[index].misses >= (outcome == .failed ? Self.failureLimit : Self.earlyLimit) {
            monitors.remove(at: index)
            return .gaveUp
        }
        if isWindow, !keepsWaiting, !answersPrompts || outcome == .stopped { monitors[index].armed = false }
        return nil
    }
}

extension Monitor {
    /// What to say when no provider writes the news.
    package func message(for news: MonitorEngine.News) -> String {
        switch (news, trigger) {
        case (.happened, .window(let watch)): "\(title): \(watch.change)."
        case (.finished, .window(let watch)): "\(title): \((watch.ending ?? watch).change)."
        case (.lost, .window(let watch)): "\(title): it hasn't been in view in \(watch.window.app) for a while. Hexpert keeps checking in case it comes back."
        case (.closed, .window(let watch)): "\(title): its \(watch.window.app) window was closed, so Hexpert stopped watching."
        case (.blocked, .window(let watch)): "\(title): Hexpert may no longer use \(watch.window.app), so it stopped watching."
        case (.missed, _): "\(title): the time for this passed while Hexpert was closed or your Mac was asleep, so it didn't run."
        case (.gaveUp, _): "\(title): Hexpert stopped, because it didn't work several times in a row."
        default: "\(title): it's time."
        }
    }

    package var symbol: String { if case .window = trigger { "eye" } else { "clock" } }

    package func summary(in calendar: Calendar = .current) -> String {
        let when = switch trigger {
        case .window(let watch): "watching \(watch.window.displayName) every \(watch.plan.minutes) min"
        case .schedule(.every(let minutes)): "every \(minutes) min"
        case .schedule(.once): "once"
        case .schedule(.daily(let hour, let minute, let weekdays)):
            String(format: "%02d:%02d ", hour, minute) + (weekdays.isEmpty ? "every day" : weekdays.map { calendar.weekdaySymbols[$0 - 1] }.joined(separator: ", "))
        }
        let next = isPaused ? "paused" : "next \(nextCheck.formatted(date: .abbreviated, time: .shortened))"
        return "\(id): \(title) (\(when), \(next))"
    }
}

/// What the assistant asks the engine to do.
package struct MonitorRequest: Codable, Sendable, Equatable {
    package enum Trigger: Codable, Sendable, Equatable {
        case window(WindowWatch.Plan)
        case schedule(MonitorSchedule)
    }

    package enum Action: Codable, Sendable, Equatable {
        case start(Trigger, title: String, task: String?, repeats: Bool)
        case list
        case stop(id: String?)
    }

    package let action: Action
    package let monitorRequest: String
}

extension MonitorRequest.Action {
    static let days = ["sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"]

    static func watch(_ arguments: JSONValue) throws -> Self {
        guard let id = number(arguments, "window_id"), let windowID = UInt32(exactly: id) else { throw ToolError("Pass window_id.") }
        let (working, task) = (text(arguments, "while_shown"), text(arguments, "task"))
        let sign: WindowWatch.Sign
        var during: String?
        switch (working, text(arguments, "until_shown")) {
        case (let text?, nil): sign = .disappears(text)
        case (nil, let text?): sign = .appears(text)
        case (let text?, let prompt?):
            guard task != nil else { throw ToolError("Pass task with while_shown and until_shown.") }
            sign = .appears(prompt)
            during = text
        case (nil, nil): throw ToolError("Pass either while_shown or until_shown.")
        }
        let plan = WindowWatch.Plan(
            windowID: windowID, item: text(arguments, "item"), sign: sign, minutes: try minutes(arguments, "every_minutes") ?? 1, during: during)
        return .start(.window(plan), title: try title(arguments), task: task, repeats: during != nil || arguments["keep_watching"]?.boolValue == true)
    }

    static func schedule(_ arguments: JSONValue, at now: Date = .now, calendar: Calendar = .current) throws -> Self {
        guard let task = text(arguments, "task") else { throw ToolError("Pass task.") }
        let schedule: MonitorSchedule
        switch (try minutes(arguments, "in_minutes"), try minutes(arguments, "every_minutes"), text(arguments, "time")) {
        case (let minutes?, nil, nil): schedule = .once(now.addingTimeInterval(TimeInterval(minutes * 60)))
        case (nil, let minutes?, nil): schedule = .every(minutes: minutes)
        case (nil, nil, let time?):
            guard let match = time.wholeMatch(of: /(\d{1,2}):(\d{2})/), let hour = Int(match.1), let minute = Int(match.2), hour < 24, minute < 60
            else { throw ToolError("Pass time as HH:MM in 24-hour time.") }
            let weekdays = try (arguments["days"]?.arrayValue ?? []).map { day in
                guard let index = days.firstIndex(of: day.stringValue?.lowercased() ?? "") else { throw ToolError("Pass days as names such as monday.") }
                return index + 1
            }
            let daily = MonitorSchedule.daily(hour: hour, minute: minute, weekdays: weekdays)
            schedule = arguments["repeats"]?.boolValue == true ? daily : daily.next(after: now, in: calendar).map(MonitorSchedule.once) ?? daily
        default: throw ToolError("Pass one of in_minutes, every_minutes or time.")
        }
        let repeats = if case .once = schedule { false } else { true }
        return .start(.schedule(schedule), title: try title(arguments), task: task, repeats: repeats)
    }

    static func text(_ arguments: JSONValue, _ key: String) -> String? {
        let value = arguments[key]?.stringValue?.split(whereSeparator: \.isWhitespace).joined(separator: " ") ?? ""
        return value.isEmpty ? nil : value
    }

    private static func title(_ arguments: JSONValue) throws -> String {
        guard let title = text(arguments, "title") else { throw ToolError("Pass title.") }
        return String(title.prefix(80))
    }

    private static func number(_ arguments: JSONValue, _ key: String) -> Double? {
        if case .number(let value) = arguments[key] { value } else { nil }
    }

    private static func minutes(_ arguments: JSONValue, _ key: String) throws -> Int? {
        guard let value = number(arguments, key) else { return nil }
        guard let minutes = Int(exactly: value.rounded()), MonitorSchedule.minuteRange.contains(minutes) else {
            throw ToolError("Pass \(key) between \(MonitorSchedule.minuteRange.lowerBound) and \(MonitorSchedule.minuteRange.upperBound).")
        }
        return minutes
    }
}

/// Monitors kept on this Mac, so they continue after Hexpert restarts.
package struct MonitorStore: Sendable {
    private let url: URL

    package init(url: URL) { self.url = url }

    package func load() throws -> [Monitor] {
        guard FileManager.default.fileExists(atPath: url.path) else { return [] }
        return try JSONDecoder().decode([Monitor].self, from: Data(contentsOf: url))
    }

    package func save(_ monitors: [Monitor]) throws {
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try JSONEncoder().encode(monitors).write(to: url, options: .atomic)
    }
}
