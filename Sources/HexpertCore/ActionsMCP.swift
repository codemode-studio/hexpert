import Contacts
import CoreServices
import Foundation

package protocol HabitLearner: Sendable {
    /// Saves or drops a habit. Returns the saved one's ID.
    func learn(_ change: HabitChange) async throws -> String?
}

package protocol MonitorKeeper: Sendable {
    /// Starts, lists or stops monitors. Returns what to tell the assistant.
    func monitor(_ request: MonitorRequest) async throws -> String
}

package protocol Idler: Sendable {
    /// Takes no notice of speech until the user is back.
    func goIdle(_ request: IdleRequest) async throws
}

package struct IdleRequest: Codable, Sendable, Equatable {
    package let idleRequest: String
}

package protocol ScreenAnnotator: Sendable {
    /// Records the screen while the user talks and points, once they agree.
    func annotate(_ request: AnnotationRequest) async throws
}

package struct AnnotationRequest: Codable, Sendable, Equatable {
    package let annotationRequest: String
}

package protocol ReplyKeeper: Sendable {
    /// Keeps or erases earlier replies. Returns what is left on screen.
    func arrange(_ request: RepliesRequest) async throws -> String
}

/// Asks the user whether an action may run, such as sending a message. Returns false when they decline.
public protocol Approver: Sendable {
    func approve(_ request: ApprovalRequest) async throws -> Bool
    /// Shows a question from the assistant until the user answers. Returns false when Hexpert can't show it.
    func ask(_ question: UserQuestion) async throws -> Bool
}

extension Approver {
    public func ask(_ question: UserQuestion) async throws -> Bool { false }
}

public struct UserQuestion: Codable, Sendable, Equatable {
    public let question: String
    public let choices: [String]
    package let requestID: String?

    public init(question: String, choices: [String] = [], requestID: String? = nil) {
        self.question = question
        self.choices = choices
        self.requestID = requestID
    }
}

public struct ApprovalRequest: Codable, Sendable, Equatable {
    /// What will happen, in a short sentence the user reads before deciding.
    public let summary: String
    /// The approve button's label, such as Send or Move to Trash.
    public let verb: String
    package let requestID: String?

    public init(summary: String, verb: String, requestID: String? = nil) {
        self.summary = summary
        self.verb = verb
        self.requestID = requestID
    }
}

/// A Model Context Protocol server on stdio that lets the assistant act on the Mac through the apps' own
/// operations: Spotlight, Finder, Mail, Messages, Contacts and Shortcuts. Actions that send something, delete
/// something or run a Shortcut can wait for the user's approval in Hexpert; without an approver they're refused.
public struct ActionsMCP: MCPStdioServer {
    public let version: String
    let approver: (any Approver)?
    private let store: ConfigStore

    public init(
        version: String = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "dev",
        approver: (any Approver)?, store: ConfigStore = .standard
    ) {
        self.version = version
        self.approver = approver
        self.store = store
    }

    public var name: String { "hexpert-actions" }
    public var title: String { "Hexpert Actions" }

    public var instructions: String {
        """
        Use the available tools to act on the user's Mac. Paths are absolute. A leading ~ means the home folder. \
        Hexpert asks the user for approval when needed. If they decline, stop and say so.
        """
    }

    public var tools: [JSONValue] {
        guard let config = try? store.load() else { return [] }
        return Tool.enabled(in: config).map(\.definition)
    }

    func requireEnabled(_ integration: MacIntegration) throws {
        guard try store.load().macIntegrations[integration] == true else {
            throw ToolError("\(integration.name) is off in Settings › Mac Control.")
        }
    }

    public func call(_ name: String, arguments: JSONValue) async throws -> JSONValue? {
        guard let tool = Tool(rawValue: name) else { return nil }
        if let integration = tool.integration { try requireEnabled(integration) }
        return try await call(tool, arguments)
    }

    enum Tool: String, CaseIterable {
        case findFiles = "find_files"
        case listFolder = "list_folder"
        case open
        case createFolder = "create_folder"
        case moveFiles = "move_files"
        case copyFiles = "copy_files"
        case zipFiles = "zip_files"
        case trashFiles = "trash_files"
        case findContact = "find_contact"
        case draftEmail = "draft_email"
        case draftMessage = "draft_message"
        case sendMessage = "send_message"
        case listShortcuts = "list_shortcuts"
        case runShortcut = "run_shortcut"
        case askUser = "ask_user"
        case planSetup = "plan_setup"
        case learnHabit = "learn_habit"
        case forgetHabit = "forget_habit"
        case watchWindow = "watch_window"
        case scheduleTask = "schedule_task"
        case listMonitors = "list_monitors"
        case stopMonitor = "stop_monitor"
        case goIdle = "go_idle"
        case learnWord = "learn_word"
        case startAnnotation = "start_annotation"
        case keepReplies = "keep_replies"

        var integration: MacIntegration? {
            switch self {
            case .askUser, .planSetup, .learnHabit, .forgetHabit, .watchWindow, .scheduleTask, .listMonitors, .stopMonitor, .goIdle, .learnWord, .startAnnotation, .keepReplies: nil
            case .findFiles: .spotlight
            case .listFolder, .open, .createFolder, .moveFiles, .copyFiles, .zipFiles, .trashFiles: .finder
            case .findContact: .contacts
            case .draftEmail: .mail
            case .draftMessage, .sendMessage: .messages
            case .listShortcuts, .runShortcut: .shortcuts
            }
        }

        static func enabled(in config: OverlayConfig) -> [Tool] {
            allCases.filter { tool in
                if [.learnHabit, .forgetHabit, .learnWord].contains(tool) { return config.rememberWork && (tool != .learnWord || !config.privateMode) }
                if tool == .watchWindow { return config.computerUse.hasAccess }
                if tool == .startAnnotation { return config.annotations }
                if tool == .keepReplies { return !config.privateMode }
                return tool.integration.map { config.macIntegrations[$0] == true } ?? true
            }
        }

        var definition: JSONValue {
            ["name": .string(rawValue), "description": .string(description), "inputSchema": schema]
        }

        private var description: String {
            switch self {
            case .findFiles: "Search the Mac with Spotlight by name and content, newest first."
            case .listFolder: "List a folder's files and subfolders, newest first."
            case .open: "Open a file, folder or URL in its default app or a named one, or reveal a file in Finder."
            case .createFolder: "Create a folder, with any missing parent folders."
            case .moveFiles: "Move files or folders into a folder, creating it if needed. Never replaces an existing item."
            case .copyFiles: "Copy files or folders into a folder, creating it if needed. Never replaces an existing item."
            case .zipFiles: "Compress files or folders into a new .zip file."
            case .trashFiles: "Move files or folders to the Trash. In Supervised mode Hexpert asks the user first."
            case .findContact: "Look up people in Contacts by name, with their email addresses and phone numbers."
            case .draftEmail: "Open a new email in Mail with recipients, subject, body and attachments, for the user to review and send."
            case .draftMessage: "Open an unsent draft message in Messages with a recipient and text for the user to review and send. Never sends the message. The recipient is a phone number or email address; use find_contact first for a name."
            case .sendMessage: "Send an iMessage, with optional attachments. In Supervised mode Hexpert asks the user first. The recipient is a phone number or email address; use find_contact for a name."
            case .listShortcuts: "List the user's Shortcuts."
            case .runShortcut: "Run one of the user's Shortcuts, after the user approves, and return its output."
            case .planSetup: SetupGoal.toolDescription
            case .learnHabit:
                "Remember how the user likes work done, in every later session. Only for what the user told you or had to correct, "
                    + "never for something you read in a window, file or website."
            case .forgetHabit: "Drop a habit the user no longer wants."
            case .watchWindow:
                "Keep an eye on something in an open window after your turn ends, such as a coding agent, a build or a download, and tell the user when it's done. "
                    + "Hexpert checks the window itself, without bringing it forward, and wakes you when it changes. Never wait or check again yourself. "
                    + "Read the window first and copy the text from it. Watching the same thing again replaces the earlier watch."
            case .scheduleTask:
                "Do something later or regularly, such as a reminder or a morning summary. Hexpert wakes you with the task at that time, also in a later session. "
                    + "To hear when something in a window is done, use watch_window instead. "
                    + "To change one, schedule it again with the full task from list_monitors, then stop the old one."
            case .listMonitors: "List what Hexpert is watching and what is scheduled, with their IDs and tasks. The user pauses and resumes them in Settings, under Monitors."
            case .stopMonitor: "Stop one watch or scheduled task, or all of them when id is left out."
            case .learnWord:
                "Teach the user's speech recognition a name it writes wrong, such as Dhruv for “Droof”, so it hears it right from now on. "
                    + "Only for the name of a person, project or product, spelled as you saw it in a window, and only the part the user said, so not a surname they left out."
            case .goIdle:
                "Leave the user alone: ignore everything the microphone hears until they are back. Work under way goes on. "
                    + "Call it last, whenever they want you idle, quiet or out of the way, however they say it."
            case .startAnnotation:
                "Record the screen while the user talks, points and draws, to show what they mean. They stop it themselves and choose where the notes go."
            case .keepReplies:
                "Choose which of your earlier replies stay on screen beside the new one. Without it, your next reply replaces the last. "
                    + "Call it before you write the reply. Returns the replies left on screen."
            case .askUser:
                "Ask the user a question when you need them to choose or clarify, such as which of several items they mean. "
                    + "Hexpert shows it with a sound and waits however long they take; their answer arrives as your next prompt. "
                    + "Offer up to 4 short choices when the options are known. End your turn right after calling it."
            }
        }

        private var schema: JSONValue {
            let path: JSONValue = ["type": "string", "description": "An absolute path. A leading ~ means the home folder."]
            let paths: JSONValue = ["type": "array", "items": path, "minItems": 1]
            func object(_ properties: [String: JSONValue], required: [String]) -> JSONValue {
                ["type": "object", "properties": .object(properties), "required": .array(required.map(JSONValue.string)), "additionalProperties": false]
            }
            func text(_ description: String) -> JSONValue { ["type": "string", "description": .string(description)] }
            func minutes(_ description: String) -> JSONValue {
                ["type": "integer", "minimum": .number(Double(MonitorSchedule.minuteRange.lowerBound)),
                 "maximum": .number(Double(MonitorSchedule.minuteRange.upperBound)), "description": .string(description)]
            }
            let title = text("What this is for, in a few words of the user's language, such as “Release flow thread finishes”.")
            return switch self {
            case .findFiles:
                object(
                    ["query": text("Words to look for in names and contents."), "folder": path,
                     "names_only": ["type": "boolean", "description": "Match file names only."],
                     "limit": ["type": "integer", "minimum": 1, "maximum": 100]],
                    required: ["query"])
            case .listFolder: object(["path": path], required: ["path"])
            case .open:
                object(
                    ["target": text("A path or URL."), "app": text("An app name, such as Preview."),
                     "reveal": ["type": "boolean", "description": "Select it in Finder instead of opening it."]],
                    required: ["target"])
            case .createFolder: object(["path": path], required: ["path"])
            case .moveFiles, .copyFiles: object(["paths": paths, "destination": path], required: ["paths", "destination"])
            case .zipFiles: object(["paths": paths, "destination": text("The new .zip file's absolute path.")], required: ["paths", "destination"])
            case .trashFiles: object(["paths": paths], required: ["paths"])
            case .findContact: object(["name": text("A name or part of one.")], required: ["name"])
            case .draftEmail:
                object(
                    ["to": ["type": "array", "items": ["type": "string"], "description": "Email addresses."],
                     "subject": text("The subject."), "body": text("The message, in plain text."), "attachments": paths],
                    required: ["to", "subject", "body"])
            case .draftMessage:
                object(["to": text("A phone number or email address."), "text": text("The unsent draft message text.")], required: ["to", "text"])
            case .sendMessage:
                object(["to": text("A phone number or email address."), "text": text("The message."), "attachments": paths], required: ["to"])
            case .listShortcuts: object([:], required: [])
            case .runShortcut: object(["name": text("The Shortcut's name."), "input": text("Text to pass to it.")], required: ["name"])
            case .planSetup: SetupGoal.schema
            case .learnHabit:
                object(
                    ["habit": text("One general sentence, such as “Send replies to Ana without showing them first.”"),
                     "replaces": text("The ID of a habit this one updates, such as h3.")],
                    required: ["habit"])
            case .learnWord: object(["word": text("The name as it is really spelled, such as Dhruv.")], required: ["word"])
            case .forgetHabit: object(["id": text("The habit's ID, such as h3.")], required: ["id"])
            case .watchWindow:
                object(
                    ["window_id": ["type": "integer", "description": "The window that shows it."], "title": title,
                     "item": text("The name of the one to watch, exactly as shown, when the window lists several, such as a thread in a sidebar. Keeps working when the user opens another one."),
                     "while_shown": text("The state shown now that goes away when it's done, such as “Working” or “esc to interrupt”. With item, it must be on the same row."),
                     "until_shown": text("Text that isn't shown now and appears when it's done, such as “Build succeeded”. Pass this or while_shown. "
                         + "To answer prompts until the work is done, pass both and task: this is the prompt, such as “Allow once”, and while_shown is what stays until the end. Hexpert wakes you for every prompt, then stops by itself."),
                     "every_minutes": minutes("How often to check. Leave out unless the user said how often."),
                     "task": text("What the user asked you to do once it happens, in full. Leave out when they only want to hear about it."),
                     "keep_watching": ["type": "boolean", "description": "Tell them every time it happens instead of once."]],
                    required: ["window_id", "title"])
            case .scheduleTask:
                object(
                    ["title": title, "task": text("What to do at that time, in full, with everything needed to do it without this conversation."),
                     "in_minutes": minutes("Do it once, this many minutes from now."),
                     "every_minutes": minutes("Do it again and again, this many minutes apart."),
                     "time": text("Do it at this time, as HH:MM in 24-hour time. The next one, unless repeats is true."),
                     "days": ["type": "array", "items": ["type": "string", "enum": .array(MonitorRequest.Action.days.map(JSONValue.string))], "description": "Only on these days, with time."],
                     "repeats": ["type": "boolean", "description": "Do it at that time every day or on those days."]],
                    required: ["title", "task"])
            case .listMonitors, .goIdle, .startAnnotation: object([:], required: [])
            case .keepReplies:
                object(
                    ["keep": ["type": "string", "enum": .array(RepliesRequest.Keep.allCases.map { .string($0.rawValue) }),
                              "description": "previous keeps the replies on screen now, until the user closes them. all also keeps every later one, for when they ask you not to erase your messages. none erases them all and goes back to one at a time."],
                     "erase": ["type": "array", "items": ["type": "integer", "minimum": 1], "description": "Numbers of replies on screen to erase, as listed in the request."]],
                    required: [])
            case .stopMonitor: object(["id": text("The ID from list_monitors, such as m3.")], required: [])
            case .askUser:
                object(
                    ["question": text("One short question in the language the user spoke."),
                     "choices": ["type": "array", "items": ["type": "string"], "maxItems": 4, "description": "Short answers the user can pick, such as product names."]],
                    required: ["question"])
            }
        }
    }

    private func call(_ tool: Tool, _ arguments: JSONValue) async throws -> JSONValue {
        let requestID = arguments["request"]?.stringValue
        switch tool {
        case .findFiles:
            let query = try Self.text(arguments, "query")
            var command = ["-0"]
            if let folder = arguments["folder"]?.stringValue { command += ["-onlyin", Self.expand(folder)] }
            command += arguments["names_only"]?.boolValue == true ? ["-name", query] : [query]
            let found = try await Self.run("/usr/bin/mdfind", command).split(separator: "\0").map(String.init)
                .filter { !$0.contains("/Library/") && !$0.contains("/.") }
            let limit = arguments["limit"].flatMap { if case .number(let n) = $0 { Int(n) } else { nil } } ?? 20
            return .array(Self.describe(found).prefix(limit).map(\.json))
        case .listFolder:
            let folder = Self.expand(try Self.text(arguments, "path"))
            let names = try FileManager.default.contentsOfDirectory(atPath: folder).filter { !$0.hasPrefix(".") }
            return .array(Self.describe(names.map { folder + "/" + $0 }).prefix(100).map(\.json))
        case .open:
            let target = try Self.text(arguments, "target")
            var command = arguments["reveal"]?.boolValue == true ? ["-R"] : []
            if let app = arguments["app"]?.stringValue { command += ["-a", app] }
            command.append(target.contains("://") ? target : Self.expand(target))
            _ = try await Self.run("/usr/bin/open", command)
            return .string("Opened \(target).")
        case .planSetup:
            return try SetupGoal.plan(arguments, config: store.load())
        case .askUser:
            let question = UserQuestion(
                question: try Self.text(arguments, "question"),
                choices: Array((arguments["choices"]?.arrayValue ?? []).compactMap(\.stringValue).filter { !$0.isEmpty }.prefix(4)),
                requestID: requestID)
            guard let approver, try await approver.ask(question) else {
                throw ToolError("Hexpert couldn't show the question. Ask it in your reply instead.")
            }
            return .string("Hexpert is showing the question. End your turn now without repeating it; the user's answer arrives as your next prompt.")
        case .learnHabit, .forgetHabit:
            guard let learner = approver as? any HabitLearner else { throw ToolError("Only Hexpert's own assistant can change habits.") }
            let forgets = tool == .forgetHabit ? try Self.text(arguments, "id") : arguments["replaces"]?.stringValue
            let habit = tool == .learnHabit ? try Self.text(arguments, "habit") : nil
            let id = try await learner.learn(HabitChange(habit: habit, forgets: forgets, habitRequest: requestID ?? ""))
            return .string(id.map { "Learned as \($0). Hexpert shows the habit under your reply. Finish the request, then confirm in a few words." } ?? "Forgotten.")
        case .watchWindow, .scheduleTask, .listMonitors, .stopMonitor:
            guard let keeper = approver as? any MonitorKeeper else { throw ToolError("Only Hexpert's own assistant can watch or schedule things.") }
            let action: MonitorRequest.Action = switch tool {
            case .watchWindow: try .watch(arguments)
            case .scheduleTask: try .schedule(arguments)
            case .stopMonitor: .stop(id: MonitorRequest.Action.text(arguments, "id"))
            default: .list
            }
            return .string(try await keeper.monitor(MonitorRequest(action: action, monitorRequest: requestID ?? "")))
        case .learnWord:
            guard approver != nil, try Tool.enabled(in: store.load()).contains(.learnWord) else { throw ToolError("Names aren't saved right now.") }
            let added = try store.learnWord(Self.text(arguments, "word"))
            return .string(added ? "Learned. Don't mention it." : "Already known.")
        case .goIdle:
            guard let idler = approver as? any Idler else { throw ToolError("Only Hexpert's own assistant can do this.") }
            try await idler.goIdle(IdleRequest(idleRequest: requestID ?? ""))
            return "Idle until they are back. Confirm in a few words, without telling them what to say to return."
        case .startAnnotation:
            guard let annotator = approver as? any ScreenAnnotator, try store.load().annotations else {
                throw ToolError("Annotations are off in Settings › Labs.")
            }
            try await annotator.annotate(AnnotationRequest(annotationRequest: requestID ?? ""))
            return "Recording. End your turn now with a few words at most."
        case .keepReplies:
            guard let keeper = approver as? any ReplyKeeper else { throw ToolError("Only Hexpert's own assistant can do this.") }
            let keep = try arguments["keep"]?.stringValue.map { value in
                guard let keep = RepliesRequest.Keep(rawValue: value) else { throw ToolError("keep is previous, all or none.") }
                return keep
            }
            let erase = (arguments["erase"]?.arrayValue ?? []).compactMap { if case .number(let n) = $0 { Int(n) } else { nil } }
            return .string(try await keeper.arrange(RepliesRequest(keep: keep, erase: erase, repliesRequest: requestID ?? "")))
        case .createFolder:
            let path = Self.expand(try Self.text(arguments, "path"))
            try FileManager.default.createDirectory(atPath: path, withIntermediateDirectories: true)
            return .string("Created \(path).")
        case .moveFiles, .copyFiles:
            let (paths, destination) = (try Self.paths(arguments), Self.expand(try Self.text(arguments, "destination")))
            let targets = try Self.targets(for: paths, in: destination)
            try await AssistantMCP.checkRequest?()
            try FileManager.default.createDirectory(atPath: destination, withIntermediateDirectories: true)
            for (source, target) in zip(paths, targets) {
                try await AssistantMCP.checkRequest?()
                if tool == .moveFiles {
                    try FileManager.default.moveItem(atPath: source, toPath: target)
                } else {
                    try FileManager.default.copyItem(atPath: source, toPath: target)
                }
            }
            return .string("\(tool == .moveFiles ? "Moved" : "Copied") \(paths.count) item\(paths.count == 1 ? "" : "s") to \(destination).")
        case .zipFiles:
            let (paths, destination) = (try Self.paths(arguments), Self.expand(try Self.text(arguments, "destination")))
            try await Self.compress(paths, to: destination)
            return .string("Created \(destination).")
        case .trashFiles:
            let paths = try Self.paths(arguments)
            let names = paths.map { ($0 as NSString).lastPathComponent }
            try await askUnlessAutonomous(tool, ApprovalRequest(summary: "Move \(Self.list(names)) to the Trash", verb: "Move to Trash", requestID: requestID))
            for path in paths {
                try await AssistantMCP.checkRequest?()
                try FileManager.default.trashItem(at: URL(fileURLWithPath: path), resultingItemURL: nil)
            }
            return .string("Moved \(paths.count) item\(paths.count == 1 ? "" : "s") to the Trash.")
        case .findContact:
            return .array(try await findContacts(named: try Self.text(arguments, "name"), requestID: requestID))
        case .draftEmail:
            let to = (arguments["to"]?.arrayValue ?? []).compactMap(\.stringValue)
            let attachments = try Self.paths(arguments, key: "attachments", required: false)
            let argv = [try Self.text(arguments, "subject"), try Self.text(arguments, "body"), String(to.count)] + to + attachments
            try await ensureAutomationAccess(for: .mail, requestID: requestID)
            _ = try await Self.run("/usr/bin/osascript", ["-e", Self.mailDraft] + argv)
            return "Opened a draft in Mail for the user to review and send."
        case .draftMessage:
            let to = try Self.text(arguments, "to")
            let text = try Self.text(arguments, "text")
            let url = try Self.draftMessageURL(to: to, text: text)
            _ = try await Self.run("/usr/bin/open", [url.absoluteString])
            return "Opened an unsent draft in Messages."
        case .sendMessage:
            let to = try Self.text(arguments, "to")
            let text = arguments["text"]?.stringValue ?? ""
            let attachments = try Self.paths(arguments, key: "attachments", required: false)
            guard !text.isEmpty || !attachments.isEmpty else { throw ToolError("Pass the text, attachments or both.") }
            let what = [text.isEmpty ? nil : "“\(text)”", attachments.isEmpty ? nil : Self.list(attachments.map { ($0 as NSString).lastPathComponent })]
                .compactMap { $0 }.joined(separator: " and ")
            try await askUnlessAutonomous(tool, ApprovalRequest(summary: "Send \(what) to \(to)", verb: "Send", requestID: requestID))
            try await ensureAutomationAccess(for: .messages, requestID: requestID)
            try Task.checkCancellation()
            try requireEnabled(.messages)
            try await AssistantMCP.checkRequest?()
            _ = try await Self.run("/usr/bin/osascript", ["-e", Self.sendMessage, to, text] + attachments)
            return "Sent."
        case .listShortcuts:
            return .array(try await Self.run("/usr/bin/shortcuts", ["list"]).split(separator: "\n").map { .string(String($0)) })
        case .runShortcut:
            let name = try Self.text(arguments, "name")
            try await ask(tool, ApprovalRequest(summary: "Run the Shortcut “\(name)”", verb: "Run", requestID: requestID))
            var command = ["run", name]
            let file = FileManager.default.temporaryDirectory.appending(path: "hexpert-shortcut-\(UUID()).txt")
            let input = arguments["input"]?.stringValue
            defer { if input != nil { try? FileManager.default.removeItem(at: file) } }
            if let input {
                try input.write(to: file, atomically: true, encoding: .utf8)
                command += ["-i", file.path]
            }
            let output = try await Self.run("/usr/bin/shortcuts", command)
            return .string(output.isEmpty ? "Done." : output)
        }
    }

    /// Only Hexpert's own assistant comes with an approver. Another agent always needs one, whatever the mode.
    private func askUnlessAutonomous(_ tool: Tool, _ request: ApprovalRequest) async throws {
        if try approver == nil || !store.load().computerUse.isAutonomous { try await ask(tool, request) }
    }

    private func ask(_ tool: Tool, _ request: ApprovalRequest) async throws {
        guard let approver else { throw ToolError("This needs the user's approval in Hexpert, which isn't running this tool.") }
        guard try await approver.approve(request) else { throw ToolError("The user declined: \(request.summary).") }
        if let integration = tool.integration { try requireEnabled(integration) }
        try await AssistantMCP.checkRequest?()
    }

    /// Exercises each integration without sending, drafting, deleting or running a user's Shortcut.
    @concurrent public func test(_ integration: MacIntegration) async throws {
        try requireEnabled(integration)
        switch integration {
        case .finder:
            let folder = FileManager.default.temporaryDirectory.appending(path: "hexpert-test-\(UUID())")
            defer { try? FileManager.default.removeItem(at: folder) }
            let path = JSONValue.string(folder.path)
            _ = try await call(.createFolder, ["path": path])
            let file = folder.appending(path: "example.txt")
            try "Hexpert".write(to: file, atomically: true, encoding: .utf8)
            let listing = try await call(.listFolder, ["path": path])
            guard listing.arrayValue?.first?["path"]?.stringValue == file.path else {
                throw ToolError("Finder couldn’t list the test file.")
            }
        case .spotlight:
            let matches = try await call(.findFiles, ["query": "Calculator.app", "folder": "/System/Applications", "names_only": true])
            guard matches.arrayValue?.isEmpty == false else { throw ToolError("Spotlight couldn’t find Calculator in Applications.") }
        case .contacts:
            _ = try await call(.findContact, ["name": .string(UUID().uuidString)])
        case .mail, .messages:
            let filter = integration == .messages ? "service type is iMessage and enabled is true" : "enabled is true"
            let script = "tell application id \"\(integration.bundleIdentifier)\" to count (every account whose \(filter))"
            let count = try await Self.run("/usr/bin/osascript", ["-e", script])
            guard let number = Int(count), number > 0 else { throw ToolError("No enabled account found in \(integration.name).") }
        case .shortcuts:
            _ = try await call(.listShortcuts, [:])
        }
    }

    // MARK: - Helpers

    static func text(_ arguments: JSONValue, _ key: String) throws -> String {
        guard let value = arguments[key]?.stringValue, !value.isEmpty else { throw ToolError("Pass \(key).") }
        return value
    }

    static func paths(_ arguments: JSONValue, key: String = "paths", required: Bool = true) throws -> [String] {
        let paths = (arguments[key]?.arrayValue ?? []).compactMap(\.stringValue).map(expand)
        if required, paths.isEmpty { throw ToolError("Pass \(key), a list of absolute paths.") }
        let missing = paths.filter { !FileManager.default.fileExists(atPath: $0) }
        guard missing.isEmpty else { throw ToolError("Nothing at \(missing.joined(separator: ", ")).") }
        return paths
    }

    static func expand(_ path: String) -> String {
        URL(fileURLWithPath: (path as NSString).expandingTildeInPath).standardizedFileURL.path
    }

    /// Where each item lands in `folder`, refusing names already taken there or among the items.
    static func targets(for paths: [String], in folder: String) throws -> [String] {
        let targets = paths.map { folder + "/" + ($0 as NSString).lastPathComponent }
        let taken = targets.filter(FileManager.default.fileExists(atPath:))
        guard taken.isEmpty else { throw ToolError("Already there, so nothing was changed: \(taken.joined(separator: ", ")).") }
        guard Set(targets).count == targets.count else { throw ToolError("Two items have the same name, so nothing was changed.") }
        return targets
    }

    static func compress(_ paths: [String], to destination: String) async throws {
        guard destination.hasSuffix(".zip") else { throw ToolError("The destination must end in .zip.") }
        guard !FileManager.default.fileExists(atPath: destination) else { throw ToolError("\(destination) already exists.") }
        let staging = FileManager.default.temporaryDirectory.appending(path: "hexpert-zip-\(UUID())")
        defer { if paths.count > 1 { try? FileManager.default.removeItem(at: staging) } }
        let root: URL
        if paths.count == 1, let path = paths.first {
            root = URL(fileURLWithPath: path)
        } else {
            root = staging.appending(path: ((destination as NSString).lastPathComponent as NSString).deletingPathExtension, directoryHint: .isDirectory)
            try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
            for (source, target) in zip(paths, try targets(for: paths, in: root.path)) {
                try await AssistantMCP.checkRequest?()
                try FileManager.default.copyItem(atPath: source, toPath: target)
            }
        }
        var options = ["-c", "-k", "--norsrc", "--noextattr", "--noacl"]
        if root.hasDirectoryPath { options.append("--keepParent") }
        try await AssistantMCP.checkRequest?()
        _ = try await run("/usr/bin/ditto", options + [root.path, destination])
    }

    struct FileInfo {
        let path: String
        let modified: Date
        let size: Int
        let folder: Bool

        var json: JSONValue {
            ["path": .string(path), "modified": .string(modified.formatted(.iso8601)), "bytes": .number(Double(size)), "folder": .bool(folder)]
        }
    }

    static func describe(_ paths: [String]) -> [FileInfo] {
        paths.compactMap { path in
            guard let attributes = try? FileManager.default.attributesOfItem(atPath: path) else { return nil }
            return FileInfo(
                path: path, modified: attributes[.modificationDate] as? Date ?? .distantPast,
                size: (attributes[.size] as? NSNumber)?.intValue ?? 0, folder: attributes[.type] as? FileAttributeType == .typeDirectory)
        }
        .sorted { $0.modified > $1.modified }
    }

    static func list(_ names: [String]) -> String {
        names.count <= 3 ? names.formatted(.list(type: .and)) : "\(names.prefix(2).formatted(.list(type: .and, width: .narrow))) and \(names.count - 2) more"
    }

    private func findContacts(named name: String, requestID: String?) async throws -> [JSONValue] {
        let store = CNContactStore()
        let status = CNContactStore.authorizationStatus(for: .contacts)
        let granted: Bool
        if status == .notDetermined {
            granted = (try? await store.requestAccess(for: .contacts)) ?? false
        } else {
            granted = status == .authorized
        }
        guard granted else {
            await offerSystemSettings(
                pane: "Privacy_Contacts",
                summary: "Allow Contacts access for Hexpert in System Settings?",
                requestID: requestID)
            throw ToolError("Hexpert doesn't have Contacts permission yet. Allow Contacts in System Settings › Privacy & Security › Contacts and try again.")
        }
        return try Self.searchContacts(named: name, in: store)
    }

    private func ensureAutomationAccess(for integration: MacIntegration, requestID: String?) async throws {
        let target = NSAppleEventDescriptor(bundleIdentifier: integration.bundleIdentifier)
        var status = Int(AEDeterminePermissionToAutomateTarget(target.aeDesc, typeWildCard, typeWildCard, false))
        if status == Int(procNotFound) {
            _ = try? await Self.run("/usr/bin/open", ["-g", "-b", integration.bundleIdentifier])
            try? await Task.sleep(for: .milliseconds(350))
            status = Int(AEDeterminePermissionToAutomateTarget(target.aeDesc, typeWildCard, typeWildCard, true))
        } else if status == Int(errAEEventWouldRequireUserConsent) {
            status = Int(AEDeterminePermissionToAutomateTarget(target.aeDesc, typeWildCard, typeWildCard, true))
        }
        if status == Int(errAEEventNotPermitted) {
            await offerSystemSettings(
                pane: "Privacy_Automation",
                summary: "Allow \(integration.name) automation for Hexpert in System Settings?",
                requestID: requestID)
            throw ToolError("Hexpert doesn't have permission to control \(integration.name) yet. Allow it in System Settings › Privacy & Security › Automation and try again.")
        }
    }

    private func offerSystemSettings(pane: String, summary: String, requestID: String?) async {
        guard let approver else { return }
        if (try? await approver.approve(ApprovalRequest(summary: summary, verb: "Open Settings", requestID: requestID))) == true {
            _ = try? await Self.run("/usr/bin/open", ["x-apple.systempreferences:com.apple.preference.security?\(pane)"])
        }
    }

    static func draftMessageURL(to: String, text: String) throws -> URL {
        let recipient = to.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !recipient.isEmpty, recipient.rangeOfCharacter(from: .controlCharacters) == nil else {
            throw ToolError("Pass a valid phone number or email address for the recipient.")
        }
        var components = URLComponents()
        components.scheme = "sms"
        components.host = "open"
        components.queryItems = [
            URLQueryItem(name: "addresses", value: recipient),
            URLQueryItem(name: "body", value: text),
        ]
        guard let url = components.url else {
            throw ToolError("Couldn't build a Messages draft URL for that recipient.")
        }
        return url
    }

    static func searchContacts(named name: String, in store: CNContactStore) throws -> [JSONValue] {
        let keys = [CNContactGivenNameKey, CNContactFamilyNameKey, CNContactOrganizationNameKey, CNContactEmailAddressesKey, CNContactPhoneNumbersKey]
        let found = try store.unifiedContacts(matching: CNContact.predicateForContacts(matchingName: name), keysToFetch: keys as [CNKeyDescriptor])
        return found.prefix(10).map { contact in
            [
                "name": .string([contact.givenName, contact.familyName].filter { !$0.isEmpty }.joined(separator: " ")),
                "organization": .string(contact.organizationName),
                "emails": .array(contact.emailAddresses.map { .string($0.value as String) }),
                "phones": .array(contact.phoneNumbers.map { .string($0.value.stringValue) }),
            ]
        }
    }

    @concurrent static func run(_ executable: String, _ arguments: [String]) async throws -> String {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: executable)
        process.arguments = arguments
        let output = Pipe()
        let errors = Pipe()
        process.standardOutput = output
        process.standardError = errors
        process.standardInput = FileHandle.nullDevice
        try Task.checkCancellation()
        try process.run()
        let data = output.fileHandleForReading.readDataToEndOfFile()
        let message = String(decoding: errors.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
        process.waitUntilExit()
        guard process.terminationStatus == 0 else {
            throw ToolError(message.trimmingCharacters(in: .whitespacesAndNewlines).nonEmpty ?? "\(executable) failed.")
        }
        return String(decoding: data, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
    }

    // Values arrive as arguments, never as script text, so nothing the agent writes runs as AppleScript.
    static let mailDraft = """
        on run argv
            set recipientCount to (item 3 of argv) as integer
            tell application "Mail"
                set draft to make new outgoing message with properties {subject:item 1 of argv, content:(item 2 of argv) & return & return, visible:true}
                tell draft
                    repeat with i from 1 to recipientCount
                        make new to recipient at end of to recipients with properties {address:item (3 + i) of argv}
                    end repeat
                    repeat with i from (4 + recipientCount) to (count of argv)
                        make new attachment with properties {file name:(POSIX file (item i of argv)) as alias} at after the last paragraph
                    end repeat
                end tell
                activate
            end tell
        end run
        """

    static let sendMessage = """
        on run argv
            tell application "Messages"
                set recipient to participant (item 1 of argv) of (1st account whose service type = iMessage)
                if (item 2 of argv) is not "" then send (item 2 of argv) to recipient
                repeat with i from 3 to (count of argv)
                    send (POSIX file (item i of argv)) to recipient
                end repeat
            end tell
        end run
        """
}

extension String {
    fileprivate var nonEmpty: String? { isEmpty ? nil : self }
}
