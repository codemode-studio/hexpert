import Foundation

package enum LocalClickOutcome: Sendable, Equatable {
    case clicked(label: String, windowName: String, source: String)
    case declined
    case notAllowed
    case noMatch
}

package enum LocalTaskOutcome: Sendable, Equatable {
    case completed(summary: String, window: ComputerWindow?, completedSteps: [String])
    case handoff(window: ComputerWindow?, summary: String)
    case partial(window: ComputerWindow?, completedSteps: [String])
    case declined
    case notAllowed
}

@MainActor package enum LocalComputerAction {
    package typealias Picker = @MainActor (String, [DecisionControl]) async -> ControlPickResult

    package struct ClickFailure: LocalizedError {
        package let errorDescription: String?
    }

    package static func click(
        engine: DecisionEngine,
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
            engine: engine, window: window, query: query, settings: settings, hideFromSharing: hideFromSharing,
            driver: CuaDriver(executable: executable), preparation: preparation, changes: changes, focus: focus,
            quickPick: quickPick, pick: pick, windows: windows, approve: approve, inputActive: inputActive)
    }

    static func click(
        engine: DecisionEngine,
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
        let workflow = LocalWorkflow(engine: engine, settings: settings)
        defer { workflow.end() }
        try await workflow.start([LocalStep.clickControl(target: query).operation])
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
        let result = try await performClick(
            workflow: workflow, window: window, query: query, driver: driver, autonomous: autonomous, showCursor: showCursor,
            changes: changes, focus: focus, quickPick: quickPick, pick: pick, windows: windows, approve: approve, inputActive: inputActive)
        if case .clicked = result { try await workflow.confirm(window) }
        if case .noMatch = result { try await workflow.unavailable() }
        return result
    }

    private static func performClick(
        workflow: LocalWorkflow, window: ComputerWindow, query: String, driver: any WindowDriver, autonomous: Bool, showCursor: Bool,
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
        let authorized = try await workflow.authorize(
            window: window, target: action.workflowTarget,
            current: {
                try await validate()
                return true
            },
            review: {
                driver.stop()
                guard await approve(action.approval) else { return false }
                try await validate()
                try await driver.start(window: window, input: action.tool, showCursor: showCursor)
                inputActive(true)
                return true
            })
        guard authorized else { return .declined }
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
            throw ClickFailure(errorDescription: "Couldn’t confirm the click. \(error.localizedDescription)")
        }
        throw ClickFailure(errorDescription: "Couldn’t confirm the click on “\(label)”. Check the window before trying again.")
    }

    package static func runTask(
        engine: DecisionEngine, steps: [LocalStep], handoff: Bool = false,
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
            engine: engine, steps: steps, handoff: handoff, initialWindow: initialWindow, settings: settings, hideFromSharing: hideFromSharing,
            driver: CuaDriver(executable: executable), observe: observe, quickPick: quickPick, focusedWindows: focusedWindows, openApp: openApp, pick: pick, windows: windows,
            approve: approve, dismissDialogs: dismissDialogs, inputActive: inputActive)
    }

    static func runTask(
        engine: DecisionEngine, steps: [LocalStep], handoff: Bool = false,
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
        guard settings.hasAccess, settings.allowInteraction else { return .notAllowed }
        let workflow = LocalWorkflow(engine: engine, settings: settings)
        let autonomous = settings.autonomy == .autonomous
        let showCursor = settings.showCursor && !hideFromSharing
        var currentWindow = initialWindow
        var completed: [String] = []
        var destination: String?
        defer {
            workflow.end()
            inputActive(false)
            driver.stop()
        }

        func current(_ window: ComputerWindow) async throws -> Bool {
            try Task.checkCancellation()
            guard settings.allows(window.bundleID) else { return false }
            if let focusedWindows { return await focusedWindows(window).first == window }
            return try await windows(window.bundleID).first == window
        }

        func validate(_ window: ComputerWindow) async throws {
            guard try await current(window) else { throw LocalWorkflow.stopped }
            try Task.checkCancellation()
        }

        func partial() async throws -> LocalTaskOutcome {
            try await workflow.unavailable()
            return .partial(window: currentWindow, completedSteps: completed)
        }

        func bind(_ window: ComputerWindow, tools: [String]) async throws {
            driver.stop()
            try await validate(window)
            try await driver.start(window: window, inputs: tools, showCursor: !tools.isEmpty && showCursor)
        }

        func perform(
            _ action: WindowSnapshot.Action, in window: ComputerWindow, approval: ApprovalRequest,
            submit: Bool = false
        ) async throws -> (before: WindowSnapshot, result: JSONValue)? {
            let tools = submit ? [action.tool, "press_key"] : [action.tool]
            let approved = try await workflow.authorize(
                window: window, target: action.workflowTarget, empty: action.element["value"] == "",
                destination: submit, current: { try await current(window) },
                review: {
                    driver.stop()
                    guard await approve(approval) else { return false }
                    try await bind(window, tools: tools)
                    return true
                })
            guard approved else { return nil }
            let before = try await read(driver: driver, window: window, query: nil)
            let input = try action.input(in: before)
            if submit, !before.showsDestination(destination, editor: action.element) { throw LocalWorkflow.stopped }
            try await validate(window)
            inputActive(true)
            defer { inputActive(false) }
            return (before, try await driver.call(action.tool, arguments: input))
        }

        try await workflow.start(steps.map(\.operation), handoff: handoff)
        while let index = workflow.next {
            try Task.checkCancellation()
            guard steps.indices.contains(index), index == completed.count else { throw LocalWorkflow.stopped }
            let step = steps[index]
            if case .openApp(let id, _) = step {
                guard settings.allows(id) else { return .notAllowed }
                driver.stop()
                try await workflow.open(id)
                guard let opened = try await openApp(id), opened.bundleID == id else { throw LocalWorkflow.stopped }
                try await workflow.confirm(opened)
                currentWindow = opened
                destination = nil
                completed.append(step.descriptionText)
                continue
            }
            guard var window = currentWindow else { return try await partial() }
            guard settings.allows(window.bundleID) else { return .notAllowed }
            var summary = step.descriptionText
            var receipt = false
            switch step {
            case .openApp: throw LocalWorkflow.stopped
            case .hotkey(let key, let modifiers, let label):
                if autonomous, dismissDialogs(window.pid) {
                    try await validate(window)
                }
                let chord = (modifiers + [key]).joined(separator: "+")
                let question = label.isEmpty ? "Press \(chord) in \(window.displayName)?" : "\(label) (\(chord)) in \(window.displayName)?"
                let permitted = try await workflow.authorize(
                    window: window, target: step.operation, current: { try await current(window) },
                    review: { await approve(ApprovalRequest(summary: question, verb: "Allow")) })
                guard permitted else { return .declined }
                let tool = modifiers.isEmpty ? "press_key" : "hotkey"
                let newDocument = modifiers == ["cmd"] && key == "n"
                try await bind(window, tools: [tool])
                let previous = newDocument ? Set(try await windows(window.bundleID).map(\.id)) : []
                var input = window.target
                input["delivery_mode"] = "foreground"
                input["post_action_wait"] = "none"
                if modifiers.isEmpty { input["key"] = .string(key) }
                else { input["keys"] = .array((modifiers + [key]).map(JSONValue.string)) }
                try await validate(window)
                inputActive(true)
                let result = try await driver.call(tool, arguments: input)
                inputActive(false)
                if newDocument {
                    let changes = observe(window)
                    for delay in [60, 120, 240, 400, 0] {
                        let revision = changes?.revision
                        if let front = try await windows(window.bundleID).first, !previous.contains(front.id),
                            front.pid == window.pid, front.bundleID == window.bundleID {
                            window = front
                            break
                        }
                        guard delay > 0, let changes, let revision else { break }
                        try await changes.wait(after: revision, timeout: .milliseconds(delay))
                    }
                    guard !previous.contains(window.id) else { throw LocalWorkflow.unverified }
                    destination = nil
                } else {
                    guard result["structuredContent"]?["effect"] == "confirmed" else { throw LocalWorkflow.unverified }
                }

            case .clickControl(let target):
                try await bind(window, tools: autonomous ? ["click"] : [])
                if autonomous { inputActive(true) }
                defer { inputActive(false) }
                let cold = index > 0 && steps[index - 1].operation["action"] == "open"
                let outcome = try await performClick(
                    workflow: workflow, window: window, query: target, driver: driver,
                    autonomous: autonomous, showCursor: showCursor,
                    changes: observe(window), coldLaunch: cold && window.isElectron, foreground: true,
                    quickPick: quickPick, pick: pick, windows: {
                        try await current(window) ? [window] : []
                    }, approve: approve, inputActive: inputActive)
                switch outcome {
                case .declined: return .declined
                case .notAllowed: return .notAllowed
                case .noMatch: return try await partial()
                case .clicked(let label, _, _):
                    summary = "Clicked “\(label)”"
                    destination = target
                }
                guard let updated = try await windows(window.bundleID).first,
                    updated.id == window.id, updated.pid == window.pid else { throw LocalWorkflow.unverified }
                window = updated

            case .typeText(let target, let text, let submit):
                try await bind(window, tools: autonomous && !submit ? ["type_text"] : [])
                let snapshot = try await read(driver: driver, window: window, query: nil)
                guard let field = snapshot.findElementIndex(matching: target, textInputOnly: true) else {
                    return try await partial()
                }
                let action = try snapshot.action(
                    .type, arguments: ["element": .number(Double(field)), "text": .string(text)], autonomous: autonomous)
                let editor = action.element
                if submit {
                    guard editor["value"] == "", snapshot.showsDestination(destination, editor: editor),
                        !text.contains(where: \.isNewline) else { return try await partial() }
                }
                let destinationName = destination.map { " to “\($0)”" } ?? ""
                let verb = submit ? "Send" : "Type"
                let approval = ApprovalRequest(summary: "\(verb) “\(text)”\(destinationName) in \(window.displayName)?", verb: verb)
                guard try await perform(action, in: window, approval: approval, submit: submit) != nil else { return .declined }
                let changes = observe(window)
                let draft = try await observeChange(driver: driver, window: window, changes: changes) { snapshot in
                    if !submit { return snapshot.showsInsertion(text, in: editor) }
                    guard let updated = snapshot.editor(matching: editor) else { return false }
                    return updated["value"] == .string(text) && updated["focused"] == true
                }
                if submit {
                    let updated = draft.editor(matching: editor)
                    let visible = updated.map { draft.showsDestination(destination, editor: $0) } ?? false
                    try await workflow.readback(value: updated?["value"]?.stringValue, focused: updated?["focused"] == true,
                        allowed: try await current(window) && visible)
                    var key = window.target
                    key["delivery_mode"] = autonomous ? "foreground" : "background"
                    key["post_action_wait"] = "none"
                    key["key"] = "return"
                    try await validate(window)
                    inputActive(true)
                    do {
                        _ = try await driver.call("press_key", arguments: key)
                    } catch is CancellationError {
                        throw CancellationError()
                    } catch {
                        try await bind(window, tools: [])
                    }
                    inputActive(false)
                    try await validate(window)
                    let after = try await observeChange(driver: driver, window: window, changes: changes) {
                        $0.showsSubmission(text, in: editor, since: draft)
                    }
                    guard let cleared = after.editor(matching: editor), after.showsDestination(destination, editor: cleared),
                        after.showsSubmission(text, in: editor, since: draft) else { throw LocalWorkflow.unverified }
                    receipt = true
                } else if !draft.showsInsertion(text, in: editor) {
                    throw LocalWorkflow.unverified
                }

            case .scroll(let direction):
                try await bind(window, tools: autonomous ? ["scroll"] : [])
                let snapshot = try await read(driver: driver, window: window, query: nil)
                guard let field = snapshot.scrollableElementIndex() else { return try await partial() }
                let action = try snapshot.action(.scroll, arguments: ["element": .number(Double(field)), "direction": .string(direction)])
                guard let scrolled = try await perform(action, in: window, approval: action.approval) else { return .declined }
                if scrolled.result["structuredContent"]?["effect"] != "confirmed" {
                    let after = try await read(driver: driver, window: window, query: nil)
                    guard scrolled.before.diffTree != after.diffTree else { throw LocalWorkflow.unverified }
                }
            }
            try await validate(window)
            try await workflow.confirm(window, receipt: receipt)
            currentWindow = window
            completed.append(summary)
        }
        guard workflow.finished, completed.count == steps.count else { throw LocalWorkflow.stopped }
        let summary = completed.joined(separator: " → ") + "."
        if workflow.handoff { return .handoff(window: currentWindow, summary: summary) }
        return .completed(summary: summary, window: currentWindow, completedSteps: completed)
    }

    private static func observeChange(
        driver: any WindowDriver, window: ComputerWindow, changes: WindowChanges?, matches: (WindowSnapshot) -> Bool
    ) async throws -> WindowSnapshot {
        for delay in [60, 120, 240, 0] {
            try Task.checkCancellation()
            let revision = changes?.revision
            let snapshot = try await read(driver: driver, window: window, query: nil)
            guard !matches(snapshot), delay > 0, let changes, let revision else { return snapshot }
            try await changes.wait(after: revision, timeout: .milliseconds(delay))
        }
        throw LocalWorkflow.unverified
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
