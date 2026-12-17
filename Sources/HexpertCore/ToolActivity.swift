struct ToolActivity {
    private var calls: [(id: String, label: String)] = []

    var current: String? { calls.last?.label }

    mutating func track(_ id: String, tool: String?) {
        let label = Self.label(for: tool)
        if let index = calls.firstIndex(where: { $0.id == id }) {
            calls[index].label = label
        } else {
            calls.append((id, label))
        }
    }

    mutating func finish(_ id: String) {
        calls.removeAll { $0.id == id }
    }

    private static func label(for name: String?) -> String {
        guard let name else { return "Working…" }
        if let action = ActionsMCP.Tool(rawValue: name) {
            return switch action {
            case .findFiles: "Searching Spotlight…"
            case .listFolder: "Reading a folder…"
            case .open: "Opening…"
            case .createFolder: "Creating a folder…"
            case .moveFiles: "Moving files…"
            case .copyFiles: "Copying files…"
            case .zipFiles: "Compressing files…"
            case .trashFiles: "Moving to Trash…"
            case .findContact: "Looking up a contact…"
            case .draftEmail: "Drafting an email…"
            case .draftMessage: "Drafting a message…"
            case .sendMessage: "Preparing a message…"
            case .listShortcuts: "Finding shortcuts…"
            case .runShortcut: "Running a shortcut…"
            }
        }
        if let action = ComputerMCP.Tool(rawValue: name) {
            return switch action {
            case .windows: "Finding windows…"
            case .focus: "Switching window…"
            case .read: "Reading a window…"
            case .highlight: "Highlighting a control…"
            case .screenshot: "Looking at a window…"
            case .click, .clickPoint: "Clicking…"
            case .type: "Typing…"
            case .key: "Pressing keys…"
            case .scroll: "Scrolling…"
            case .drag: "Dragging…"
            case .batch: "Driving app…"
            }
        }
        return switch name {
        case "meeting_status": "Checking the meeting…"
        case "record_meeting": "Requesting recording…"
        case "stop_meeting": "Requesting a stop…"
        case "list_meetings": "Finding meetings…"
        case "search_transcripts": "Searching transcripts…"
        case "get_transcript", "get_meeting_notes", "get_chapters": "Reading a meeting…"
        default: "Working…"
        }
    }
}
