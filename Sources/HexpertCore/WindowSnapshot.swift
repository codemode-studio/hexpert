import Foundation

struct WindowSnapshot {
    /// Terminal reports its session as display text with no token, so input for it goes to the window instead of an element.
    private static let sessionToken = "session"
    private static let sessionIndex = 1000
    /// Role query that walks past large sidebars and panels in cua-driver to find text inputs anywhere in a window.
    static let textInputQuery = "AXTextArea|AXTextField|AXComboBox"
    static let maxTreeCharacters = 30_000

    static let stale = ToolError("The control changed or expired. Read the window again.")
    let id = String(UUID().uuidString.prefix(12))
    let window: ComputerWindow
    let query: String?
    private let tree: String
    private let elements: [JSONValue]
    private let observations: [JSONValue]
    private let revision: JSONValue?
    let truncated: Bool

    init(window: ComputerWindow, query: String?, state: JSONValue?, previous: WindowSnapshot? = nil) throws {
        guard let state, state["pid"] == window.target["pid"], state["window_id"] == window.target["window_id"],
            var tree = state["tree_markdown"]?.stringValue ?? state["tree_diff"]?.stringValue,
            var rawElements = state["elements"]?.arrayValue
        else { throw ToolError("Couldn't read that window. Check Accessibility in Settings › Mac Control.") }
        self.window = window
        self.query = query
        if window.isTerminal, !rawElements.contains(where: { $0["role"] == "AXTextArea" }) {
            let sessions = (state["observations"]?.arrayValue ?? []).filter { $0["role"] == "AXTextArea" }
            if sessions.count == 1, let session = sessions.first {
                rawElements.append([
                    "element_index": .number(Double(Self.sessionIndex)), "role": "AXTextArea", "element_token": .string(Self.sessionToken),
                    "label": session["label"] ?? .null, "value": session["value"] ?? "", "focused": true,
                ])
                if let row = tree.range(of: "- AXTextArea") { tree.replaceSubrange(row, with: "- [\(Self.sessionIndex)] AXTextArea") }
            }
        }
        let clippedTree: Bool
        if window.isTerminal && tree.count > 8_000 {
            self.tree = "\(tree.prefix(1_000))\n… earlier output omitted …\n\(tree.suffix(7_000))"
            clippedTree = true
        } else if tree.count > Self.maxTreeCharacters {
            self.tree = "\(tree.prefix(Self.maxTreeCharacters))\n… tree truncated; pass query (supports a|b, matching role or label) to search the whole window."
            clippedTree = true
        } else {
            self.tree = tree
            clippedTree = false
        }
        if state["elements_complete"] == false, let previous, previous.window == window {
            // `since: "latest"` returns only diff rows and a new snapshot_id; rebase unchanged elements so tokens stay valid.
            let snapshotID = state["snapshot_id"]?.stringValue
            var byIndex: [Int: JSONValue] = [:]
            for item in previous.elements {
                guard case .object(var dict) = item, case .number(let n) = dict["element_index"], let idx = Int(exactly: n) else { continue }
                if let snapshotID { dict["element_token"] = .string("\(snapshotID):\(idx)") }
                byIndex[idx] = .object(dict)
            }
            for item in rawElements {
                if case .number(let n) = item["element_index"], let idx = Int(exactly: n) {
                    byIndex[idx] = item
                }
            }
            self.elements = byIndex.keys.sorted().compactMap { byIndex[$0] }
        } else {
            self.elements = rawElements
        }
        observations = state["observations"]?.arrayValue ?? []
        revision = state["ui_tree_revision"]
        truncated = state["truncated"] == true || clippedTree
    }

    var diffTree: String { tree }

    private static let fieldRoles = ["AXTextArea", "AXTextField", "AXComboBox"]

    /// Text Hexpert typed. Finding it again in its own field shows nothing about what the app did with it.
    struct TypedText {
        let text: String
        let field: JSONValue
        let window: ComputerWindow
        var submitted = false
    }

    private func isEcho(_ item: JSONValue, of typed: TypedText) -> Bool {
        var next: JSONValue? = item
        for _ in 0...elements.count {
            guard let element = next else { return false }
            if let role = element["role"]?.stringValue, Self.fieldRoles.contains(role) {
                return window != typed.window
                    || (element["role"] == typed.field["role"] && Self.displayLabel(of: element) == Self.displayLabel(of: typed.field))
            }
            next = element["parent_index"].flatMap { index in elements.first { $0["element_index"] == index } }
        }
        return false
    }

    func hasOutput(_ expected: String, named label: String?, field: JSONValue?, ignoring typed: TypedText? = nil) -> Bool {
        if window.isTerminal { return field.map { showsInsertion(expected, in: $0) } ?? false }
        let roles = ["AXStaticText"] + Self.fieldRoles
        return (elements + observations).contains { item in
            guard let role = item["role"]?.stringValue, roles.contains(role),
                item["secure"] != true, item["subrole"] != "AXSecureTextField",
                let value = item["value"]?.stringValue else { return false }
            if let field {
                guard item["role"] == field["role"], item["element_index"] == field["element_index"],
                    item["automation_id"] == field["automation_id"] else { return false }
            }
            if let label, Self.displayLabel(of: item)?.caseInsensitiveCompare(label) != .orderedSame { return false }
            return value.trimmingCharacters(in: .whitespacesAndNewlines) == expected && !(typed.map { isEcho(item, of: $0) } ?? false)
        }
    }

    /// Names never satisfy `hasOutput`, which compares the text a window shows.
    func namesControl(_ text: String) -> Bool {
        (elements + observations).contains {
            $0["role"] != "AXStaticText" && Self.displayLabel(of: $0)?.caseInsensitiveCompare(text) == .orderedSame
        }
    }

    var hasTextArea: Bool {
        elements.contains { $0["role"]?.stringValue == "AXTextArea" && $0["enabled"] != false }
    }

    func isPrimaryTextInput(at index: Int) -> Bool {
        guard let element = elements.first(where: { $0["element_index"] == .number(Double(index)) }) else { return false }
        return element["focused"] == true || element["role"]?.stringValue == "AXTextArea"
    }

    func editor(matching original: JSONValue) -> JSONValue? {
        let matches = elements.filter {
            $0["role"] == original["role"] && $0["element_index"] == original["element_index"]
                && $0["automation_id"] == original["automation_id"] && $0["parent_index"] == original["parent_index"]
                && $0["enabled"] != false && $0["secure"] != true && $0["subrole"] != "AXSecureTextField"
                && $0["role"] != "AXSecureTextField"
        }
        return matches.count == 1 ? matches.first : nil
    }

    func showsDestination(_ name: String?, editor: JSONValue) -> Bool {
        guard let name else { return true }
        let destination = name.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        guard !destination.isEmpty else { return false }
        let editorNames = ["placeholder", "title", "label", "description"].compactMap { editor[$0]?.stringValue?.lowercased() }
        return ([window.title.lowercased()] + titles + editorNames).contains { Self.title($0, names: destination) }
    }

    func showsInsertion(_ text: String, in field: JSONValue) -> Bool {
        guard let value = editor(matching: field)?["value"]?.stringValue else { return false }
        let before = field["value"]?.stringValue ?? ""
        return value != before && value.ranges(of: text).count > before.ranges(of: text).count
    }

    /// The text of the terminal session with the keyboard, or of every session when none says it has it.
    var sessions: [String] {
        let all = (elements + observations).filter { $0["role"] == "AXTextArea" }
        let focused = all.filter { $0["focused"] == true }
        return (focused.isEmpty ? all : focused).compactMap { $0["value"]?.stringValue }
    }

    /// Whether the focused field holds exactly this draft. A terminal keeps the session before it, so there the text must be new.
    func holds(_ draft: JSONValue?, in field: JSONValue) -> Bool {
        guard let current = editor(matching: field), current["focused"] == true else { return false }
        if current["value"] == draft { return true }
        guard window.isTerminal, draft != field["value"], let text = draft?.stringValue else { return false }
        return showsInsertion(text, in: field)
    }

    func showsSubmission(_ text: String, in field: JSONValue, since before: WindowSnapshot) -> Bool {
        if window.isTerminal, let current = editor(matching: field) {
            return current["value"] != before.editor(matching: field)?["value"]
        }
        guard let current = editor(matching: field), Self.isEmptyEditor(current), !truncated, !before.truncated else { return false }
        func occurrences(_ snapshot: WindowSnapshot) -> Int {
            (snapshot.elements + snapshot.observations).count { item in
                item["role"] == "AXStaticText" && item["secure"] != true
                    && (item["value"] == .string(text) || Self.displayLabel(of: item) == text)
            }
        }
        return occurrences(self) > occurrences(before)
    }

    func hasFocus(at index: Int) -> Bool {
        elements.contains { $0["element_index"] == .number(Double(index)) && $0["focused"] == true }
    }

    func findElementIndex(matching query: String?, textInputOnly: Bool) -> Int? {
        func plain(_ text: String) -> String { text.lowercased().replacing("…", with: "...") }
        let needle = (query?.trimmingCharacters(in: .whitespacesAndNewlines)).map(plain)
        let candidates = elements.filter { el in
            guard el["enabled"] != false, let role = el["role"]?.stringValue,
                role != "AXWindow", role != "AXMenuBar",
                el["subrole"] != "AXSecureTextField", el["secure"] != true, role != "AXSecureTextField"
            else { return false }
            if textInputOnly {
                return ["AXTextField", "AXTextArea", "AXComboBox"].contains(role) || el["in_web_content"] == true
            }
            return true
        }
        if let needle, !needle.isEmpty {
            var terms = needle.split(separator: "|").map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
            if !textInputOnly {
                let expanded = terms.flatMap { term -> [String] in
                    switch term {
                    case "new message", "new chat", "new email", "new conversation":
                        return [term, "compose"]
                    case "compose":
                        return [term, "new message"]
                    default:
                        return [term]
                    }
                }
                terms = expanded
            }
            func matchesLabel(_ text: String, term: String) -> Bool {
                if textInputOnly { return text.contains(term) }
                let separators = "·•|—–\n"
                return text.ranges(of: term).contains { range in
                    let before = text[..<range.lowerBound].trimmingCharacters(in: .whitespaces).last
                    let after = text[range.upperBound...].trimmingCharacters(in: .whitespaces).first
                    return before.map(separators.contains) != false && after.map(separators.contains) != false
                }
            }
            func score(_ el: JSONValue) -> Int {
                var texts = ["label", "title", "description", "placeholder"].compactMap { el[$0]?.stringValue }.map(plain)
                // Some browsers report the placeholder of an empty box as its text.
                if textInputOnly, let value = el["value"]?.stringValue, value.count <= 80 { texts.append(plain(value)) }
                var best = 0
                for text in texts {
                    for term in terms {
                        if text == term { best = max(best, 100) }
                        else if matchesLabel(text, term: term) { best = max(best, text.hasPrefix(term) ? 70 : 50) }
                    }
                }
                if textInputOnly, ["AXTextField", "AXTextArea", "AXComboBox"].contains(el["role"]?.stringValue ?? "") {
                    best += best > 0 ? 20 : 0
                }
                if !textInputOnly,
                    ["AXButton", "AXMenuItem", "AXLink", "AXTabButton", "AXPopUpButton", "AXCheckBox", "AXRadioButton"]
                        .contains(el["role"]?.stringValue ?? "")
                {
                    best += best > 0 ? 15 : 0
                }
                return best
            }
            let matches = candidates.map { ($0, score($0)) }.filter { $0.1 > 0 }
            guard let top = matches.map({ $0.1 }).max() else { return nil }
            let tied = matches.filter { $0.1 == top }.map { $0.0 }
            let choices = textInputOnly && tied.count > 1 ? tied.filter { $0["focused"] == true } : tied
            guard choices.count == 1, case .number(let n) = choices.first?["element_index"] else { return nil }
            return Int(exactly: n)
        }
        if textInputOnly && (needle == nil || needle?.isEmpty == true) {
            let inputs = candidates.filter { el in
                guard ["AXTextField", "AXTextArea", "AXComboBox"].contains(el["role"]?.stringValue ?? "") else { return false }
                let subrole = el["subrole"]?.stringValue ?? ""
                if subrole == "AXSearchField" { return false }
                let text = ["label", "title", "description", "placeholder"]
                    .compactMap { el[$0]?.stringValue?.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() }
                if text.contains(where: { $0 == "search" || $0.hasPrefix("search ") || $0 == "find" || $0 == "to:" || $0.hasPrefix("to:") }) {
                    return false
                }
                return true
            }
            func rank(_ el: JSONValue) -> Int {
                let role = el["role"]?.stringValue ?? ""
                let subrole = el["subrole"]?.stringValue ?? ""
                let focused = el["focused"] == true
                let text = ["label", "title", "description", "placeholder"]
                    .compactMap { el[$0]?.stringValue?.lowercased() }.joined(separator: " ")
                let isSecondary = subrole == "AXSearchField" || text.contains("search") || text.contains("find")
                    || text == "to:" || text.hasPrefix("to:")
                let isCompose = text.contains("message") || text.contains("write") || text.contains("reply") || text.contains("compose")
                let tier: Int
                if focused && role != "AXComboBox" && !isSecondary {
                    tier = 6
                } else if role == "AXTextArea" {
                    tier = 5
                } else if role == "AXTextField" && isCompose && !isSecondary {
                    tier = 4
                } else if role == "AXTextField" && !isSecondary {
                    tier = 3
                } else if role == "AXTextField" {
                    tier = 2
                } else if focused {
                    tier = 1
                } else {
                    tier = 0
                }
                return tier
            }
            let ranked = inputs.map { ($0, rank($0)) }
            guard let top = ranked.map({ $0.1 }).max(), top > 0 else { return nil }
            let best = ranked.filter { $0.1 == top }
            guard best.count == 1, case .number(let n) = best.first?.0["element_index"] else { return nil }
            return Int(exactly: n)
        }
        return nil
    }

    var result: JSONValue {
        ["snapshot": .string(id), "window": window.summary, "tree": .string(tree), "truncated": .bool(truncated)]
    }

    static func isPlaceholderOnly(_ element: JSONValue) -> Bool {
        guard let placeholder = element["placeholder"]?.stringValue, !placeholder.isEmpty else { return false }
        guard let value = element["value"]?.stringValue else { return true }
        return value == placeholder
    }

    /// Web editors can report an empty box as a line break, or as holding its own placeholder or label. `name` is what the
    /// caller knows the box by.
    static func isEmptyEditor(_ element: JSONValue, named name: String? = nil) -> Bool {
        guard let value = element["value"]?.stringValue else { return isPlaceholderOnly(element) }
        let text = value.trimmingCharacters(in: .whitespacesAndNewlines.union(.init(charactersIn: "\u{200B}\u{FEFF}")))
        if text.isEmpty { return true }
        let names = ["placeholder", "description", "title", "label"].compactMap { element[$0]?.stringValue } + [name].compactMap(\.self)
        return names.contains { $0.trimmingCharacters(in: .whitespacesAndNewlines).localizedCaseInsensitiveCompare(text) == .orderedSame }
    }

    static func displayLabel(of element: JSONValue) -> String? {
        ["title", "description", "placeholder", "label"].compactMap { element[$0]?.stringValue }
            .first { !$0.isEmpty }?.split(whereSeparator: \.isWhitespace).joined(separator: " ")
    }

    func conflicts(with destination: String, clicking control: JSONValue? = nil) -> Bool {
        guard !destination.isEmpty else { return false }
        func parts(_ label: String) -> [String] {
            label.split(whereSeparator: { "·•|—–\n".contains($0) }).map {
                $0.folding(options: [.caseInsensitive, .diacriticInsensitive], locale: nil)
                    .split { !$0.isLetter && !$0.isNumber }.joined(separator: " ")
            }
        }
        func longerName(_ part: String) -> Bool {
            part.hasPrefix(destination + " ") || part.contains(" in " + destination + " ")
        }
        if let control {
            let label = Self.displayLabel(of: control) ?? ""
            let primary = label.prefix { !"·•".contains($0) }
            return parts(String(primary)).contains(where: longerName)
        }
        let headings = elements.compactMap { item -> String? in
            guard item["role"] == "AXHeading" || item["role"] == "AXStaticText",
                  let label = Self.displayLabel(of: item) else { return nil }
            let fields = parts(label)
            return item["role"] == "AXHeading" || fields.count > 1 ? fields.first : nil
        }
        if headings.contains(destination) { return false }
        if headings.contains(where: longerName) { return true }
        return ([window.title] + titles).flatMap(parts).contains(where: longerName)
    }

    private static func title(_ title: String, names name: String) -> Bool {
        title.ranges(of: name).contains { range in
            let before = range.lowerBound == title.startIndex ? nil : title[title.index(before: range.lowerBound)]
            let after = range.upperBound == title.endIndex ? nil : title[range.upperBound]
            return !(before?.isLetter ?? false) && !(before?.isNumber ?? false) && !(after?.isLetter ?? false) && !(after?.isNumber ?? false)
        }
    }

    /// The window's own title and its web page's title, which name the open thread, channel or document in most apps.
    private var titles: [String] {
        elements.compactMap { element in
            guard ["AXWindow", "AXWebArea"].contains(element["role"]?.stringValue ?? "") else { return nil }
            return Self.displayLabel(of: element)?.lowercased()
        }
    }

    /// With a focused element's frame, nearer controls come first, so a composer's buttons beat a long sidebar.
    func clickableControls(near focus: CGRect? = nil) -> [DecisionControl] {
        let controls: [(control: DecisionControl, frame: CGRect?)] = elements.compactMap { element in
            guard case .number(let number) = element["element_index"], let index = Int(exactly: number),
                element["enabled"] != false, let role = element["role"]?.stringValue,
                role != "AXWindow", role != "AXMenuBar",
                element["subrole"] != "AXSecureTextField", element["secure"] != true, role != "AXSecureTextField",
                let label = Self.displayLabel(of: element), !label.isEmpty, label.count <= 120
            else { return nil }
            return (DecisionControl(index: index, label: label, role: role), Self.frame(of: element))
        }
        guard let focus else { return controls.map(\.control) }
        func distance(_ frame: CGRect?) -> CGFloat {
            guard let frame else { return .greatestFiniteMagnitude }
            return hypot(frame.midX - focus.midX, frame.midY - focus.midY)
        }
        return controls.enumerated()
            .sorted { (distance($0.element.frame), $0.offset) < (distance($1.element.frame), $1.offset) }
            .map(\.element.control)
    }

    static func frame(of element: JSONValue) -> CGRect? {
        guard case .number(let x) = element["frame"]?["x"], case .number(let y) = element["frame"]?["y"],
            case .number(let w) = element["frame"]?["w"], case .number(let h) = element["frame"]?["h"]
        else { return nil }
        return CGRect(x: x, y: y, width: w, height: h)
    }

    func containsElement(at index: Int) -> Bool {
        elements.contains { $0["element_index"] == .number(Double(index)) }
    }

    private struct Output: Hashable {
        let role: String
        let name: String
    }

    private func outputs(in parent: JSONValue) -> [Output: [String]] {
        let displays = Set(elements.compactMap { element -> JSONValue? in
            guard element["role"] == "AXScrollArea", element["parent_index"] == parent,
                element["secure"] != true else { return nil }
            return element["element_index"]
        })
        var values: [Output: [String]] = [:]
        for item in elements + observations {
            guard let role = item["role"]?.stringValue, let container = item["parent_index"],
                item["secure"] != true, item["subrole"] != "AXSecureTextField",
                let value = item["value"]?.stringValue,
                let name = Self.displayLabel(of: item) ?? item["automation_id"]?.stringValue,
                !name.isEmpty, name != value else { continue }
            switch role {
            case "AXStaticText" where displays.contains(container): break
            case "AXTextField", "AXTextArea", "AXComboBox":
                guard container == parent || displays.contains(container) else { continue }
            default: continue
            }
            values[Output(role: role, name: name), default: []].append(value)
        }
        return values
    }

    func changedControl(_ original: JSONValue, since before: WindowSnapshot) -> Bool {
        guard window == before.window, !elements.isEmpty else { return false }
        if query == before.query, !truncated, !before.truncated {
            let surfaces = ["AXSheet", "AXDialog", "AXDrawer", "AXPopover", "AXTextArea", "AXWebArea"]
            for role in surfaces {
                let count = elements.count { $0["role"]?.stringValue == role }
                if count > before.elements.count(where: { $0["role"]?.stringValue == role }) { return true }
            }
        }
        let matches = elements.filter { $0["role"] == original["role"] && Self.displayLabel(of: $0) == Self.displayLabel(of: original) }
        if matches.isEmpty { return !truncated }
        guard matches.count == 1, let current = matches.first else { return false }
        if ["enabled", "selected", "expanded", "value", "checked"].contains(where: { current[$0] != original[$0] }) {
            return true
        }
        if let name = Self.displayLabel(of: original)?.lowercased() {
            let parts = [name] + name.split(separator: ",").map { $0.trimmingCharacters(in: .whitespaces) }
            if titles.contains(where: { title in parts.contains { $0.count >= 3 && Self.title(title, names: $0) } }) { return true }
            if query == before.query, !truncated, !before.truncated {
                func echoes(in snapshot: WindowSnapshot) -> Int {
                    snapshot.elements.count { element in
                        element["role"] != original["role"] && parts.contains { $0.count >= 3 && Self.displayLabel(of: element)?.lowercased() == $0 }
                    }
                }
                if echoes(in: self) > echoes(in: before) { return true }
            }
        }
        guard query == nil, before.query == nil, !truncated, !before.truncated,
            case .number(let index) = original["parent_index"], current["parent_index"] == .number(index)
        else { return false }
        let prior = before.outputs(in: .number(index))
        return outputs(in: .number(index)).contains { key, values in
            guard values.count == 1, let earlier = prior[key], earlier.count == 1 else { return false }
            return values != earlier
        }
    }

    func showsScroll(_ direction: String, in area: JSONValue, since before: WindowSnapshot) -> Bool {
        guard window == before.window, let index = area["element_index"],
            let current = elements.first(where: { $0["element_index"] == index }),
            current["role"] == area["role"], current["frame"] == area["frame"] else { return false }
        let vertical = direction == "down" || direction == "up"
        let forward = direction == "down" || direction == "right"
        let content = ["AXTextArea", "AXImage", "AXStaticText", "AXWebArea", "AXRow", "AXCell"]
        for item in elements where item["parent_index"] == index {
            guard let role = item["role"]?.stringValue, content.contains(role) || role == "AXScrollBar",
                let frame = Self.frame(of: item), let original = before.elements.first(where: {
                    $0["element_index"] == item["element_index"] && $0["role"] == item["role"]
                        && $0["parent_index"] == index && $0["automation_id"] == item["automation_id"]
                }), let prior = Self.frame(of: original) else { continue }
            if role == "AXScrollBar" {
                guard vertical == (frame.height > frame.width), let start = original["value"]?.stringValue.flatMap(Double.init),
                    let end = item["value"]?.stringValue.flatMap(Double.init) else { continue }
                if forward ? end > start : end < start { return true }
            } else if frame.size == prior.size, item["value"] == original["value"], item["label"] == original["label"] {
                let delta = vertical ? frame.minY - prior.minY : frame.minX - prior.minX
                if forward ? delta < -1 : delta > 1 { return true }
            }
        }
        return false
    }

    func scrollableElementIndex() -> Int? {
        let preferredRoles = ["AXScrollArea", "AXWebArea", "AXOutline", "AXTable", "AXList", "AXGroup", "AXWindow"]
        func inToolbar(_ element: JSONValue) -> Bool {
            var parent = element["parent_index"]
            for _ in 0..<elements.count {
                guard let index = parent, let next = elements.first(where: { $0["element_index"] == index }) else { return false }
                if next["role"] == "AXToolbar" { return true }
                parent = next["parent_index"]
            }
            return false
        }
        for wanted in preferredRoles {
            if let el = elements.first(where: {
                $0["role"]?.stringValue == wanted && $0["enabled"] != false
                    && $0["subrole"] != "AXSecureTextField" && $0["secure"] != true && !inToolbar($0)
            }), case .number(let n) = el["element_index"], let idx = Int(exactly: n) {
                return idx
            }
        }
        return nil
    }

    private func control(_ arguments: JSONValue) throws -> JSONValue {
        guard case .number(let index) = arguments["element"], Int(exactly: index) != nil,
            let element = elements.first(where: { $0["element_index"] == .number(index) }),
            element["enabled"] != false, let role = element["role"]?.stringValue
        else { throw Self.stale }
        guard element["subrole"] != "AXSecureTextField", element["secure"] != true, role != "AXSecureTextField" else {
            throw DesktopBlock.password
        }
        return element
    }

    func highlight(_ arguments: JSONValue, in fresh: WindowSnapshot) throws -> CGRect {
        let original = try control(arguments)
        guard fresh.window == window, original["role"] != "AXWindow", original["role"] != "AXMenuBar",
            let frame = original["frame"], case .number(let x) = frame["x"], case .number(let y) = frame["y"],
            case .number(let w) = frame["w"], case .number(let h) = frame["h"], w > 0, h > 0
        else { throw ToolError("Choose a visible control in that window.") }
        _ = try fresh.token(for: original)
        return CGRect(x: x, y: y, width: w, height: h)
    }

    private func token(for element: JSONValue) throws -> String {
        guard case .object(var expected) = element,
            let current = elements.first(where: { $0["element_index"] == element["element_index"] }),
            let token = current["element_token"]?.stringValue, !token.isEmpty
        else { throw Self.stale }
        // Cua issues a new token on each read. All other fields, including the URL and frame, must still match.
        expected["element_token"] = .string(token)
        // A running command keeps printing into the session, so its text and size never settle.
        if window.isTerminal, current["role"] == "AXTextArea" {
            for key in ["value", "label", "frame"] { expected[key] = current[key] }
        }
        guard current == .object(expected) else { throw Self.stale }
        return token
    }

    func action(_ tool: ComputerMCP.Tool, arguments: JSONValue, autonomous: Bool = false) throws -> Action {
        let element = try control(arguments)
        guard let role = element["role"]?.stringValue else { throw Self.stale }
        let label = Self.displayLabel(of: element)
        let target = window.displayName
        switch tool {
        case .click:
            guard role != "AXWindow", element["element_token"] != .string(Self.sessionToken) else {
                throw ToolError("Choose a control inside the window.")
            }
            let display: String
            if let label, !label.isEmpty, label.count <= 120 {
                display = label
            } else if autonomous {
                display = label.map { String($0.prefix(120)) } ?? role
            } else {
                throw ToolError("Choose a named control that Hexpert can show for approval.")
            }
            return Action(
                tool: "click", element: element, query: query,
                approval: ApprovalRequest(summary: "Click “\(display)” in \(target)?", verb: "Click"))
        case .type:
            let maxChars = autonomous ? 1000 : 240
            let maxBytes = autonomous ? 4000 : 960
            let forbidden = autonomous
                ? CharacterSet.controlCharacters.subtracting(CharacterSet(charactersIn: "\n\r\t"))
                : CharacterSet.controlCharacters.union(.newlines)
            guard ["AXTextField", "AXTextArea", "AXComboBox"].contains(role) || (autonomous && element["in_web_content"] == true),
                let text = arguments["text"]?.stringValue,
                !text.isEmpty, text.count <= maxChars, text.utf8.count <= maxBytes,
                text.rangeOfCharacter(from: forbidden) == nil
            else {
                throw ToolError(autonomous
                    ? "Choose a text field and pass up to 1000 characters."
                    : "Choose a text field and pass one line of up to 240 characters.")
            }
            let field = label.flatMap { $0 == element["value"]?.stringValue ? nil : " into “\($0.prefix(60))”" } ?? ""
            let approval = ApprovalRequest(summary: "Type “\(text)”\(field) in \(target)?", verb: "Type")
            if !autonomous, window.isElectron, element["in_web_content"] == true {
                // Cua refuses background typing in Electron. set_value replaces the whole field.
                guard role != "AXComboBox", Self.isEmptyEditor(element) else {
                    throw ToolError("Choose an empty text field. Hexpert won’t replace a draft.")
                }
                return Action(tool: "set_value", element: element, query: query, approval: approval, parameters: ["value": .string(text)])
            }
            return Action(
                tool: "type_text", element: element, query: query, approval: approval,
                parameters: ["text": .string(text), "literal": true])
        case .scroll:
            guard let direction = arguments["direction"]?.stringValue, ["up", "down", "left", "right"].contains(direction) else {
                throw ToolError("Choose up, down, left or right.")
            }
            let amount: Int
            if let raw = arguments["amount"] {
                guard case .number(let n) = raw, let i = Int(exactly: n), (1...50).contains(i) else {
                    throw ToolError("Pass an integer scroll amount from 1 to 50.")
                }
                amount = i
            } else {
                amount = 5
            }
            return Action(
                tool: "scroll", element: element, query: query, approval: ApprovalRequest(summary: "Scroll \(direction) in \(target)?", verb: "Scroll"),
                parameters: ["direction": .string(direction), "amount": .number(Double(amount))])
        default: throw Self.stale
        }
    }

    struct Action {
        let tool: String
        let element: JSONValue
        let query: String?
        let approval: ApprovalRequest
        var parameters: [String: JSONValue] = [:]

        var workflowTarget: JSONValue {
            ["role": element["role"] ?? .null, "index": element["element_index"] ?? .null,
                "identifier": element["automation_id"] ?? .null, "label": WindowSnapshot.displayLabel(of: element).map(JSONValue.string) ?? .null]
        }

        func input(in fresh: WindowSnapshot) throws -> [String: JSONValue] {
            let token = try fresh.token(for: element)
            var input = fresh.window.target
            if token != WindowSnapshot.sessionToken {
                input["element_token"] = .string(token)
                input["ui_tree_revision"] = fresh.revision
            }
            input["post_action_wait"] = "none"
            input.merge(parameters) { current, _ in current }
            return input
        }
    }
}
