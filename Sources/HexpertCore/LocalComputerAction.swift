import Foundation

package enum LocalClickOutcome: Sendable, Equatable {
    case clicked(label: String, windowName: String, source: String)
    case declined
    case notAllowed
    case noMatch
}

package enum LocalTaskOutcome: Sendable, Equatable {
    case completed(summary: String, window: ComputerWindow?, completedSteps: [String])
    case partial(window: ComputerWindow?, completedSteps: [String])
    case declined
    case notAllowed
}

/// Runs a local Computer Use navigation click directly via `cua-driver` + `hexpert-decide`,
/// preserving allowed-app boundaries, password exclusion, and per-click user approval without calling a cloud provider.
@MainActor package enum LocalComputerAction {
    package typealias Picker = @MainActor (String, [DecisionControl]) async -> ControlPickResult

    package struct ClickFailure: LocalizedError {
        package let errorDescription: String?
        package var unconfirmedClick: String? = nil
    }

    package static func click(
        window: ComputerWindow,
        query: String,
        settings: ComputerUseSettings,
        hideFromSharing: Bool,
        executable: URL,
        preparation: ClickPreparation? = nil,
        changes: WindowChanges? = nil,
        focus: CGRect? = nil,
        quickPick: Picker? = nil,
        pick: (String, [DecisionControl]) async -> ControlPickResult,
        windows: () async throws -> [ComputerWindow],
        approve: (ApprovalRequest) async -> Bool,
        inputActive: (Bool) -> Void = { _ in }
    ) async throws -> LocalClickOutcome {
        try await click(
            window: window, query: query, settings: settings, hideFromSharing: hideFromSharing,
            driver: CuaDriver(executable: executable), preparation: preparation, changes: changes, focus: focus,
            quickPick: quickPick, pick: pick, windows: windows, approve: approve, inputActive: inputActive)
    }

    static func click(
        window: ComputerWindow,
        query: String,
        settings: ComputerUseSettings,
        hideFromSharing: Bool,
        driver cold: any WindowDriver,
        preparation: ClickPreparation? = nil,
        changes: WindowChanges? = nil,
        focus: CGRect? = nil,
        quickPick: Picker? = nil,
        pick: (String, [DecisionControl]) async -> ControlPickResult,
        windows: () async throws -> [ComputerWindow],
        approve: (ApprovalRequest) async -> Bool,
        inputActive: (Bool) -> Void = { _ in }
    ) async throws -> LocalClickOutcome {
        guard settings.allows(window.bundleID), settings.allowInteraction else { return .notAllowed }
        let autonomous = settings.autonomy == .autonomous
        let showCursor = settings.showCursor && !hideFromSharing
        if autonomous { inputActive(true) }
        defer { inputActive(false) }
        let warm = await preparation?.take(for: window, settings: settings, hideFromSharing: hideFromSharing)
        let driver = warm ?? cold
        defer { driver.stop() }
        try Task.checkCancellation()
        if warm == nil {
            try await driver.start(window: window, inputs: autonomous ? ["click"] : [], showCursor: autonomous && showCursor)
        }
        return try await performClick(
            window: window, query: query, driver: driver, autonomous: autonomous, showCursor: showCursor,
            changes: changes, focus: focus, quickPick: quickPick, pick: pick, windows: windows, approve: approve, inputActive: inputActive)
    }

    private static func performClick(
        window: ComputerWindow, query: String, driver: any WindowDriver, autonomous: Bool, showCursor: Bool,
        changes: WindowChanges?, focus: CGRect? = nil, coldLaunch: Bool = false, foreground: Bool = false,
        quickPick: Picker?, pick: (String, [DecisionControl]) async -> ControlPickResult,
        windows: () async throws -> [ComputerWindow],
        approve: (ApprovalRequest) async -> Bool,
        inputActive: (Bool) -> Void
    ) async throws -> LocalClickOutcome {
        func validate() async throws {
            try Task.checkCancellation()
            guard try await windows().first == window else {
                throw ClickFailure(errorDescription: "The active window changed. Nothing was clicked.")
            }
            try Task.checkCancellation()
        }

        try await validate()
        var filter: String? = query.split(whereSeparator: \.isWhitespace).count <= 2 ? query : nil
        var previous: [DecisionControl] = []
        let delays = coldLaunch ? [80, 120, 180, 220, 240, 300, 360] : [60, 100, 140, 180]
        let deadline = ContinuousClock.now + .milliseconds(delays.reduce(0, +))
        var snapshot: WindowSnapshot
        var chosen = ControlPickResult.none
        var attempt = 0
        while true {
            let revision = changes?.revision
            snapshot = try await read(driver: driver, window: window, query: filter)
            var controls = snapshot.clickableControls(near: focus)
            if controls.isEmpty, filter != nil {
                filter = nil
                snapshot = try await read(driver: driver, window: window, query: nil)
                controls = snapshot.clickableControls(near: focus)
            }
            try Task.checkCancellation()
            if !controls.isEmpty, controls != previous {
                if let quickPick {
                    chosen = await quickPick(query, controls)
                } else {
                    chosen = await pick(query, controls)
                }
                try Task.checkCancellation()
                if let index = chosen.index, controls.contains(where: { $0.index == index }) { break }
            }
            previous = controls
            guard let changes, let revision, attempt < delays.count, ContinuousClock.now < deadline else {
                if quickPick != nil, !controls.isEmpty {
                    chosen = await pick(query, controls)
                    try Task.checkCancellation()
                    if let index = chosen.index, controls.contains(where: { $0.index == index }) { break }
                }
                return .noMatch
            }
            try await changes.wait(after: revision, timeout: .milliseconds(delays[attempt]))
            attempt += 1
            try await validate()
        }
        guard let index = chosen.index else { return .noMatch }
        let action = try snapshot.action(.click, arguments: ["element": .number(Double(index))], autonomous: foreground && autonomous)
        let label = WindowSnapshot.displayLabel(of: action.element) ?? chosen.label ?? query
        if !autonomous {
            driver.stop()
            try await validate()
            guard await approve(action.approval) else { return .declined }
            try await validate()
            try await driver.start(window: window, input: action.tool, showCursor: showCursor)
            inputActive(true)
        }
        var fresh = try await read(driver: driver, window: window, query: nil)
        if let filter, fresh.truncated, !fresh.containsElement(at: index) {
            fresh = try await read(driver: driver, window: window, query: filter)
        }
        guard let input = try? action.input(in: fresh) else {
            throw ClickFailure(errorDescription: "The control changed. Nothing was clicked.")
        }
        try await validate()
        do {
            var revision = changes?.revision
            let result = try await driver.call(action.tool, arguments: input)
            for delay in [0, 60, 120, 180] {
                try Task.checkCancellation()
                if delay > 0 {
                    guard let changes, let revision else { break }
                    try await changes.wait(after: revision, timeout: .milliseconds(delay))
                }
                revision = changes?.revision
                let after = try await read(driver: driver, window: window, query: nil)
                try Task.checkCancellation()
                if after.changedControl(action.element, since: fresh) || result["structuredContent"]?["effect"] == "confirmed" {
                    return .clicked(label: label, windowName: window.displayName, source: chosen.source)
                }
            }
        } catch is CancellationError {
            throw CancellationError()
        } catch {
            throw ClickFailure(errorDescription: "Couldn’t confirm the click. \(error.localizedDescription)", unconfirmedClick: label)
        }
        throw ClickFailure(errorDescription: "Couldn’t confirm the click on “\(label)”. Check the window before trying again.", unconfirmedClick: label)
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

    package static func runTask(
        steps: [LocalStep],
        initialWindow: ComputerWindow?,
        settings: ComputerUseSettings,
        hideFromSharing: Bool,
        executable: URL,
        observe: (ComputerWindow) -> WindowChanges? = { _ in nil },
        quickPick: Picker? = nil,
        focusedWindows: (@MainActor (ComputerWindow) async -> [ComputerWindow])? = nil,
        openApp: (String) async throws -> ComputerWindow?,
        pick: (String, [DecisionControl]) async -> ControlPickResult,
        windows: (String) async throws -> [ComputerWindow],
        approve: (ApprovalRequest) async -> Bool,
        dismissDialogs: (Int32) -> Bool = { _ in false },
        inputActive: (Bool) -> Void = { _ in }
    ) async throws -> LocalTaskOutcome {
        try await runTask(
            steps: steps, initialWindow: initialWindow, settings: settings, hideFromSharing: hideFromSharing,
            driver: CuaDriver(executable: executable), observe: observe, quickPick: quickPick, focusedWindows: focusedWindows, openApp: openApp, pick: pick, windows: windows,
            approve: approve, dismissDialogs: dismissDialogs, inputActive: inputActive)
    }

    static func runTask(
        steps: [LocalStep],
        initialWindow: ComputerWindow?,
        settings: ComputerUseSettings,
        hideFromSharing: Bool,
        driver: any WindowDriver,
        observe: (ComputerWindow) -> WindowChanges? = { _ in nil },
        quickPick: Picker? = nil,
        focusedWindows: (@MainActor (ComputerWindow) async -> [ComputerWindow])? = nil,
        openApp: (String) async throws -> ComputerWindow?,
        pick: (String, [DecisionControl]) async -> ControlPickResult,
        windows: (String) async throws -> [ComputerWindow],
        approve: (ApprovalRequest) async -> Bool,
        dismissDialogs: (Int32) -> Bool = { _ in false },
        inputActive: (Bool) -> Void = { _ in }
    ) async throws -> LocalTaskOutcome {
        guard !steps.isEmpty else { return .partial(window: initialWindow, completedSteps: []) }
        guard settings.enabled, settings.allowInteraction else { return .notAllowed }
        let autonomous = settings.autonomy == .autonomous
        let showCursor = settings.showCursor && !hideFromSharing
        let allTools = ["click", "type_text", "set_value", "press_key", "hotkey", "scroll"]

        var currentWindow = initialWindow
        var boundWindow: ComputerWindow?
        var completed: [String] = []
        var justOpened = false
        defer {
            inputActive(false)
            driver.stop()
        }

        func bindDriver(to window: ComputerWindow) async throws {
            if boundWindow == window, driver.isRunning { return }
            driver.stop()
            try await driver.start(window: window, inputs: autonomous ? allTools : [], showCursor: autonomous && showCursor)
            boundWindow = window
        }

        func refreshFrontWindow(
            for window: ComputerWindow,
            waitForChange: Bool,
            excluding existingIDs: Set<UInt32>? = nil
        ) async throws -> ComputerWindow {
            let attempts = waitForChange ? 10 : 1
            for attempt in 0..<attempts {
                let list = try await windows(window.bundleID)
                if let front = list.first {
                    let isNew = if let existingIDs { !existingIDs.contains(front.id) } else { front != window }
                    if isNew {
                        currentWindow = front
                        return front
                    }
                }
                if attempt + 1 < attempts {
                    try await Task.sleep(for: .milliseconds(120))
                }
            }
            return window
        }

        for step in steps {
            try Task.checkCancellation()
            switch step {
            case .openApp(let id, let name):
                guard settings.allows(id) else { return .notAllowed }
                driver.stop()
                boundWindow = nil
                guard let win = try await openApp(id) else {
                    return .partial(window: currentWindow, completedSteps: completed)
                }
                currentWindow = win
                justOpened = true
                completed.append("Opened \(name)")

            case .hotkey(let key, let modifiers, let label):
                justOpened = false
                guard var window = currentWindow else { return .partial(window: nil, completedSteps: completed) }
                guard settings.allows(window.bundleID) else { return .notAllowed }
                if !autonomous {
                    let chord = (modifiers + [key]).joined(separator: "+")
                    let summary = label.isEmpty ? "Press \(chord) in \(window.displayName)?" : "\(label) (\(chord)) in \(window.displayName)?"
                    driver.stop()
                    boundWindow = nil
                    guard await approve(ApprovalRequest(summary: summary, verb: "Allow")) else { return .declined }
                } else if dismissDialogs(window.pid) {
                    // Wait for the dismissed modal/sheet window to finish closing before capturing pre-hotkey windows.
                    window = try await refreshFrontWindow(for: window, waitForChange: true)
                    try await Task.sleep(for: .milliseconds(120))
                }
                try await bindDriver(to: window)
                let isNewWindowShortcut = modifiers == ["cmd"] && key == "n"
                let existingIDs: Set<UInt32>? =
                    if isNewWindowShortcut {
                        Set((try? await windows(window.bundleID))?.map(\.id) ?? [window.id])
                    } else {
                        nil
                    }
                func sendChord(to targetWindow: ComputerWindow) async throws {
                    var input = targetWindow.target
                    input["delivery_mode"] = "foreground"
                    input["post_action_wait"] = "none"
                    if modifiers.isEmpty {
                        input["key"] = .string(key)
                    } else {
                        input["keys"] = .array((modifiers + [key]).map(JSONValue.string))
                    }
                    inputActive(true)
                    _ = try await driver.call(modifiers.isEmpty ? "press_key" : "hotkey", arguments: input)
                    inputActive(false)
                }
                try await sendChord(to: window)
                var updated = try await refreshFrontWindow(for: window, waitForChange: !modifiers.isEmpty, excluding: existingIDs)
                if updated == window, isNewWindowShortcut {
                    // Retry after dismissing any blocking modal alert/sheet (e.g. unsaved-changes quit prompt).
                    if autonomous, dismissDialogs(updated.pid) {
                        updated = try await refreshFrontWindow(for: updated, waitForChange: true)
                        try await Task.sleep(for: .milliseconds(120))
                        let preRetryIDs = Set((try? await windows(updated.bundleID))?.map(\.id) ?? [updated.id])
                        try await sendChord(to: updated)
                        updated = try await refreshFrontWindow(for: updated, waitForChange: true, excluding: preRetryIDs)
                    }
                    // macOS Open File panels (e.g. cold-launched document apps) have a Search field + "New Document" button, never an AXTextArea.
                    if updated == window, let snap = try? await read(driver: driver, window: updated, query: nil) {
                        if !snap.hasTextArea,
                            let btnIdx = snap.findElementIndex(matching: "new document", textInputOnly: false),
                            let clickAction = try? snap.action(.click, arguments: ["element": .number(Double(btnIdx))], autonomous: true),
                            let clickInput = try? clickAction.input(in: snap)
                        {
                            inputActive(true)
                            _ = try? await driver.call(clickAction.tool, arguments: clickInput)
                            inputActive(false)
                            updated = try await refreshFrontWindow(for: updated, waitForChange: true, excluding: existingIDs)
                        } else if snap.hasNonEmptyTextArea {
                            // Never silently type into an existing non-empty document when a new document wasn't created.
                            return .partial(window: currentWindow, completedSteps: completed)
                        }
                    }
                }
                currentWindow = updated
                completed.append(label.isEmpty ? "Pressed \((modifiers + [key]).joined(separator: "+"))" : label)

            case .clickControl(let target):
                let waitForHydration = justOpened
                justOpened = false
                guard let window = currentWindow else { return .partial(window: nil, completedSteps: completed) }
                guard settings.allows(window.bundleID) else { return .notAllowed }
                if autonomous { inputActive(true) }
                defer { inputActive(false) }
                try await bindDriver(to: window)
                try Task.checkCancellation()
                let outcome = try await performClick(
                    window: window, query: target, driver: driver, autonomous: autonomous, showCursor: showCursor,
                    changes: observe(window), coldLaunch: waitForHydration && window.isElectron, foreground: true,
                    quickPick: quickPick, pick: pick, windows: {
                        if let focusedWindows { return await focusedWindows(window) }
                        return try await windows(window.bundleID)
                    }, approve: approve, inputActive: inputActive)
                if !autonomous { boundWindow = nil }
                switch outcome {
                case .declined: return .declined
                case .notAllowed: return .notAllowed
                case .noMatch: return .partial(window: currentWindow, completedSteps: completed)
                case .clicked(let label, _, _): completed.append("Clicked “\(label)”")
                }
                currentWindow = try await refreshFrontWindow(for: window, waitForChange: false)

            case .typeText(let target, let text, let submit):
                guard let window = currentWindow else { return .partial(window: nil, completedSteps: completed) }
                guard settings.allows(window.bundleID) else { return .notAllowed }
                try await bindDriver(to: window)
                var editorSnap = try await read(driver: driver, window: window, query: target)
                let inputIdx: Int
                if let found = editorSnap.findElementIndex(matching: target, textInputOnly: true) {
                    inputIdx = found
                } else if target != nil {
                    let full = try await read(driver: driver, window: window, query: nil)
                    guard let found = full.findElementIndex(matching: target, textInputOnly: true) else {
                        return .partial(window: currentWindow, completedSteps: completed)
                    }
                    editorSnap = full
                    inputIdx = found
                } else {
                    return .partial(window: currentWindow, completedSteps: completed)
                }
                if submit, editorSnap.hasText(at: inputIdx) {
                    return .partial(window: currentWindow, completedSteps: completed)
                }
                let typeAction = try editorSnap.action(
                    .type, arguments: ["element": .number(Double(inputIdx)), "text": .string(text)], autonomous: autonomous)
                let typeInput: [String: JSONValue]
                if autonomous {
                    typeInput = try typeAction.input(in: editorSnap)
                } else {
                    let verb = submit ? "Send" : "Type"
                    let summary = "\(verb) “\(text.prefix(120))” in \(window.displayName)?"
                    driver.stop()
                    boundWindow = nil
                    guard await approve(ApprovalRequest(summary: summary, verb: verb)) else { return .declined }
                    try await driver.start(window: window, inputs: allTools, showCursor: showCursor)
                    boundWindow = window
                    let fresh = try await read(driver: driver, window: window, query: editorSnap.query)
                    typeInput = try typeAction.input(in: fresh)
                }
                inputActive(true)
                do {
                    _ = try await driver.call(typeAction.tool, arguments: typeInput)
                } catch {
                    guard autonomous, typeAction.tool == "type_text",
                        error.localizedDescription.localizedCaseInsensitiveContains("focus")
                    else { throw error }
                    let clickAction = try editorSnap.action(.click, arguments: ["element": .number(Double(inputIdx))], autonomous: true)
                    _ = try await driver.call(clickAction.tool, arguments: try clickAction.input(in: editorSnap))
                    try await Task.sleep(for: .milliseconds(90))
                    var fallback = window.target
                    fallback["text"] = .string(text)
                    fallback["literal"] = true
                    fallback["delivery_mode"] = "foreground"
                    fallback["post_action_wait"] = "none"
                    _ = try await driver.call("type_text", arguments: fallback)
                }
                if submit {
                    var keyInput = window.target
                    keyInput["delivery_mode"] = autonomous ? "foreground" : "background"
                    keyInput["post_action_wait"] = "none"
                    keyInput["key"] = "return"
                    _ = try await driver.call("press_key", arguments: keyInput)
                }
                inputActive(false)
                completed.append("\(submit ? "Sent" : "Typed") “\(text)”")

            case .scroll(let direction):
                guard let window = currentWindow else { return .partial(window: nil, completedSteps: completed) }
                guard settings.allows(window.bundleID) else { return .notAllowed }
                try await bindDriver(to: window)
                let snap = try await read(driver: driver, window: window, query: nil)
                guard let idx = snap.scrollableElementIndex() else {
                    return .partial(window: currentWindow, completedSteps: completed)
                }
                let action = try snap.action(.scroll, arguments: ["element": .number(Double(idx)), "direction": .string(direction)])
                let scrollInput: [String: JSONValue]
                if autonomous {
                    scrollInput = try action.input(in: snap)
                } else {
                    driver.stop()
                    boundWindow = nil
                    guard await approve(action.approval) else { return .declined }
                    try await driver.start(window: window, inputs: allTools, showCursor: showCursor)
                    boundWindow = window
                    let fresh = try await read(driver: driver, window: window, query: nil)
                    scrollInput = try action.input(in: fresh)
                }
                inputActive(true)
                _ = try await driver.call(action.tool, arguments: scrollInput)
                inputActive(false)
                completed.append("Scrolled \(direction)")
            }
        }

        let summary = completed.joined(separator: " → ") + "."
        return .completed(summary: summary, window: currentWindow, completedSteps: completed)
    }

    private static func read(driver: any WindowDriver, window: ComputerWindow, query: String?) async throws -> WindowSnapshot {
        var arguments = window.target
        arguments["include_screenshot"] = false
        arguments["tree_format"] = "both"
        arguments["max_elements"] = 400
        if let query, !query.isEmpty { arguments["query"] = .string(query) }
        let result = try await driver.call("get_window_state", arguments: arguments)
        return try WindowSnapshot(window: window, query: query, state: result["structuredContent"])
    }
}
