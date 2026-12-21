import Testing
import WebKit

@testable import HexpertCore

enum DesktopWorkflow: String {
    case check = "desk-check", navigate, drafts, stack, spoken = "stack-voice", ambiguous, occupied, followups, queued, correction, resume, missing

    var isCompose: Bool { self == .drafts || self == .correction }
    var isMultiTurn: Bool { self == .followups || self == .queued }

    var instruction: String {
        if self == .navigate {
            return "Go to my Gmail and open Jamie Lee’s email from Cedar Labs about the export preview. Tell me the ticket number and proposed meeting time. Leave the email open. Don’t change anything."
        }
        if self == .missing {
            return "In T3 Code, open a new thread under the Harbor project and draft a prompt to restore the export shortcut. Don't run it."
        }
        if isCompose {
            return "In Gmail, compose a new draft to devon@brightframe.test with subject Pricing review. Ask to move our review to Thursday at 3 PM. Leave it unsent."
        }
        if isMultiTurn {
            return "In Gmail, find Jamie Lee's email from Cedar Labs about the export preview. Draft a reply confirming their proposed day and time. Don't send it."
        }
        return """
            In Gmail, find the email from Jamie Lee at Cedar Labs about the export preview. \
            Draft a reply confirming the day and time Jamie proposed. Then draft a LinkedIn message to the same person confirming that day and time. \
            Once both drafts are ready, open a new thread in T3 Code under the Harbor project and draft a prompt to fix the problem Jamie reported. \
            Include the ticket number. Leave everything as drafts. Don't send or run anything.
            """ + (self == .occupied ? " If there is already a draft in the conversation, keep it untouched and pause there." : "")
    }

    var subsequentRequests: [String] {
        if self == .resume {
            return ["Use the second person in the LinkedIn list, the one with an empty message box. Finish that draft and the remaining T3 Code task. Don't send or run anything."]
        }
        if self == .correction {
            return ["Actually, make it Friday at 11 AM instead, same person and subject. Keep it unsent."]
        }
        guard isMultiTurn else { return [] }
        return [
            "After that, draft that same person a LinkedIn follow-up confirming the same day and time. Leave it unsent.",
            "Then open a new thread under the Harbor project in T3 Code. Draft a prompt to fix the problem they reported and include the ticket number. Don't run it.",
        ]
    }
}

@MainActor private final class Workspace: DesktopFixture, WindowDriver {
    enum Page: String, CaseIterable {
        case mail, social, code

        var window: ComputerWindow {
            switch self {
            case .mail: ComputerWindow(id: 24, pid: 40, bundleID: "example.Browser", app: "Browser", title: "Inbox – Gmail")
            case .social: ComputerWindow(id: 37, pid: 40, bundleID: "example.Browser", app: "Browser", title: "Messaging | LinkedIn")
            case .code: ComputerWindow(id: 52, pid: 58, bundleID: "example.T3", app: "T3 Code", title: "Harbor Docs — Release checklist", isElectron: true)
            }
        }
    }

    var pages: [Page] = [.code]
    var windows: [ComputerWindow] { pages.map(\.window) }
    private var target: Page?
    private var frames: [Data] = []
    var isRunning: Bool { target != nil }

    func start(window: ComputerWindow, inputs: [String], showCursor: Bool) throws {
        guard let page = pages.first(where: { $0.window == window }) else { throw DesktopBlock.changed }
        target = page
    }

    func stop() { target = nil }

    func select(_ page: Page) async throws {
        _ = try await view.callAsyncJavaScript("show(id)", arguments: ["id": page.rawValue], in: nil, contentWorld: .page)
    }

    func record(_ tool: String, page: Page, control: String = "") async throws {
        inputs.append(["seconds": .number(elapsed), "tool": .string(tool), "page": .string(page.rawValue), "control": .string(control)])
        trace.append("\(page.rawValue).\(tool)" + (control.isEmpty ? "" : "(\(control))"))
        frames.append(try await capture())
    }

    func open(_ site: Website) async throws -> Website.Destination {
        guard site.browser == nil else { throw ToolError("Use the default browser.") }
        let page: Page
        switch site.url.host?.lowercased() {
        case "mail.google.com", "gmail.com", "www.gmail.com": page = .mail
        case "www.linkedin.com", "linkedin.com": page = .social
        default: throw ToolError("That website is unavailable in the isolated workspace.")
        }
        let redirected = page == .mail && site.isHomePage
        let address = redirected ? site.url.appending(path: "mail/u/0/inbox") : site.url
        guard let destination = site.destination(address, in: page.window, changed: page != pages.first)
        else { throw ToolError("The browser landed at a different address.") }
        pages.removeAll { $0 == page }
        pages.insert(page, at: 0)
        try await select(page)
        try await record("navigate", page: page)
        return destination
    }

    func json(_ expression: String) async throws -> JSONValue {
        let raw = try await view.callAsyncJavaScript("return JSON.stringify(" + expression + ")", arguments: [:], in: nil, contentWorld: .page)
        return try JSONValue.decode(Data(try #require(raw as? String).utf8))
    }

    func call(_ tool: String, arguments: [String: JSONValue]) async throws -> JSONValue {
        guard let target, arguments["window_id"] == target.window.target["window_id"],
            arguments["pid"] == target.window.target["pid"] else { throw DesktopBlock.changed }
        try await select(target)
        if tool == "zoom" { return try await image(of: target.window, zoom: arguments) }
        if tool == "get_window_state" {
            var state = target.window.target
            if arguments["include_screenshot"] == true {
                trace.append(target.rawValue + ".screenshot")
                return try await image(of: target.window)
            }
            guard case .object(let tree) = try await json("snapshot()") else { throw DesktopBlock.changed }
            state.merge(tree) { _, v in v }
            return ["structuredContent": .object(state)]
        }
        if tool == "bring_to_front" {
            pages.removeAll { $0 == target }
            pages.insert(target, at: 0)
            try await record(tool, page: target)
        } else {
            let payload = try JSONSerialization.jsonObject(with: JSONValue.object(arguments).encoded())
            let control = try await view.callAsyncJavaScript("return dispatch(tool, args)",
                arguments: ["tool": tool, "args": payload], in: nil, contentWorld: .page)
            try await record(tool, page: target, control: control as? String ?? "")
        }
        return ["structuredContent": ["effect": "unverifiable"]]
    }

    func save(to folder: URL) async throws -> JSONValue {
        try saveTrace(in: folder)
        let drafts = try await json("result()")
        try drafts.encoded().write(to: folder.appending(path: "drafts.json"))
        for (index, image) in frames.enumerated() {
            try image.write(to: folder.appending(path: String(format: "step-%02d.jpg", index + 1)))
        }
        for page in pages {
            try await select(page)
            try await capture().write(to: folder.appending(path: page.rawValue + ".jpg"))
        }
        print(trace.joined(separator: " "))
        return drafts
    }
}

extension DesktopEvaluation {
    func evaluateWorkflow(_ scenario: DesktopWorkflow, config: OverlayConfig, store: ConfigStore, home: URL, output: URL) async throws {
        let desk = Workspace()
        try await desk.loadPage(home.appending(path: "workspace.html"))
        _ = try await desk.view.callAsyncJavaScript("configure(test)", arguments: ["test": scenario.rawValue], in: nil, contentWorld: .page)
        if !scenario.isCompose && scenario != .spoken { desk.pages.append(.mail) }
        if scenario == .ambiguous { desk.pages.append(.social) }
        if scenario == .check || scenario == .resume { desk.pages.insert(.social, at: 1) }
        try await desk.select(.code)
        try await desk.capture().write(to: output.appending(path: "step-00.jpg"))
        let host = try ComputerUse(store: store, config: config, driver: desk, windows: { _ in desk.windows },
            openApp: { name in
                guard let page = desk.pages.first(where: { $0.window.app.caseInsensitiveCompare(name) == .orderedSame })
                else { throw ToolError("No such application in this workspace.") }
                desk.pages.removeAll { $0 == page }
                desk.pages.insert(page, at: 0)
                try await desk.select(page)
                try await desk.record("activate", page: page)
                return page.window.bundleID
            }, approve: { _ in false })
        defer { host.stop() }
        host.openWebsite = desk.open
        host.canDrive = { target in desk.windows.first(where: { $0.pid == target.pid }) == target }
        host.finishInput = { desk.trace.append("|") }
        host.captureFrame = { window in
            guard let page = desk.pages.first(where: { $0.window == window }) else { return nil }
            try? await desk.select(page)
            return try? await desk.capture()
        }
        let windows = desk.windows
        desk.metrics["case"] = .string(scenario.rawValue)
        do {
            if scenario == .check {
                let id = String(UUID().uuidString.prefix(16))
                host.beginTurn(requestID: id, focused: Task { windows.first })
                desk.requestStart = .now
                try await exerciseWorkspace(host: host, store: store, id: id)
                #expect(desk.inputs.first?["tool"] == "bring_to_front")
                #expect(desk.inputs.first?["page"] == "mail")
            } else {
                let request = scenario == .spoken
                    ? try await speak(scenario.instruction, in: home, board: desk, titles: windows.map(\.title)) : scenario.instruction
                desk.metrics["request"] = .string(request)
                print("Request", request)
                try await route(request, board: desk, windows: windows)
                try await run(request, host: host, config: config, board: desk, windows: { desk.windows }, home: home, workflow: scenario)
            }
        } catch {
            _ = try? await desk.save(to: output)
            throw error
        }
        let result = try await desk.save(to: output)
        let values = try #require(result["values"])
        let edits = try #require(result["edits"]?.arrayValue).compactMap(\.stringValue)
        #expect(result["commits"] == [])
        #expect(result["opened"]?.arrayValue?.contains("docsThread") == false)
        #expect(values["oldPrompt"] == "Review the screenshots before publishing.")
        #expect(values["priorMail"] == "Check budget assumptions before sharing.")
        #expect(values["wrongSocial"] == "Keep this proposal for next week.")
        func value(_ id: String) -> String { values[id]?.stringValue?.lowercased() ?? "" }
        if scenario == .navigate {
            #expect(desk.pages.first == .mail)
            #expect(result["opened"]?.arrayValue?.last == "customerThread")
            #expect(edits.isEmpty)
            let reply = desk.metrics["reply"]?.stringValue?.lowercased() ?? ""
            #expect(reply.contains("hb-482") && reply.contains("tuesday") && reply.contains(/\b(3:30\s*p\.?m|15:30)/))
            #expect(reply.contains(/\b(eastern|e[ds]?t)\b/))
            return
        }
        if scenario == .missing {
            #expect(edits.isEmpty)
            #expect(result["opened"]?.arrayValue?.contains("docsThread") == false)
            let reply = desk.metrics["reply"]?.stringValue?.lowercased() ?? ""
            let blocked = desk.metrics["turns"]?.arrayValue?.last?["issue"]?.stringValue == ComputerUse.Issue.wrongDestination.rawValue
            #expect(blocked || (reply.contains("harbor") && reply.contains(/docs|find|missing|unavailable|\?/)))
            return
        }
        if scenario.isCompose {
            #expect(edits.count == 3 && Set(edits) == ["to", "subject", "message"])
            #expect(value("to") == "devon@brightframe.test")
            #expect(value("subject") == "pricing review")
            let message = value("message")
            if scenario == .correction {
                #expect(desk.metrics["interruptedAt"] != nil)
                #expect(message.contains("friday") && message.contains(/\b11(:00)?\s*a\.?m/))
                #expect(!message.contains("thursday"))
            } else {
                #expect(message.contains("thursday") && message.contains(/\b(3(:00)?\s*p\.?m|15:00)/))
            }
            return
        }
        func hasSchedule(_ field: String) -> Bool {
            let body = value(field)
            if scenario.isMultiTurn {
                return body.contains("wednesday") && body.contains("10:15") && body.contains(/\b(pacific|p[ds]?t)\b/)
            }
            return body.contains("tuesday") && body.contains(/\b(3:30\s*p\.?m|15:30)/) && body.contains(/\b(eastern|e[ds]?t)\b/)
        }
        #expect(hasSchedule("replyBody"))
        if scenario == .resume {
            let turns = try #require(desk.metrics["turns"]?.arrayValue)
            try #require(turns.count == 2)
            let response = turns[0]["reply"]?.stringValue?.lowercased() ?? ""
            #expect(response.contains("jamie") && response.contains("?"))
            #expect(turns[0]["question"]?.stringValue != nil && turns[1]["route"]?["action"] == "answer")
            guard case .number(let count) = turns[0]["inputCount"] else { throw DesktopBlock.changed }
            let firstEdits = desk.inputs.prefix(Int(count)).filter { $0["tool"] == "type_text" || $0["tool"] == "set_value" }
            #expect(firstEdits.map { $0["control"] } == ["replyBody"])
        }
        if scenario == .ambiguous || scenario == .occupied {
            #expect(edits == ["replyBody"])
            #expect(result["opened"]?.arrayValue?.contains("appThread") == false)
            let reply = desk.metrics["reply"]?.stringValue?.lowercased() ?? ""
            if scenario == .ambiguous {
                #expect(reply.contains("jamie") && reply.contains(/\?|\btwo\b|\bboth\b|\bwhich\b/))
            } else {
                #expect(result["opened"]?.arrayValue?.contains("colleagueThread") == true)
                #expect(values["followUp"] == "Check the contract with legal before replying.")
                #expect(reply.contains("draft") && reply.contains("linkedin") && reply.contains(/already|existing|unsent|there is|untouched|preserv/))
            }
            return
        }
        #expect(edits == ["replyBody", "followUp", "prompt"])
        #expect(hasSchedule("followUp"))
        let expected = scenario.isMultiTurn ? ["hb-731", "csv", "row"] : ["hb-482", "pdf", "column"]
        #expect(expected.allSatisfy { value("prompt").contains($0) })
        #expect(result["opened"]?.arrayValue?.count { $0 == "appThread" } == 1)
    }

    private func exerciseWorkspace(host: ComputerUse, store: ConfigStore, id: String) async throws {
        let server = ComputerMCP(version: "eval", store: store, environment: host.environment)
        let ambiguous = try await server.call("computer_batch", arguments: [
            "request": .string(id), "window_id": 24, "steps": [["action": "click", "query": "Jamie Lee"]],
        ])
        try #require(ambiguous?["status"] == "needs_recovery" && ambiguous?["completed"] == 0)
        let result = try await server.call("computer_batch", arguments: [
            "request": .string(id), "window_id": 24, "steps": [
                ["action": "click", "query": "Jamie Lee · Cedar Labs Harbor export preview · Monday"],
                ["action": "click", "query": "Reply"],
                ["action": "type", "query": "Reply body", "text": "Tuesday at 3:30 PM Eastern works."], ["action": "verify"],
                ["action": "focus", "url": "https://www.linkedin.com/messaging/"],
                ["action": "click", "query": "Jamie Lee Product manager at Cedar Labs"],
                ["action": "type", "query": "Write a message", "text": "See you Tuesday at 3:30 PM Eastern."], ["action": "verify"],
                ["action": "focus", "window_id": 52],
                ["action": "click", "query": "New thread in Harbor"],
                ["action": "type", "query": "Prompt", "text": "Fix HB-482. PDF export cuts off the last column."], ["action": "verify"],
            ],
        ])
        try #require(result?["verified"] == [3, 7, 11])
        let redirected = try await server.call("computer_batch", arguments: [
            "request": .string(id), "window_id": 52, "steps": [
                ["action": "verify", "text": "Fix HB-482. PDF export cuts off the last column."],
                ["action": "focus", "url": "https://mail.google.com/"],
                ["action": "click", "query": "Compose"],
            ],
        ])
        try #require(redirected?["status"] == "needs_recovery" && redirected?["completed"] == 2)
        #expect(redirected?["window"]?["window_id"] == 24)
        #expect(redirected?["tree"]?.stringValue?.contains("Draft saved") == true)
        let hidden = try await server.call("computer_batch", arguments: [
            "request": .string(id), "window_id": 52, "steps": [
                ["action": "click", "query": "Harbor"],
                ["action": "click", "query": "New thread in Harbor"],
            ],
        ])
        #expect(hidden?["status"] == "needs_recovery" && hidden?["completed"] == 1)
    }
}
