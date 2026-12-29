import Foundation
import Testing

@testable import HexpertCore

struct MonitorEngineTests {
    let start = Date(timeIntervalSince1970: 1_800_000_000)
    let window = ComputerWindow(id: 91, pid: 700, bundleID: "com.example.agents", app: "Agents", title: "Agents")
    let working = WindowContent(tree: "- [0] AXWindow \"Agents\"\n  - [1] AXButton (Release flow, Working)")

    func watch(minutes: Int = 5) throws -> Monitor.Trigger {
        .window(try WindowWatch(.init(windowID: 91, item: "Release flow", sign: .disappears("Working"), minutes: minutes), in: window, showing: working))
    }

    func at(_ minutes: Double) -> Date { start.addingTimeInterval(minutes * 60) }

    @Test func `a change is told once, after a second look, and only when it holds`() throws {
        var engine = MonitorEngine()
        let id = try engine.add(watch(), title: "Done", task: nil, repeats: false, at: start).id
        #expect(engine.due(at: at(4.9)).isEmpty)
        #expect(engine.due(at: at(5)).map(\.id) == [id])
        let working = engine.observe(id, .window(.waiting, showing: ""), at: at(5))
        let blip = engine.observe(id, .window(.happened, showing: "a"), at: at(10))
        #expect(engine.due(at: at(10.2)).count == 1)
        let back = engine.observe(id, .window(.waiting, showing: ""), at: at(10.2))
        let first = engine.observe(id, .window(.happened, showing: "b"), at: at(15.2))
        #expect([working, blip, back, first] == [nil, nil, nil, nil])
        let news = engine.observe(id, .window(.happened, showing: "c"), at: at(15.4))
        #expect(news == .happened(showing: "c"))
        let last = engine.finish(id, .happened(showing: "c"), .told)
        #expect(last == nil)
        #expect(engine.monitors.isEmpty)
    }

    @Test func `a repeating watch waits for the work to start again before it tells again`() throws {
        var engine = MonitorEngine()
        let id = try engine.add(watch(minutes: 1), title: "Done", task: nil, repeats: true, at: start).id
        var told: [Int] = []
        for minute in 1...12 {
            let check: WindowWatch.Check = (4...6).contains(minute) || minute == 1 ? .waiting : .happened
            for second in [0, 0.2] {
                if let news = engine.observe(id, .window(check, showing: ""), at: at(Double(minute) + second)) {
                    told.append(minute)
                    _ = engine.finish(id, news, .told)
                }
            }
        }
        #expect(told == [2, 7])
        #expect(engine.monitors.count == 1)
    }

    @Test func `prompts are answered one after another until the work ends`() throws {
        func prompts() throws -> (MonitorEngine, Monitor.ID) {
            let action = try MonitorRequest.Action.watch([
                "window_id": 91, "title": "QA", "item": "Release flow", "while_shown": "Working", "until_shown": "Allow once", "task": "Allow Jira edits once",
            ])
            guard case .start(.window(let plan), let title, let task, let repeats) = action else { throw ToolError("Not a window watch") }
            var engine = MonitorEngine()
            let id = try engine.add(.window(WindowWatch(plan, in: window, showing: working)), title: title, task: task, repeats: repeats, at: start).id
            return (engine, id)
        }
        let asks = MonitorEngine.Observation.window(.happened, showing: "")
        func wake(_ engine: inout MonitorEngine, _ id: Monitor.ID, at minute: Double) -> MonitorEngine.News? {
            _ = engine.observe(id, asks, at: at(minute))
            return engine.observe(id, asks, at: at(minute + 0.2))
        }

        var (engine, id) = try prompts()
        // The second prompt came up before Hexpert ever saw the first one gone.
        for minute in [1.0, 2] {
            #expect(wake(&engine, id, at: minute) == .happened(showing: ""))
            #expect(engine.finish(id, .happened(showing: ""), .nothingYet) == nil)
        }
        for minute in 3...30 {
            _ = engine.observe(id, .window(.waiting, showing: ""), at: at(Double(minute)))
            #expect(wake(&engine, id, at: Double(minute) + 0.5) == .happened(showing: ""))
            #expect(engine.finish(id, .happened(showing: ""), .done) == nil)
        }
        for (outcome, left) in [(MonitorEngine.Outcome.nothingYet, 1), (.done, 0)] {
            #expect(engine.observe(id, .window(.ended, showing: "a"), at: at(40)) == nil)
            #expect(engine.observe(id, .window(.ended, showing: "b"), at: at(40.2)) == .finished(showing: "b"))
            #expect(engine.finish(id, .finished(showing: "b"), outcome) == nil)
            #expect(engine.monitors.count == left)
        }

        (engine, id) = try prompts()
        #expect(wake(&engine, id, at: 1) != nil)
        _ = engine.finish(id, .happened(showing: ""), .stopped)
        #expect(wake(&engine, id, at: 2) == nil)
        _ = engine.observe(id, .window(.waiting, showing: ""), at: at(3))
        #expect(wake(&engine, id, at: 4) != nil)

        (engine, id) = try prompts()
        var ignored: [MonitorEngine.News?] = []
        var gaps: [Date] = []
        for _ in 1...10 {
            let looks = (0..<2).map { _ in engine.observe(id, asks, at: start) }
            #expect(looks == [nil, .happened(showing: "")])
            gaps.append(try #require(engine.monitors.first).nextCheck)
            ignored.append(engine.finish(id, .happened(showing: ""), .told))
        }
        #expect(gaps == gaps.sorted() && gaps[9] > at(60))
        #expect(ignored == Array(repeating: nil, count: 9) + [.gaveUp])
    }

    @Test func `a watch says once that it lost sight, and stops when the window closes or the assistant keeps finding it unfinished`() throws {
        var engine = MonitorEngine()
        let id = try engine.add(watch(minutes: 10), title: "Done", task: nil, repeats: false, at: start).id
        let news = (1...8).map { engine.observe(id, .window(.outOfView, showing: ""), at: at(Double($0) * 10)) }
        #expect(news == [nil, nil, .lost, nil, nil, nil, nil, nil])
        _ = engine.finish(id, .lost, .told)
        #expect(engine.monitors.count == 1)

        let early = (1...10).map { _ in engine.finish(id, .happened(showing: ""), .nothingYet) }
        #expect(early == Array(repeating: nil, count: 9) + [.gaveUp])
        #expect(engine.monitors.isEmpty)

        let other = try engine.add(watch(), title: "Done", task: nil, repeats: true, at: start).id
        #expect(engine.observe(other, .closed, at: at(5)) == .closed)
        _ = engine.finish(other, .closed, .told)
        #expect(engine.monitors.isEmpty)
    }

    @Test func `opening Hexpert checks every watch right away and drops what went stale while it was closed`() throws {
        var saved = MonitorEngine()
        let watched = try saved.add(watch(minutes: 60), title: "Thread", task: nil, repeats: false, at: start).id
        let reminder = try saved.add(.schedule(.once(at(30))), title: "Call Ana", task: "Remind me", repeats: false, at: start).id
        let inbox = try saved.add(.schedule(.every(minutes: 600)), title: "Inbox", task: "Check it", repeats: true, at: start).id

        var soon = MonitorEngine(saved.monitors)
        let kept = soon.relaunch(at: at(10))
        #expect(kept.isEmpty)
        #expect(soon.due(at: at(10)).map(\.id) == [watched])

        var later = MonitorEngine(saved.monitors)
        let stillFresh = later.relaunch(at: at(120))
        #expect(stillFresh.isEmpty)
        #expect(Set(later.due(at: at(120)).map(\.id)) == [watched, reminder])
        let late = later.observe(reminder, .due, at: at(120))
        #expect(late == .missed)
        _ = later.finish(reminder, .missed, .told)
        #expect(later.monitors.map(\.id) == [watched, inbox])

        var nextWeek = MonitorEngine(saved.monitors)
        let outdated = nextWeek.relaunch(at: at(7 * 1_440))
        #expect(outdated.map(\.id) == [watched, reminder])
        #expect(nextWeek.monitors.map(\.id) == [inbox])
    }

    @Test func `schedules keep their pace, skip a missed time and end after one run or repeated failures`() throws {
        var calendar = Calendar(identifier: .gregorian)
        calendar.timeZone = try #require(TimeZone(identifier: "America/Sao_Paulo"))
        func date(_ day: Int, _ hour: Int, _ minute: Int = 0) throws -> Date {
            try #require(calendar.date(from: DateComponents(year: 2026, month: 12, day: day, hour: hour, minute: minute)))
        }
        // 23 December 2026 is a Wednesday.
        let weekdays = MonitorSchedule.daily(hour: 9, minute: 0, weekdays: [2, 3, 4, 5, 6])
        #expect(try weekdays.next(after: date(23, 8), in: calendar) == date(23, 9))
        #expect(try weekdays.next(after: date(25, 9), in: calendar) == date(28, 9))
        #expect(try weekdays.isMissed(due: date(23, 9), at: date(23, 9, 5)) == false)
        #expect(try weekdays.isMissed(due: date(23, 9), at: date(23, 18)))
        let friday = try MonitorRequest.Action.schedule(
            ["title": "Report", "task": "Send it", "time": "17:30", "days": ["friday"]], at: date(23, 8), calendar: calendar)
        #expect(try friday == .start(.schedule(.once(date(25, 17, 30))), title: "Report", task: "Send it", repeats: false))

        var engine = MonitorEngine()
        let often = try engine.add(.schedule(.every(minutes: 5)), title: "Inbox", task: "Check it", repeats: true, at: start).id
        let once = try engine.add(.schedule(.once(at(20))), title: "Call Ana", task: "Remind me", repeats: false, at: start).id
        let late = engine.observe(often, .due, at: at(60))
        #expect(late == .due)
        #expect(engine.monitors.first?.nextCheck == at(65))
        let overdue = engine.observe(once, .due, at: at(60))
        #expect(overdue == .due)
        #expect(engine.monitors.count == 2)
        _ = engine.finish(once, .due, .told)
        let failures = (1...3).map { _ in engine.finish(often, .due, .failed) }
        #expect(failures == [nil, nil, .gaveUp])
        #expect(engine.monitors.isEmpty)
    }

    @Test func `a paused monitor stays quiet until it's resumed or asked to run`() throws {
        var engine = MonitorEngine()
        let watched = try engine.add(watch(), title: "Thread", task: nil, repeats: false, at: start).id
        let inbox = try engine.add(.schedule(.every(minutes: 30)), title: "Inbox", task: "Check it", repeats: true, at: start).id
        let call = try engine.add(.schedule(.once(at(20))), title: "Call Ana", task: "Remind me", repeats: false, at: start).id
        for id in [watched, inbox, call] { engine.setPaused(true, id, at: at(1)) }
        let outdated = engine.relaunch(at: at(3_000))
        #expect(outdated.isEmpty)
        #expect(engine.due(at: at(3_000)).isEmpty)

        for id in [watched, inbox, call] { engine.setPaused(false, id, at: at(3_000)) }
        #expect(engine.monitors.map(\.isPaused) == [false, false, true])
        #expect(engine.monitors.map { $0.isOverdue(at: at(3_000)) } == [false, false, true])
        #expect(engine.due(at: at(3_000)).map(\.id) == [watched])
        #expect(engine.monitors[1].nextCheck == at(3_030))

        engine.runNow(call)
        #expect(engine.due(at: at(3_001)).map(\.id).contains(call))
        let news = engine.observe(call, .due, at: at(3_001))
        #expect(news == .due)
        #expect(!engine.due(at: at(3_001)).map(\.id).contains(call))
        _ = engine.finish(call, .due, .done)
        #expect(engine.monitors.map(\.id) == [watched, inbox])

        for (outcome, result) in [(MonitorEngine.Outcome.done, Monitor.Result.succeeded), (.failed, .failed), (.stopped, .stopped), (.nothingYet, .succeeded), (.told, nil)]
            as [(MonitorEngine.Outcome, Monitor.Result?)]
        {
            _ = engine.finish(inbox, .due, outcome)
            #expect(engine.monitors[1].lastResult == result)
        }
    }

    @Test func `monitors saved before pausing existed still load`() throws {
        let url = FileManager.default.temporaryDirectory.appending(path: "monitors-\(UUID().uuidString).json")
        defer { try? FileManager.default.removeItem(at: url) }
        let saved = #"[{"id":"m1","title":"Inbox","trigger":{"schedule":{"_0":{"every":{"minutes":30}}}},"task":"Check it","repeats":true,"nextCheck":0,"confirming":false,"armed":true,"minutesLost":0,"saidLost":false,"misses":0}]"#
        try Data(saved.utf8).write(to: url)
        let monitor = try #require(try MonitorStore(url: url).load().first)
        #expect(!monitor.isPaused)
        #expect(monitor.lastResult == nil)
    }

    @Test func `the assistant's calls reach the engine and survive a restart`() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "monitor-\(UUID().uuidString.prefix(8))")
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: folder) }
        let config = ConfigStore(url: folder.appending(path: "config.json"))
        let store = MonitorStore(url: folder.appending(path: "support/monitors.json"))
        let listener = try ApprovalListener(path: folder.appending(path: "s").path, monitor: { [working, window, start] request in
            guard case .start(let trigger, let title, let task, let repeats) = request.action else { return "\(request.action) \(request.monitorRequest)" }
            var engine = MonitorEngine(try store.load())
            let checked: Monitor.Trigger = switch trigger {
            case .window(let plan): .window(try WindowWatch(plan, in: window, showing: working))
            case .schedule(let schedule): .schedule(schedule)
            }
            let added = try engine.add(checked, title: title, task: task, repeats: repeats, at: start)
            try store.save(engine.monitors)
            return added.id
        }) { _ in false }
        defer { listener.stop() }
        let server = ActionsMCP(version: "1", approver: SocketApprover(path: listener.path), store: config)

        let watched: JSONValue = [
            "window_id": 91, "title": "Release flow finishes", "item": "Release flow", "while_shown": "Working", "every_minutes": 5, "request": "r1",
        ]
        #expect(try await server.call("watch_window", arguments: watched) == "m1")
        #expect(try await server.call("schedule_task", arguments: ["title": "Inbox", "task": "Check it", "every_minutes": 30, "request": "r1"]) == "m2")
        #expect(try await server.call("watch_window", arguments: watched) == "m3")
        #expect(try store.load().map(\.id) == ["m2", "m3"])
        #expect(try store.load().map(\.nextCheck) == [at(30), at(5)])
        #expect(try await server.call("stop_monitor", arguments: ["id": "m2", "request": "r2"]) == "stop(id: Optional(\"m2\")) r2")
        for invalid: JSONValue in [
            ["window_id": 91, "title": "Both", "while_shown": "a", "until_shown": "b"], ["window_id": 91, "title": "Fast", "while_shown": "a", "every_minutes": 0],
        ] {
            await #expect(throws: ToolError.self) { try await server.call("watch_window", arguments: invalid) }
        }

        #expect(!server.tools.contains { $0["name"] == "watch_window" })
        #expect(server.tools.contains { $0["name"] == "schedule_task" })
        var enabled = try config.load()
        enabled.computerUse.enabled = true
        enabled.computerUse.autonomy = .autonomous
        try config.save(enabled)
        #expect(server.tools.contains { $0["name"] == "watch_window" })
    }

    @Test func `reporting on a watch can't use tools`() {
        var conversation = AssistantConversation()
        let report = conversation.begin(UUID(), agent: "codex", usesTools: false)
        conversation.start(report.id)
        let authorized = conversation.authorizeTool(report.toolID)
        #expect(!authorized)
    }
}
