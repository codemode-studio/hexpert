import Foundation

/// A sign in an open window that tells whether something happened, such as a coding agent finishing.
package struct WindowWatch: Codable, Sendable, Equatable {
    package enum Sign: Codable, Sendable, Equatable {
        case disappears(String)
        case appears(String)
    }

    package struct Plan: Codable, Sendable, Equatable {
        package let windowID: UInt32
        /// What the sign belongs to when the window lists several, such as a thread's name.
        package let item: String?
        package let sign: Sign
        package let minutes: Int
        /// Text shown for as long as the work goes on. With it, the sign is a prompt the task answers each time, until the work ends.
        package var during: String? = nil
    }

    package enum Check: Equatable { case waiting, happened, ended, outOfView }

    package let plan: Plan
    package let window: ComputerWindow

    /// Throws what to pass instead when the sign can't tell a change apart in the window as it is now.
    package init(_ plan: Plan, in window: ComputerWindow, showing content: WindowContent) throws {
        self.plan = plan
        self.window = window
        let sign = plan.during.map(Sign.disappears) ?? plan.sign
        guard let places = content.places(of: sign, item: plan.item) else {
            throw ToolError("“\(plan.item ?? "")” isn't in that window. Read the window and copy the name exactly.")
        }
        switch sign {
        case .appears(let text):
            guard places.isEmpty else { throw ToolError("“\(text)” is already shown. Check whether it has already happened, or pass different text.") }
        case .disappears(let text):
            guard !places.isEmpty else {
                throw ToolError("“\(text)” isn't shown\(plan.item.map { " on the same row as “\($0)”" } ?? ""). Read the window and copy text that is there now and goes away when it's done.")
            }
            guard plan.item != nil || places.count == 1 else {
                throw ToolError("“\(text)” is in \(places.count) places. Pass item with the name of the one to watch:\n" + places.prefix(8).joined(separator: "\n"))
            }
        }
    }

    package func check(_ content: WindowContent, in current: ComputerWindow) -> Check {
        guard !content.isLoading(in: current), let places = content.places(of: plan.sign, item: plan.item) else { return .outOfView }
        if let during = plan.during {
            guard plan.item != nil || current == window else { return .outOfView }
            guard places.isEmpty else { return .happened }
            guard content.places(of: .disappears(during), item: plan.item)?.isEmpty == true else { return .waiting }
            return plan.item != nil || content.isComplete ? .ended : .outOfView
        }
        switch plan.sign {
        case .appears: return places.isEmpty ? .waiting : .happened
        case .disappears:
            guard places.isEmpty else { return .waiting }
            return plan.item != nil || (content.isComplete && current == window) ? .happened : .outOfView
        }
    }

    /// What Hexpert saw, in words.
    var change: String {
        switch plan.sign {
        case .disappears(let text): "“\(text)” is no longer shown in \(window.app)"
        case .appears(let text): "“\(text)” is now shown in \(window.app)"
        }
    }

    /// The end of the work, as a watch of its own.
    package var ending: WindowWatch? {
        plan.during.map { WindowWatch(plan: Plan(windowID: plan.windowID, item: plan.item, sign: .disappears($0), minutes: plan.minutes), window: window) }
    }

    private init(plan: Plan, window: ComputerWindow) {
        self.plan = plan
        self.window = window
    }

    func replaces(_ other: WindowWatch) -> Bool { window.isSameWindow(as: other.window) && plan.item == other.plan.item }
}

/// A window's accessibility tree as cua-driver prints it, one control per row.
package struct WindowContent: Sendable {
    private struct Row {
        let depth: Int
        let role: String
        var text: String
    }

    /// Roles that belong to one entry of a list, so a name and its state can sit in different ones.
    private static let entryRoles: Set<String> = [
        "AXRow", "AXCell", "AXLink", "AXButton", "AXMenuItem", "AXPopUpButton", "AXCheckBox", "AXRadioButton", "AXStaticText", "AXHeading", "AXImage",
    ]
    private static let pageRoles: Set<String> = ["AXWindow", "AXWebArea"]

    package let tree: String
    /// Whether the driver returned every control, so missing text is really gone.
    package let isComplete: Bool
    private let rows: [Row]

    package init(tree: String, isComplete: Bool = true) {
        self.tree = tree
        self.isComplete = isComplete
        var rows: [Row] = []
        for line in tree.split(separator: "\n") {
            if let match = line.wholeMatch(of: /(\s*)- (?:\[\d+\] )?(AX\w+)(.*)/) {
                rows.append(Row(depth: match.1.count, role: String(match.2), text: String(match.3)))
            } else if !rows.isEmpty {
                rows[rows.count - 1].text += "\n\(line)"
            }
        }
        self.rows = rows
    }

    /// Chromium builds a page's tree on request, and shows only the window until it's ready.
    func isLoading(in window: ComputerWindow) -> Bool {
        rows.isEmpty || window.isElectron && !rows.contains { $0.role == "AXWebArea" }
    }

    /// The entries that show the sign, or nil when nothing names the item.
    func places(of sign: WindowWatch.Sign, item: String?) -> [String]? {
        var entries: [Range<Int>] = []
        if let item {
            let name = Self.plain(item)
            for index in rows.indices where !Self.pageRoles.contains(rows[index].role) && Self.plain(rows[index].text).contains(name) {
                let entry = entry(around: index)
                if entries.last?.contains(entry.lowerBound) != true { entries.append(entry) }
            }
            guard !entries.isEmpty else { return nil }
            entries = entries.filter { $0.contains { shows(sign, rows[$0].text) } }
        } else {
            for index in rows.indices where !Self.pageRoles.contains(rows[index].role) && shows(sign, rows[index].text) {
                let entry = entry(around: index)
                if entries.last?.contains(entry.lowerBound) != true { entries.append(entry) }
            }
        }
        return entries.map { String(rows[$0.lowerBound].text.trimmingCharacters(in: .whitespaces).prefix(160)) }
    }

    /// The whole list entry a row is part of.
    private func entry(around index: Int) -> Range<Int> {
        guard Self.entryRoles.contains(rows[index].role) else { return index..<index + 1 }
        var top = index
        while let parent = rows[..<top].lastIndex(where: { $0.depth < rows[top].depth }), Self.entryRoles.contains(rows[parent].role) {
            top = parent
        }
        let end = rows[(top + 1)...].firstIndex { $0.depth <= rows[top].depth } ?? rows.endIndex
        return top..<end
    }

    private func shows(_ sign: WindowWatch.Sign, _ text: String) -> Bool {
        let (marker, ignoresNumbers) = switch sign {
        case .disappears(let marker): (marker, true)
        case .appears(let marker): (marker, false)
        }
        let whole = Self.words(marker)
        let named = ignoresNumbers ? Self.withoutNumbers(whole) : whole
        let wanted = named.isEmpty ? whole : named
        guard !wanted.isEmpty else { return false }
        return text.split(whereSeparator: { "\"()[]{},;·•|=\n—–".contains($0) }).contains { part in
            let words = Self.words(String(part))
            // One word such as "Working" also turns up inside sentences, so it has to stand on its own.
            return words == wanted || Self.withoutNumbers(words) == wanted
                || wanted.count > 1 && " \(words.joined(separator: " ")) ".contains(" \(wanted.joined(separator: " ")) ")
        }
    }

    private static func plain(_ text: String) -> String {
        text.lowercased().split(whereSeparator: \.isWhitespace).joined(separator: " ")
    }

    private static func words(_ text: String) -> [String] {
        text.lowercased().split(whereSeparator: \.isWhitespace)
            .map { $0.trimmingCharacters(in: .alphanumerics.union(["%"]).inverted) }.filter { !$0.isEmpty }
    }

    /// Drops times and counts around a state, as in "Working 1h 50m".
    private static func withoutNumbers(_ words: [String]) -> [String] {
        func isNumber(_ word: String) -> Bool { word.wholeMatch(of: /\d[\d.,:]*(?:h|m|s|d|ms|min|sec|%)?/) != nil }
        return Array(words.drop(while: isNumber).reversed().drop(while: isNumber).reversed())
    }
}

extension WindowContent {
    private static let maxElements = 2_000

    /// Reads a window without bringing it forward or allowing any input.
    @MainActor package static func read(_ window: ComputerWindow, helper: URL) async throws -> WindowContent {
        let driver = CuaDriver(executable: helper)
        try await driver.start(window: window, inputs: [], showCursor: false)
        defer { driver.stop() }
        var arguments = window.target
        arguments["include_screenshot"] = false
        arguments["tree_format"] = "both"
        arguments["max_elements"] = .number(Double(maxElements))
        let state = try await driver.call("get_window_state", arguments: arguments)["structuredContent"]
        guard let state, state["window_id"] == window.target["window_id"], let tree = state["tree_markdown"]?.stringValue else {
            throw ToolError("Couldn't read that window. Check Accessibility in Settings › Mac Control.")
        }
        return WindowContent(tree: tree, isComplete: state["truncated"] != true)
    }
}
