import Foundation

@MainActor package final class WindowChanges {
    private var waiting: Task<Void, Never>?
    private(set) var revision: UInt64 = 0

    package var onWait: (() -> Void)?
    package var scrollPosition: ((CGRect, _ vertical: Bool) async -> Double?)?

    package init() {}

    package func signal() {
        revision &+= 1
        waiting?.cancel()
    }

    func wait(after previous: UInt64, timeout: Duration) async throws {
        try Task.checkCancellation()
        onWait?()
        guard revision == previous else { return }
        let timer = Task<Void, Never> { try? await Task.sleep(for: timeout) }
        waiting = timer
        await withTaskCancellationHandler { await timer.value } onCancel: { timer.cancel() }
        waiting = nil
        try Task.checkCancellation()
    }
}

@MainActor package final class ClickPreparation {
    package let window: ComputerWindow
    private let settings: ComputerUseSettings
    private let hideFromSharing: Bool
    private let driver: any WindowDriver
    private let started = ContinuousClock.now
    private var startup: Task<Void, Error>?

    package convenience init?(
        window: ComputerWindow, settings: ComputerUseSettings, hideFromSharing: Bool, executable: URL,
        authorized: @escaping @MainActor () async -> Bool
    ) {
        self.init(window: window, settings: settings, hideFromSharing: hideFromSharing, driver: CuaDriver(executable: executable), authorized: authorized)
    }

    init?(
        window: ComputerWindow, settings: ComputerUseSettings, hideFromSharing: Bool, driver: any WindowDriver,
        authorized: @escaping @MainActor () async -> Bool
    ) {
        guard settings.allows(window.bundleID), settings.allowInteraction else { return nil }
        self.window = window
        self.settings = settings
        self.hideFromSharing = hideFromSharing
        self.driver = driver
        startup = Task {
            try Task.checkCancellation()
            let autonomous = settings.autonomy == .autonomous
            try await driver.start(window: window, inputs: autonomous ? ["click"] : [],
                showCursor: autonomous && settings.showCursor && !hideFromSharing)
            guard await authorized(), !Task.isCancelled else {
                driver.stop()
                throw CancellationError()
            }
            var arguments = window.target
            arguments["include_screenshot"] = false
            arguments["max_elements"] = 1
            do {
                _ = try await driver.call("get_window_state", arguments: arguments)
            } catch {
                driver.stop()
                throw error
            }
        }
    }

    func take(for window: ComputerWindow, settings: ComputerUseSettings, hideFromSharing: Bool) async -> (any WindowDriver)? {
        guard let startup, ContinuousClock.now - started < .seconds(45), self.window == window, self.settings == settings, self.hideFromSharing == hideFromSharing else {
            cancel()
            return nil
        }
        let result = await withTaskCancellationHandler {
            await startup.result
        } onCancel: {
            startup.cancel()
        }
        guard self.startup != nil, !Task.isCancelled, case .success = result, driver.isRunning else {
            cancel()
            return nil
        }
        self.startup = nil
        return driver
    }

    package func cancel() {
        guard let startup else { return }
        startup.cancel()
        self.startup = nil
        driver.stop()
    }
}
