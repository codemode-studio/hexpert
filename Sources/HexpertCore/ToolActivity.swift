public enum ToolChannel: Equatable, Hashable, Sendable {
    case macIntegration(MacIntegration)
    case computerUse
    case meetings

    public var isMacIntegration: Bool {
        if case .macIntegration = self { true } else { false }
    }

    public var title: String {
        switch self {
        case .macIntegration(let integration): integration.name
        case .computerUse: "Computer Use"
        case .meetings: "Meetings"
        }
    }

    public var symbol: String {
        switch self {
        case .macIntegration(let integration):
            switch integration {
            case .finder: "folder.fill"
            case .spotlight: "magnifyingglass"
            case .contacts: "person.crop.circle.fill"
            case .mail: "envelope.fill"
            case .messages: "message.fill"
            case .shortcuts: "command"
            }
        case .computerUse: "cursorarrow.motionlines"
        case .meetings: "waveform"
        }
    }
}

public struct ToolActivity {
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

    public static func channel(for toolName: String?) -> ToolChannel? {
        guard let toolName else { return nil }
        if let action = ActionsMCP.Tool(rawValue: toolName) { return action.integration.map(ToolChannel.macIntegration) }
        if ComputerMCP.Tool(rawValue: toolName) != nil { return .computerUse }
        if ["meeting_status", "record_meeting", "stop_meeting", "list_meetings", "search_transcripts",
            "get_transcript", "get_meeting_notes", "get_chapters"].contains(toolName) {
            return .meetings
        }
        return nil
    }

    public static func channel(forActivity label: String?) -> ToolChannel? {
        guard let label else { return nil }
        switch label {
        case "Searching Spotlight…": return .macIntegration(.spotlight)
        case "Reading a folder…", "Opening…", "Creating a folder…", "Moving files…",
            "Copying files…", "Compressing files…", "Moving to Trash…":
            return .macIntegration(.finder)
        case "Looking up a contact…": return .macIntegration(.contacts)
        case "Drafting an email…": return .macIntegration(.mail)
        case "Drafting a message…", "Preparing a message…": return .macIntegration(.messages)
        case "Finding shortcuts…", "Running a shortcut…": return .macIntegration(.shortcuts)
        case "Finding windows…", "Switching window…", "Reading a window…", "Highlighting a control…",
            "Looking at a window…", "Zooming in…", "Clicking…", "Hovering…", "Typing…", "Pressing keys…",
            "Scrolling…", "Dragging…", "Opening menu…", "Resizing window…", "Driving app…":
            return .computerUse
        case "Checking the meeting…", "Requesting recording…", "Requesting a stop…",
            "Finding meetings…", "Searching transcripts…", "Reading a meeting…":
            return .meetings
        default:
            return nil
        }
    }

    static func label(for name: String?) -> String {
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
            case .askUser: "Asking you…"
            case .planSetup: "Checking setup…"
            case .learnHabit: "Learning a habit…"
            case .forgetHabit: "Forgetting a habit…"
            case .watchWindow: "Setting up a watch…"
            case .scheduleTask: "Scheduling…"
            case .listMonitors: "Checking what’s running…"
            case .stopMonitor: "Stopping it…"
            case .goIdle: "Going idle…"
            case .learnWord: "Learning a name…"
            case .startAnnotation: "Starting an annotation…"
            case .keepReplies: "Arranging replies…"
            }
        }
        if let action = ComputerMCP.Tool(rawValue: name) {
            return switch action {
            case .windows: "Finding windows…"
            case .focus: "Switching window…"
            case .read: "Reading a window…"
            case .highlight: "Highlighting a control…"
            case .screenshot: "Looking at a window…"
            case .zoom: "Zooming in…"
            case .click, .clickPoint: "Clicking…"
            case .hover: "Hovering…"
            case .type: "Typing…"
            case .key: "Pressing keys…"
            case .scroll: "Scrolling…"
            case .drag: "Dragging…"
            case .menu: "Opening menu…"
            case .windowFrame: "Resizing window…"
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
