import AppKit
import HexpertCore
import OSLog
import Observation

/// Runs the monitor engine: one sweep reads what's due on this Mac, and only news reaches the assistant.
@Observable final class MonitorRunner {
    private var engine = MonitorEngine()
    var monitors: [Monitor] { engine.monitors }
    var active: [Monitor] { monitors.filter { !$0.isPaused } }

    private var telling: Monitor.ID?

    @ObservationIgnored var settings: () -> ComputerUseSettings = { .init() }
    /// Returns once news wouldn't interrupt anything.
    @ObservationIgnored var waitUntilQuiet: () async -> Void = {}
    @ObservationIgnored var wake: (Monitor, MonitorEngine.News) async -> MonitorEngine.Outcome = { _, _ in .failed }
    /// Tells the user what was dropped because Hexpert was closed for too long.
    @ObservationIgnored var tellOutdated: ([Monitor]) -> Void = { _ in }
    @ObservationIgnored private let store = ConfigFile.monitors
    @ObservationIgnored private let logger = Logger(subsystem: "dev.donnes.hexpert", category: "monitor")
    @ObservationIgnored private var sweep: Task<Void, Never>?
    @ObservationIgnored private var unsaved: Set<Monitor.ID> = []

    func resume() {
        do { engine = MonitorEngine(try store.load()) }
        catch { return logger.error("Couldn't load monitors: \(error.localizedDescription, privacy: .public)") }
        let outdated = engine.relaunch(at: .now)
        if !outdated.isEmpty {
            save()
            tellOutdated(outdated)
        }
        run()
    }

    func start(_ trigger: MonitorRequest.Trigger, title: String, task: String?, repeats: Bool, saves: Bool) async throws -> Monitor {
        let checked: Monitor.Trigger
        switch trigger {
        case .schedule(let schedule): checked = .schedule(schedule)
        case .window(let plan):
            guard let window = try await ComputerAccess.windows(for: settings(), screenshot: false).first(where: { $0.id == plan.windowID }) else {
                throw HexEngineError(message: "Window \(plan.windowID) isn't open, or Hexpert may not use its app.")
            }
            guard await ComputerAccess.focusBlock(window.pid) != .password else { throw DesktopBlock.password }
            checked = .window(try WindowWatch(plan, in: window, showing: await WindowContent.read(window, helper: ComputerAccess.helper)))
        }
        try Task.checkCancellation()
        let monitor = try engine.add(checked, title: title, task: task, repeats: repeats, at: .now)
        if saves { unsaved.remove(monitor.id) } else { unsaved.insert(monitor.id) }
        save()
        run()
        return monitor
    }

    func setPaused(_ paused: Bool, _ id: Monitor.ID) {
        guard !isDue(id) else { return }
        engine.setPaused(paused, id, at: .now)
        save()
    }

    func runNow(_ id: Monitor.ID) { engine.runNow(id) }

    /// Asked for from Settings, or its news is with the assistant or waits for a quiet moment.
    func isDue(_ id: Monitor.ID) -> Bool { engine.isRequested(id) || telling == id }

    @discardableResult func stop(_ id: Monitor.ID) -> Monitor? {
        defer { save() }
        return engine.remove(id)
    }

    /// Ends the checks but keeps the monitors for the next launch.
    func shutdown() { sweep?.cancel() }

    private func save() {
        do { try store.save(engine.monitors.filter { !unsaved.contains($0.id) }) }
        catch { logger.error("Couldn't save monitors: \(error.localizedDescription, privacy: .public)") }
    }

    private func run() {
        guard sweep == nil, !engine.monitors.isEmpty else { return }
        sweep = Task {
            while !engine.monitors.isEmpty {
                for monitor in engine.due(at: .now) {
                    await check(monitor)
                    if Task.isCancelled { return }
                }
                do { try await Task.sleep(for: .seconds(5)) } catch { return }
            }
            sweep = nil
        }
    }

    private func check(_ monitor: Monitor) async {
        let observation = await observe(monitor)
        guard engine.monitors.first(where: { $0.id == monitor.id })?.isPaused == monitor.isPaused else { return }
        let news = engine.observe(monitor.id, observation, at: .now)
        save()
        guard let news else { return }
        telling = monitor.id
        defer { telling = nil }
        await waitUntilQuiet()
        guard !Task.isCancelled, engine.monitors.contains(where: { $0.id == monitor.id }) else { return }
        let outcome = await wake(monitor, news)
        guard !Task.isCancelled else { return }
        let last = engine.finish(monitor.id, news, outcome)
        save()
        if let last { _ = await wake(monitor, last) }
    }

    private func observe(_ monitor: Monitor) async -> MonitorEngine.Observation {
        guard case .window(let watch) = monitor.trigger else { return .due }
        guard settings().allows(watch.window.bundleID) else { return .blocked }
        guard let window = ComputerAccess.latest(watch.window) else { return .closed }
        guard await ComputerAccess.focusBlock(window.pid) != .password,
            let content = try? await WindowContent.read(window, helper: ComputerAccess.helper)
        else {
            logger.info("Checked \(monitor.id, privacy: .public): unreadable")
            return .window(.outOfView, showing: "")
        }
        let check = watch.check(content, in: window)
        logger.info("Checked \(monitor.id, privacy: .public): \(String(describing: check), privacy: .public)")
        return .window(check, showing: content.tree)
    }
}
