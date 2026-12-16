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

    package static func typeAndSend(
        window: ComputerWindow,
        target: String?,
        text: String,
        submit: Bool,
        settings: ComputerUseSettings,
        hideFromSharing: Bool,
        executable: URL,
        pick: (String, [DecisionControl]) async -> ControlPickResult,
        windows: () async throws -> [ComputerWindow],
        approve: (ApprovalRequest) async -> Bool,
        inputActive: (Bool) -> Void = { _ in }
    ) async throws -> LocalClickOutcome {
        try await typeAndSend(
            window: window, target: target, text: text, submit: submit, settings: settings, hideFromSharing: hideFromSharing,
            driver: CuaDriver(executable: executable), pick: pick, windows: windows, approve: approve, inputActive: inputActive)
    }

    static func typeAndSend(
        window: ComputerWindow,
        target: String?,
        text: String,
        submit: Bool,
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

        let driverTools = ["click", "type_text", "set_value", "press_key"]
        try await driver.start(window: window, inputs: autonomous ? driverTools : [], showCursor: autonomous && showCursor)
        guard try await windows().contains(window) else { return .noMatch }

        var clickedLabel: String?
        var source = "rules"

        if let target, !target.isEmpty {
            var usedQuery: String? = target.split(whereSeparator: \.isWhitespace).count <= 2 ? target : nil
            var snapshot = try await read(driver: driver, window: window, query: usedQuery)
            var controls = snapshot.clickableControls()
            if controls.isEmpty, usedQuery != nil {
                usedQuery = nil
                snapshot = try await read(driver: driver, window: window, query: nil)
                controls = snapshot.clickableControls()
            }
            guard !controls.isEmpty else { return .noMatch }
            let chosen = await pick(target, controls)
            guard let index = chosen.index else { return .noMatch }
            source = chosen.source
            let clickAction = try snapshot.action(.click, arguments: ["element": .number(Double(index))], autonomous: autonomous)
            clickedLabel = WindowSnapshot.displayLabel(of: clickAction.element) ?? chosen.label ?? target
            if !autonomous {
                let verb = submit ? "Send" : "Type"
                let summary = "\(verb) “\(text.prefix(120))” in \(window.displayName) → \(clickedLabel ?? target)?"
                driver.stop()
                guard await approve(ApprovalRequest(summary: summary, verb: verb)) else { return .declined }
                guard try await windows().contains(window) else { return .noMatch }
                try await driver.start(window: window, inputs: driverTools, showCursor: showCursor)
                let fresh = try await read(driver: driver, window: window, query: usedQuery)
                let clickInput = try clickAction.input(in: fresh)
                inputActive(true)
                _ = try await driver.call(clickAction.tool, arguments: clickInput)
                inputActive(false)
            } else {
                let clickInput = try clickAction.input(in: snapshot)
                inputActive(true)
                _ = try await driver.call(clickAction.tool, arguments: clickInput)
                inputActive(false)
            }
            try await Task.sleep(for: .milliseconds(220))
        }

        let editorSnap = try await read(driver: driver, window: window, query: nil)
        guard let inputIdx = editorSnap.findElementIndex(matching: nil, textInputOnly: true) else { return .noMatch }
        let typeAction = try editorSnap.action(
            .type, arguments: ["element": .number(Double(inputIdx)), "text": .string(text)], autonomous: autonomous)

        let typeInput: [String: JSONValue]
        if autonomous || target != nil {
            typeInput = try typeAction.input(in: editorSnap)
        } else {
            let verb = submit ? "Send" : "Type"
            let summary = "\(verb) “\(text.prefix(120))” in \(window.displayName)?"
            driver.stop()
            guard await approve(ApprovalRequest(summary: summary, verb: verb)) else { return .declined }
            guard try await windows().contains(window) else { return .noMatch }
            try await driver.start(window: window, inputs: driverTools, showCursor: showCursor)
            let fresh = try await read(driver: driver, window: window, query: nil)
            typeInput = try typeAction.input(in: fresh)
        }

        inputActive(true)
        defer { inputActive(false) }
        do {
            _ = try await driver.call(typeAction.tool, arguments: typeInput)
        } catch {
            guard autonomous, typeAction.tool == "type_text",
                error.localizedDescription.localizedCaseInsensitiveContains("focus")
            else { throw error }
            let clickAction = try editorSnap.action(.click, arguments: ["element": .number(Double(inputIdx))], autonomous: true)
            _ = try await driver.call(clickAction.tool, arguments: try clickAction.input(in: editorSnap))
            try await Task.sleep(for: .milliseconds(80))
            let refocused = try await read(driver: driver, window: window, query: nil)
            guard let retryIdx = refocused.findElementIndex(matching: nil, textInputOnly: true) else { throw error }
            let retryAction = try refocused.action(
                .type, arguments: ["element": .number(Double(retryIdx)), "text": .string(text)], autonomous: true)
            _ = try await driver.call(retryAction.tool, arguments: try retryAction.input(in: refocused))
        }
        if submit {
            var keyInput = window.target
            keyInput["delivery_mode"] = autonomous ? "foreground" : "background"
            keyInput["post_action_wait"] = "none"
            keyInput["key"] = "return"
            _ = try await driver.call("press_key", arguments: keyInput)
        }
        let targetNote = clickedLabel.map { " → \($0)" } ?? ""
        return .clicked(label: "\(submit ? "Sent" : "Typed") “\(text)”\(targetNote)", windowName: window.displayName, source: source)
    }

    private static func read(driver: any WindowDriver, window: ComputerWindow, query: String?) async throws -> WindowSnapshot {
        var arguments = window.target
        arguments["include_screenshot"] = false
        arguments["tree_format"] = "both"
        arguments["max_elements"] = 150
        if let query, !query.isEmpty { arguments["query"] = .string(query) }
        let result = try await driver.call("get_window_state", arguments: arguments)
        return try WindowSnapshot(window: window, query: query, state: result["structuredContent"])
    }
}
