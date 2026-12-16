import Foundation

package enum LocalClickOutcome: Sendable, Equatable {
    case clicked(label: String, windowName: String, source: String)
    case declined
    case notAllowed
    case noMatch
}

/// Runs a local Computer Use navigation click directly via `cua-driver` + `hexpert-decide`,
/// preserving allowed-app boundaries, password exclusion, and per-click user approval without calling a cloud provider.
@MainActor package enum LocalComputerAction {
    package static func click(
        window: ComputerWindow,
        query: String,
        settings: ComputerUseSettings,
        hideFromSharing: Bool,
        executable: URL,
        pick: (String, [DecisionControl]) async -> ControlPickResult,
        windows: () async throws -> [ComputerWindow],
        approve: (ApprovalRequest) async -> Bool,
        inputActive: (Bool) -> Void = { _ in }
    ) async throws -> LocalClickOutcome {
        try await click(
            window: window, query: query, settings: settings, hideFromSharing: hideFromSharing,
            driver: CuaDriver(executable: executable), pick: pick, windows: windows, approve: approve, inputActive: inputActive)
    }

    static func click(
        window: ComputerWindow,
        query: String,
        settings: ComputerUseSettings,
        hideFromSharing: Bool,
        driver: any WindowDriver,
        pick: (String, [DecisionControl]) async -> ControlPickResult,
        windows: () async throws -> [ComputerWindow],
        approve: (ApprovalRequest) async -> Bool,
        inputActive: (Bool) -> Void = { _ in }
    ) async throws -> LocalClickOutcome {
        guard settings.allows(window.bundleID), settings.allowInteraction else { return .notAllowed }

        let autonomous = settings.autonomy == .autonomous
        let showCursor = settings.showCursor && !hideFromSharing
        defer { driver.stop() }
        try await driver.start(window: window, inputs: autonomous ? ["click"] : [], showCursor: autonomous && showCursor)
        guard try await windows().contains(window) else { return .noMatch }

        // Natural sentences from the decision model won't match cua-driver's literal query filter, so read the full tree directly.
        var usedQuery: String? = query.split(whereSeparator: \.isWhitespace).count <= 2 ? query : nil
        var snapshot = try await read(driver: driver, window: window, query: usedQuery)
        var controls = snapshot.clickableControls()
        if controls.isEmpty, usedQuery != nil {
            // ASR spacing/typos (like "on block" vs "Unblock") can miss cua-driver's literal filter; fall back to full tree.
            usedQuery = nil
            snapshot = try await read(driver: driver, window: window, query: nil)
            controls = snapshot.clickableControls()
        }
        guard !controls.isEmpty else { return .noMatch }

        let chosen = await pick(query, controls)
        guard let index = chosen.index else { return .noMatch }

        let action = try snapshot.action(.click, arguments: ["element": .number(Double(index))])
        let label = WindowSnapshot.displayLabel(of: action.element) ?? chosen.label ?? query

        let input: [String: JSONValue]
        if autonomous {
            guard try await windows().contains(window) else { return .noMatch }
            input = try action.input(in: snapshot)
        } else {
            driver.stop()
            guard try await windows().contains(window) else { return .noMatch }
            guard await approve(action.approval) else { return .declined }
            guard try await windows().contains(window) else { return .noMatch }
            try await driver.start(window: window, input: action.tool, showCursor: showCursor)
            guard try await windows().contains(window) else { return .noMatch }
            let fresh = try await read(driver: driver, window: window, query: usedQuery)
            input = try action.input(in: fresh)
        }

        inputActive(true)
        defer { inputActive(false) }
        _ = try await driver.call(action.tool, arguments: input)
        return .clicked(label: label, windowName: window.displayName, source: chosen.source)
    }

    package static func scroll(
        window: ComputerWindow,
        direction: String,
        settings: ComputerUseSettings,
        hideFromSharing: Bool,
        executable: URL,
        windows: () async throws -> [ComputerWindow],
        approve: (ApprovalRequest) async -> Bool,
        inputActive: (Bool) -> Void = { _ in }
    ) async throws -> LocalClickOutcome {
        try await scroll(
            window: window, direction: direction, settings: settings, hideFromSharing: hideFromSharing,
            driver: CuaDriver(executable: executable), windows: windows, approve: approve, inputActive: inputActive)
    }

    static func scroll(
        window: ComputerWindow,
        direction: String,
        settings: ComputerUseSettings,
        hideFromSharing: Bool,
        driver: any WindowDriver,
        windows: () async throws -> [ComputerWindow],
        approve: (ApprovalRequest) async -> Bool,
        inputActive: (Bool) -> Void = { _ in }
    ) async throws -> LocalClickOutcome {
        guard settings.allows(window.bundleID), settings.allowInteraction else { return .notAllowed }

        let autonomous = settings.autonomy == .autonomous
        let showCursor = settings.showCursor && !hideFromSharing
        defer { driver.stop() }
        try await driver.start(window: window, inputs: autonomous ? ["scroll"] : [], showCursor: autonomous && showCursor)
        guard try await windows().contains(window) else { return .noMatch }
        let snapshot = try await read(driver: driver, window: window, query: nil)
        guard let index = snapshot.scrollableElementIndex() else { return .noMatch }

        let action = try snapshot.action(.scroll, arguments: ["element": .number(Double(index)), "direction": .string(direction)])
        let input: [String: JSONValue]
        if autonomous {
            guard try await windows().contains(window) else { return .noMatch }
            input = try action.input(in: snapshot)
        } else {
            driver.stop()
            guard try await windows().contains(window) else { return .noMatch }
            guard await approve(action.approval) else { return .declined }
            guard try await windows().contains(window) else { return .noMatch }
            try await driver.start(window: window, input: action.tool, showCursor: showCursor)
            guard try await windows().contains(window) else { return .noMatch }
            let fresh = try await read(driver: driver, window: window, query: nil)
            input = try action.input(in: fresh)
        }

        inputActive(true)
        defer { inputActive(false) }
        _ = try await driver.call(action.tool, arguments: input)
        return .clicked(label: "Scrolled \(direction)", windowName: window.displayName, source: "systemone")
    }

    private static func read(driver: any WindowDriver, window: ComputerWindow, query: String?) async throws -> WindowSnapshot {
        var arguments = window.target
        arguments["include_screenshot"] = false
        arguments["tree_format"] = "both"
        arguments["max_elements"] = 300
        if let query, !query.isEmpty { arguments["query"] = .string(query) }
        let result = try await driver.call("get_window_state", arguments: arguments)
        return try WindowSnapshot(window: window, query: query, state: result["structuredContent"])
    }
}
