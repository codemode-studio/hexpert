import Foundation

package enum DesktopBlock: LocalizedError {
    case password, protectedApp, changed, missingHelper, needsForeground

    package var errorDescription: String? {
        switch self {
        case .password: "Hexpert can’t use password fields."
        case .protectedApp: "Hexpert can’t control this app."
        case .changed: "The window is no longer available."
        case .needsForeground: "Bring the app forward and try again."
        case .missingHelper: "Reinstall Hexpert to use Computer Use."
        }
    }
}

package enum LocalClickOutcome: Sendable, Equatable {
    case clicked(label: String, appName: String, source: String)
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

    /// The action went through, but the window didn't show whether it worked.
    package static func isUnconfirmed(_ error: any Error) -> Bool {
        error.localizedDescription == LocalWorkflow.unverified.localizedDescription
    }

    package static func failureMessage(_ error: any Error, app: String?) -> String {
        if let block = error as? DesktopBlock, block != .changed { return block.localizedDescription }
        if isUnconfirmed(error) {
            return "Couldn’t confirm the result. Check the window."
        }
        guard let app, !app.isEmpty else { return "Couldn’t finish that." }
        return "Couldn’t finish that in \(app)."
    }

    package static func matchingWindow(
        _ target: String, in windows: [ComputerWindow], settings: ComputerUseSettings
    ) -> ComputerWindow? {
        let name = target.filter { !$0.isWhitespace }
        guard settings.autonomy == .autonomous, settings.hasAccess, settings.allowInteraction, !name.isEmpty else { return nil }
        func matchesName(_ label: some StringProtocol) -> Bool {
            String(label).filter { !$0.isWhitespace }.compare(name, options: [.caseInsensitive, .diacriticInsensitive]) == .orderedSame
        }
        let matches = windows.filter { window in
            settings.allows(window.bundleID) && (matchesName(window.app)
                || window.title.split(separator: /\s+[—–|·-]\s+/).contains(where: matchesName))
        }
        return matches.count == 1 ? matches.first : nil
    }

    package static func focus(
        _ target: String, settings: ComputerUseSettings, windows: () async throws -> [ComputerWindow],
        prepareInput: InputDelivery.Prepare, activate: (ComputerWindow) async throws -> Void
    ) async throws -> ComputerWindow? {
        guard settings.autonomy == .autonomous, settings.hasAccess, settings.allowInteraction else { return nil }
        guard let window = try await matchingWindow(target, in: windows(), settings: settings) else { return nil }
        try Task.checkCancellation()
        guard try await prepareInput(window, .activate) == .foreground else { throw DesktopBlock.needsForeground }
        guard try await matchingWindow(target, in: windows(), settings: settings) == window else { throw DesktopBlock.changed }
        try Task.checkCancellation()
        try await activate(window)
        guard try await windows().first(where: { $0.pid == window.pid }) == window else { throw DesktopBlock.changed }
        return window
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
        prepareInput: InputDelivery.Prepare = InputDelivery.windowScoped
    ) async throws -> LocalClickOutcome {
        try await click(
            engine: engine, window: window, query: query, settings: settings, hideFromSharing: hideFromSharing,
            driver: CuaDriver(executable: executable), preparation: preparation, changes: changes, focus: focus,
            quickPick: quickPick, pick: pick, windows: windows, approve: approve, prepareInput: prepareInput)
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
        prepareInput: InputDelivery.Prepare = InputDelivery.windowScoped
    ) async throws -> LocalClickOutcome {
        guard settings.allows(window.bundleID), settings.allowInteraction else { return .notAllowed }
        let workflow = LocalWorkflow(engine: engine, settings: settings)
        defer { workflow.end() }
        try await workflow.start([LocalStep.clickControl(target: query).operation])
        let autonomous = settings.autonomy == .autonomous
        let showCursor = settings.showCursor && !hideFromSharing
        let warm = await preparation?.take(for: window, settings: settings, hideFromSharing: hideFromSharing)
        let driver = warm ?? cold
        defer { driver.stop() }
        try Task.checkCancellation()
        if warm == nil {
            try await driver.start(window: window, inputs: autonomous ? ["click"] : [], showCursor: autonomous && showCursor)
        }
        let result = try await performClick(
            workflow: workflow, window: window, query: query, driver: driver, autonomous: autonomous, showCursor: showCursor,
            changes: changes, focus: focus, quickPick: quickPick, pick: pick, windows: windows, approve: approve, prepareInput: prepareInput)
        if case .clicked = result { try await workflow.confirm(window) }
        if case .noMatch = result { try await workflow.unavailable() }
        return result
    }

    private static func current(_ window: ComputerWindow, windows: () async throws -> [ComputerWindow]) async throws -> Bool {
        try Task.checkCancellation()
        if try await windows().first == window { return true }
        try Task.checkCancellation()
        return try await windows().first == window
    }

    private static func performClick(
        workflow: LocalWorkflow, window: ComputerWindow, query: String, driver: any WindowDriver, autonomous: Bool, showCursor: Bool,
        changes: WindowChanges?, focus: CGRect? = nil, coldLaunch: Bool = false,
        quickPick: Picker?, pick: (String, [DecisionControl]) async -> ControlPickResult,
        windows: () async throws -> [ComputerWindow],
        approve: (ApprovalRequest) async -> Bool,
        prepareInput: InputDelivery.Prepare
    ) async throws -> LocalClickOutcome {
        func validate() async throws {
            guard try await current(window, windows: windows) else {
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
            snapshot = try await driver.read(window, query: filter)
            var controls = snapshot.clickableControls(near: focus)
            if controls.isEmpty, filter != nil {
                filter = nil
                snapshot = try await driver.read(window, query: nil)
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
        let action = try snapshot.action(.click, arguments: ["element": .number(Double(index))], autonomous: autonomous)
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
                return true
            })
        guard authorized else { return .declined }
        var fresh = try await driver.read(window, query: nil)
        if let filter, fresh.truncated, !fresh.containsElement(at: index) {
            fresh = try await driver.read(window, query: filter)
        }
        guard let input = try? action.input(in: fresh) else {
            throw ClickFailure(errorDescription: "The control changed. Nothing was clicked.")
        }
        try await validate()
        do {
            var revision = changes?.revision
            let result = try await driver.send(action.tool, arguments: input, to: window, matching: action, prepare: prepareInput, validate: validate)
            for delay in [0, 60, 120, 180] {
                try Task.checkCancellation()
                if delay > 0 {
                    guard let changes, let revision else { break }
                    try await changes.wait(after: revision, timeout: .milliseconds(delay))
                }
                revision = changes?.revision
                let after = try await driver.read(window, query: nil)
                try Task.checkCancellation()
                if after.changedControl(action.element, since: fresh) || result["structuredContent"]?["effect"] == "confirmed" {
                    return .clicked(label: label, appName: window.app, source: chosen.source)
                }
            }
        } catch is CancellationError {
            throw CancellationError()
        } catch let block as DesktopBlock {
            throw block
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
        focusedWindows: (@MainActor (ComputerWindow) async throws -> [ComputerWindow])? = nil,
        openApp: (String) async throws -> ComputerWindow?,
        pick: (String, [DecisionControl]) async -> ControlPickResult,
        windows: @MainActor (String) async throws -> [ComputerWindow],
        approve: @MainActor (ApprovalRequest) async -> Bool,
        dismissDialogs: (Int32) -> Bool = { _ in false },
        prepareInput: InputDelivery.Prepare = InputDelivery.windowScoped,
        terminals: TerminalAccess? = nil
    ) async throws -> LocalTaskOutcome {
        try await runTask(
            engine: engine, steps: steps, handoff: handoff, initialWindow: initialWindow, settings: settings, hideFromSharing: hideFromSharing,
            driver: CuaDriver(executable: executable), observe: observe, quickPick: quickPick, focusedWindows: focusedWindows, openApp: openApp, pick: pick, windows: windows,
            approve: approve, dismissDialogs: dismissDialogs, prepareInput: prepareInput, terminals: terminals)
    }

    static func runTask(
        engine: DecisionEngine, steps: [LocalStep], handoff: Bool = false,
        initialWindow: ComputerWindow?,
        settings: ComputerUseSettings,
        hideFromSharing: Bool,
        driver: any WindowDriver,
        observe: (ComputerWindow) -> WindowChanges? = { _ in nil },
        quickPick: Picker? = nil,
        focusedWindows: (@MainActor (ComputerWindow) async throws -> [ComputerWindow])? = nil,
        openApp: (String) async throws -> ComputerWindow?,
        pick: (String, [DecisionControl]) async -> ControlPickResult,
        windows: @MainActor (String) async throws -> [ComputerWindow],
        approve: @MainActor (ApprovalRequest) async -> Bool,
        dismissDialogs: (Int32) -> Bool = { _ in false },
        prepareInput: InputDelivery.Prepare = InputDelivery.windowScoped,
        terminals: TerminalAccess? = nil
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
            driver.stop()
        }

        func candidates(_ window: ComputerWindow) async throws -> [ComputerWindow] {
            guard settings.allows(window.bundleID) else { return [] }
            if let focusedWindows { return try await focusedWindows(window) }
            return try await windows(window.bundleID)
        }

        func current(_ window: ComputerWindow) async throws -> Bool {
            try await Self.current(window) { try await candidates(window) }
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
            submit: Bool = false, beforeInput: @MainActor () async -> Void = {}
        ) async throws -> (before: WindowSnapshot, result: JSONValue)? {
            let tools = submit ? [action.tool, "press_key"] : [action.tool]
            let approved = try await workflow.authorize(
                window: window, target: action.workflowTarget, empty: WindowSnapshot.isEmptyEditor(action.element) || window.isTerminal,
                destination: submit, current: { try await current(window) },
                review: {
                    driver.stop()
                    if settings.autonomy == .autonomous, window.isTerminal, let terminals, let command = action.parameters["text"]?.stringValue {
                        if !terminals.allows(command, in: window) {
                            let question = terminals.question("Run “\(command)” in \(window.app)", running: command, in: window)
                            guard await approve(ApprovalRequest(summary: question, verb: "Allow")) else { return false }
                        }
                        terminals.allow(command, in: window)
                    } else {
                        guard await approve(approval) else { return false }
                    }
                    try await bind(window, tools: tools)
                    return true
                })
            guard approved else { return nil }
            let before = try await driver.read(window, query: action.query)
            let input = try action.input(in: before)
            if submit, !before.showsDestination(destination, editor: action.element) { throw LocalWorkflow.stopped }
            let result = try await driver.send(action.tool, arguments: input, to: window, matching: action, prepare: prepareInput) {
                await beforeInput()
                try await validate(window)
            }
            return (before, result)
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
                let chord = (modifiers + [key]).joined(separator: "+")
                let question = label.isEmpty ? "Press \(chord) in \(window.displayName)?" : "\(label) (\(chord)) in \(window.displayName)?"
                let permitted = try await workflow.authorize(
                    window: window, target: step.operation, current: { try await current(window) },
                    review: { await approve(ApprovalRequest(summary: question, verb: "Allow")) })
                guard permitted else { return .declined }
                let newDocument = modifiers == ["cmd"] && key == "n"
                try await bind(window, tools: ["press_key"])
                let previous = newDocument ? Set(try await windows(window.bundleID).map(\.id)) : []
                var input = window.target
                input["post_action_wait"] = "none"
                input["key"] = .string(key)
                if !modifiers.isEmpty { input["modifiers"] = .array(modifiers.map(JSONValue.string)) }
                let result = try await driver.send("press_key", arguments: input, to: window, prepare: prepareInput) {
                    try await validate(window)
                    if autonomous, newDocument, dismissDialogs(window.pid) { try await validate(window) }
                }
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
                    let standaloneNonSubmit = steps.count == 1 && modifiers.isEmpty && key != "return"
                    let effect = result["structuredContent"]?["effect"]?.stringValue
                    let verified = standaloneNonSubmit
                        ? (effect == "confirmed" || effect == "unverifiable")
                        : effect == "confirmed"
                    guard verified else { throw LocalWorkflow.unverified }
                }

            case .clickControl(let target):
                try await bind(window, tools: autonomous ? ["click"] : [])
                let cold = index > 0 && steps[index - 1].operation["action"] == "open"
                let outcome = try await performClick(
                    workflow: workflow, window: window, query: target, driver: driver,
                    autonomous: autonomous, showCursor: showCursor,
                    changes: observe(window), coldLaunch: cold && window.isElectron,
                    quickPick: quickPick, pick: pick, windows: { try await candidates(window) },
                    approve: approve, prepareInput: prepareInput)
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
                try await bind(window, tools: !autonomous ? [] : submit ? ["type_text", "press_key"] : ["type_text"])
                var snapshot = try await driver.read(window, query: nil)
                var field = snapshot.findElementIndex(matching: target, textInputOnly: true)
                let needsBroader = field.map { target == nil && !snapshot.isPrimaryTextInput(at: $0) } ?? true
                if snapshot.truncated, needsBroader {
                    let inputs = try await driver.read(window, query: WindowSnapshot.textInputQuery)
                    if let broader = inputs.findElementIndex(matching: target, textInputOnly: true) {
                        snapshot = inputs
                        field = broader
                    }
                }
                guard let field else {
                    return try await partial()
                }
                let snapshotQuery = snapshot.query
                let action = try snapshot.action(
                    .type, arguments: ["element": .number(Double(field)), "text": .string(text)], autonomous: autonomous)
                let editor = action.element
                if submit {
                    guard WindowSnapshot.isEmptyEditor(editor) || window.isTerminal, snapshot.showsDestination(destination, editor: editor)
                    else { return try await partial() }
                }
                if submit || window.isTerminal, text.contains(where: \.isNewline) { return try await partial() }
                let destinationName = destination.map { " to “\($0)”" } ?? ""
                let verb = !submit ? "Type" : window.isTerminal ? "Run" : "Send"
                let approval = ApprovalRequest(summary: "\(verb) “\(text)”\(destinationName) in \(window.displayName)?", verb: verb)
                guard try await perform(action, in: window, approval: approval, submit: submit) != nil else { return .declined }
                let changes = observe(window)
                let draft = try await observeChange(driver: driver, window: window, query: snapshotQuery, changes: changes) { snapshot in
                    if !submit { return snapshot.showsInsertion(text, in: editor) }
                    return snapshot.holds(.string(text), in: editor)
                }
                if submit {
                    var key = window.target
                    key["post_action_wait"] = "none"
                    key["key"] = "return"
                    var beforeReturn: WindowSnapshot?
                    do {
                        _ = try await driver.send("press_key", arguments: key, to: window, prepare: prepareInput) {
                            try await validate(window)
                            let state = try await driver.read(window, query: snapshotQuery)
                            let updated = state.editor(matching: editor)
                            let visible = updated.map { state.showsDestination(destination, editor: $0) } ?? false
                            let value = state.holds(.string(text), in: editor) ? text : updated?["value"]?.stringValue
                            try await workflow.readback(value: value, focused: updated?["focused"] == true,
                                allowed: try await current(window) && visible)
                            beforeReturn = state
                        }
                    } catch where beforeReturn != nil && !(error is CancellationError) {
                        try await bind(window, tools: [])
                    }
                    guard let beforeReturn else { throw LocalWorkflow.stopped }
                    try await validate(window)
                    let after = try await observeChange(driver: driver, window: window, changes: changes) {
                        $0.showsSubmission(text, in: editor, since: beforeReturn)
                    }
                    guard let cleared = after.editor(matching: editor), after.showsDestination(destination, editor: cleared),
                        after.showsSubmission(text, in: editor, since: beforeReturn) else { throw LocalWorkflow.unverified }
                    receipt = true
                } else if !draft.showsInsertion(text, in: editor) {
                    throw LocalWorkflow.unverified
                }

            case .scroll(let direction):
                try await bind(window, tools: autonomous ? ["scroll"] : [])
                let snapshot = try await driver.read(window, query: nil)
                guard let field = snapshot.scrollableElementIndex() else { return try await partial() }
                let action = try snapshot.action(.scroll, arguments: ["element": .number(Double(field)), "direction": .string(direction)])
                let changes = observe(window)
                func position() async -> Double? {
                    guard let frame = WindowSnapshot.frame(of: action.element) else { return nil }
                    return await changes?.scrollPosition?(frame, direction == "down" || direction == "up")
                }
                var start: Double?
                var revision: UInt64?
                guard let scrolled = try await perform(action, in: window, approval: action.approval, beforeInput: {
                    revision = changes?.revision
                    start = await position()
                }) else { return .declined }
                if scrolled.result["structuredContent"]?["effect"] != "confirmed" {
                    func moved() async throws -> Bool {
                        if let start, let end = await position(), end != start {
                            return direction == "down" || direction == "right" ? end > start : end < start
                        }
                        let after = try await driver.read(window, query: nil)
                        return after.showsScroll(direction, in: action.element, since: scrolled.before)
                    }
                    if try await !moved() {
                        guard let changes, let revision else { throw LocalWorkflow.unverified }
                        try await changes.wait(after: revision, timeout: .milliseconds(180))
                        try await validate(window)
                        guard try await moved() else { throw LocalWorkflow.unverified }
                    }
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
        driver: any WindowDriver, window: ComputerWindow, query: String? = nil, changes: WindowChanges?, matches: (WindowSnapshot) -> Bool
    ) async throws -> WindowSnapshot {
        for delay in [60, 120, 240, 0] {
            try Task.checkCancellation()
            let revision = changes?.revision
            let snapshot = try await driver.read(window, query: query)
            guard !matches(snapshot), delay > 0, let changes, let revision else { return snapshot }
            try await changes.wait(after: revision, timeout: .milliseconds(delay))
        }
        throw LocalWorkflow.unverified
    }
}
