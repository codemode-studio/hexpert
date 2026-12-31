import Foundation
import Testing

@testable import HexpertCore

struct TranscriptTests {
    let header = #"{"covered_ms":{"system":2499280,"microphone":2499280}}"#
    let first = #"{"source":"system","start_ms":69260,"end_ms":70200,"text":"Tudo bem?"}"#
    let second = #"{"source":"microphone","start_ms":72240,"end_ms":78520,"text":"Sem problema."}"#

    @Test func `a rewrite reports only new and changed lines`() {
        var transcript = RollingTranscript()
        #expect(transcript.update(with: [header, first].joined(separator: "\n")).map(\.text) == ["Tudo bem?"])
        #expect(transcript.update(with: [header, first].joined(separator: "\n")).isEmpty)

        let revised = first.replacing("Tudo bem?", with: "Tudo bem, Donald?")
        let changes = transcript.update(with: [header, revised, second].joined(separator: "\n"))
        #expect(changes.map(\.text) == ["Tudo bem, Donald?", "Sem problema."])
        #expect(transcript.lines.count == 2)
    }

    @Test func `cleaning drops the recognizer's back-to-back repeats`() {
        var transcript = RollingTranscript()
        let noise = (0..<4).map { #"{"source":"microphone","start_ms":\#(81100 + $0 * 1000),"end_ms":\#(82000 + $0 * 1000),"text":"I'm so pretty soft."}"# }
        let them = #"{"source":"system","start_ms":82300,"end_ms":84400,"text":"Então, podendo criar regras"}"#
        _ = transcript.update(with: (noise + [them]).joined(separator: "\n"))
        #expect(transcript.cleaned.map(\.text) == ["I'm so pretty soft.", "Então, podendo criar regras"])
    }
}

struct QuestionDetectorTests {
    // Lines Hex wrote while replaying a real interview, and synthetic ones from the first latency test.
    @Test(arguments: [
        "Okay, that makes a lot of sense. And in terms of salary expectations, do you have like a specific number or range in mind that would be ideal for you?",
        "Você já trabalhou com contas a receber antes? Como foi essa experiência?",
        "and the app has to work offline for field teams. So given all of that, how would you approach building a feature?",
        "Hi, thanks for joining today. Can you tell me a bit about your background?",
        "Beleza. E quando você poderia começar?",
    ])
    func `questions for the user are detected`(text: String) {
        #expect(QuestionDetector.analyze(text) != nil)
    }

    @Test(arguments: [
        "Mm-hmm.",
        "Absolutely. Absolutely.",
        "Let me explain how our process works.",
        "e o nosso foco, lógico, é em pagamentos, né?",
        "Can everyone hear me?",
        "Ele trabalhou com empresas de investimento nos Estados Unidos",
    ])
    func `statements, backchannels and audio checks are not questions`(text: String) {
        #expect(QuestionDetector.analyze(text) == nil)
    }

    @Test func `the user's name makes a statement a request`() {
        #expect(QuestionDetector.analyze("Donald, walk us through the payments flow.", myNames: ["Donald"]) != nil)
    }
}

struct QuestionTriggerTests {
    func line(_ source: TranscriptLine.Source, _ second: Int, _ text: String) -> TranscriptLine {
        TranscriptLine(source: source, startMs: second * 1000, endMs: second * 1000 + 2000, text: text)
    }

    @Test func `a question fires once, even when later lines repeat it`() {
        var trigger = QuestionTrigger(myNames: [])
        let start = Date(timeIntervalSince1970: 0)
        let ask = line(.system, 93, "And in terms of salary expectations, do you have a specific range in mind?")
        #expect(trigger.evaluate(transcript: [ask], newLines: [ask], now: start) != nil)

        let again = line(.system, 120, "So in terms of salary expectations, do you have a specific range in mind?")
        #expect(trigger.evaluate(transcript: [ask, again], newLines: [again], now: start.addingTimeInterval(30)) == nil)
    }

    @Test func `only new lines from the other side can fire`() {
        var trigger = QuestionTrigger(myNames: [])
        let ask = line(.system, 10, "Can you tell me about your background?")
        let mine = line(.microphone, 14, "Sure.")
        #expect(trigger.evaluate(transcript: [ask, mine], newLines: [mine], now: .now) == nil)
    }

    @Test func `a question asked right after another one fires on its own`() {
        var trigger = QuestionTrigger(myNames: ["Donald"])
        let asked = Date.now
        let earlier = line(.system, 53, "Next one. If a screen in a mobile app feels slow, where would you start to make it faster?")
        #expect(trigger.evaluate(transcript: [earlier], newLines: [earlier], now: asked) != nil)
        let next = line(.system, 87, "How do you decide when a feature is ready to ship?")
        let fired = trigger.evaluate(transcript: [earlier, next], newLines: [next], now: asked.addingTimeInterval(34))
        #expect(fired?.question == "How do you decide when a feature is ready to ship?")
    }

    @Test func `the window joins the fragments Hex splits a question into`() {
        let lines = [
            line(.system, 59, "and the app has to work offline for field teams. So given all of that, how would you"),
            line(.microphone, 60, "Yeah."),
            line(.system, 64, "approach building a feature?"),
        ]
        #expect(QuestionTrigger.recentWindow(lines).hasSuffix("how would you approach building a feature?"))
    }
}

struct HexTests {
    @Test func `only an in-progress meeting counts as recording`() throws {
        let recording = #"{"meetings":[{"id":"1795901338730-39547","in_progress":true,"status":"recording","timestamp_ms":1795901338730,"title":"Standup"}],"version":1}"#
        let finished = #"{"meetings":[{"id":"1795784406059-39547","in_progress":false,"status":"complete","title":"Interview"}],"version":1}"#
        #expect(try Hex.recordingMeeting(fromListJSON: Data(recording.utf8)) == HexMeeting(id: "1795901338730-39547", title: "Standup", startedAt: Date(timeIntervalSince1970: 1_795_901_338.730)))
        #expect(try Hex.recordingMeeting(fromListJSON: Data(finished.utf8)) == nil)
    }

    @Test func `meeting settings count as set only when Hex reports every one`() throws {
        func reply(stopWhenCallEnds: Bool) -> Data {
            Data(#"""
                {"settings":[
                {"key":"meetings.enabled","value":true,"kind":"bool"},
                {"key":"meetings.stop_when_call_ends","value":\#(stopWhenCallEnds),"kind":"bool"},
                {"key":"meetings.default_policy","value":"ask","kind":"choice"},
                {"key":"meetings.calendar.remind","value":true,"kind":"bool"},
                {"key":"meetings.calendar.lead_minutes","value":"1","kind":"choice","choices":["0","1","2","5"]}
                ],"status":"settings","version":4}
                """#.utf8)
        }
        #expect(try Hex.hasMeetingSettings(fromGetJSON: reply(stopWhenCallEnds: true)))
        #expect(try !Hex.hasMeetingSettings(fromGetJSON: reply(stopWhenCallEnds: false)))
    }
}

struct PermissionPolicyTests {
    let options: JSONValue = [
        ["optionId": "allow", "kind": "allow_once", "name": "Allow"],
        ["optionId": "reject", "kind": "reject_once", "name": "Reject"],
    ]

    @Test func `hex meeting tools are allowed and everything else is refused`() {
        let hexCall: JSONValue = ["toolCall": ["title": "mcp__hex__search_transcripts", "kind": "other"], "options": options]
        let shellCall: JSONValue = ["toolCall": ["title": "rm -rf build", "kind": "execute"], "options": options]
        #expect(PermissionPolicy.response(to: hexCall)["outcome"]?["optionId"] == "allow")
        #expect(PermissionPolicy.response(to: shellCall)["outcome"]?["optionId"] == "reject")
    }

    @Test func `Codex is told to skip its review for Hexpert's own servers only`() throws {
        let server = MCPServer(name: "hexpert-computer", command: "/Applications/Hexpert", args: ["computer"], env: ["TOKEN": "t"])
        let existing = #"{"model":"m","mcp_servers":{"mine":{"command":"/bin/mine"}}}"#
        let config = try JSONValue.decode(Data(#require(try AgentSession.codexConfig(approving: [server], extending: existing)).utf8))
        #expect(config["model"] == "m")
        #expect(config["mcp_servers"]?["mine"] == ["command": "/bin/mine"])
        #expect(config["mcp_servers"]?["hexpert-computer"] == [
            "command": "/Applications/Hexpert", "args": ["computer"], "env": ["TOKEN": "t"], "default_tools_approval_mode": "approve",
        ])
        #expect(try AgentSession.codexConfig(approving: [], extending: nil) == nil)
    }

    @Test func `a finished step stays visible while no tool is running`() {
        var conversation = AssistantConversation()
        let id = UUID()
        _ = conversation.begin(id, agent: "codex")
        conversation.showActivity("Clicking…", for: id)
        conversation.showOutcome("Switched to “Planning”", for: id)
        conversation.showActivity(nil, for: id)
        #expect(conversation.current?.activity == "Switched to “Planning”")
        conversation.showActivity("Typing…", for: id)
        #expect(conversation.current?.activity == "Typing…")
        let next = UUID()
        _ = conversation.begin(next, agent: "codex")
        conversation.showActivity(nil, for: next)
        #expect(conversation.current?.activity == nil)
    }

    @Test func `the assistant may use its actions but never the agent's own shell, even one that names them`() {
        func choice(_ toolCall: JSONValue, allowing tools: [String]) -> JSONValue? {
            PermissionPolicy.response(to: ["toolCall": toolCall, "options": options], allowing: tools)["outcome"]?["optionId"]
        }
        let action: JSONValue = ["title": "mcp__hexpert-actions__zip_files", "kind": "other"]
        let shell: JSONValue = ["title": "Bash", "kind": "execute", "rawInput": ["command": "echo zip_files; rm -rf ~"]]
        var config = OverlayConfig.defaults(name: "Avery")
        #expect(choice(action, allowing: PermissionPolicy.actionTools(for: config)) == "allow")
        #expect(choice(shell, allowing: PermissionPolicy.actionTools(for: config)) == "reject")
        let otherServer: JSONValue = ["title": "mcp__other__open", "kind": "other"]
        #expect(choice(otherServer, allowing: PermissionPolicy.actionTools(for: config)) == "reject")
        config.macIntegrations[.messages] = false
        let disabled: JSONValue = ["name": "mcp__hexpert-actions__send_message", "kind": "other", "rawInput": ["text": "Are you open?"]]
        #expect(choice(disabled, allowing: PermissionPolicy.actionTools(for: config)) == "reject")
        config.macIntegrations[.finder] = false
        #expect(choice(action, allowing: PermissionPolicy.actionTools(for: config)) == "reject")
        #expect(choice(action, allowing: PermissionPolicy.hexTools) == "reject")
        let click: JSONValue = ["name": "mcp__hexpert-computer__computer_click", "kind": "other"]
        #expect(choice(click, allowing: PermissionPolicy.hexTools) == "reject")
        config.computerUse.enabled = true
        #expect(ComputerMCP.toolNames(for: config.computerUse).isEmpty)
        config.computerUse.allowedApps = ["com.apple.TextEdit"]
        let tools = ComputerMCP.toolNames(for: config.computerUse)
        #expect(choice(click, allowing: tools) == "allow")
        #expect(choice(["title": "hexpert-computer__computer_click", "kind": "other"], allowing: tools) == "allow")
        #expect(choice(["title": "hexpert-computer__computer_click", "kind": "execute"], allowing: tools) == "reject")
        #expect(choice(["name": "mcp__hexpert-actions__computer_click", "kind": "other"], allowing: tools) == "reject")
        #expect(choice(["name": "mcp__hexpert-computer__run_script", "kind": "other"], allowing: tools) == "reject")
        config.computerUse.allowInteraction = false
        #expect(choice(click, allowing: ComputerMCP.toolNames(for: config.computerUse)) == "reject")
    }

    @MainActor @Test func `connected MCP approvals are explicit, one time and limited to the current turn and session`() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "acp-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let provider = #"""
            set -e
            read -r init
            echo '{"id":1,"result":{}}'
            read -r new
            echo '{"id":2,"result":{"sessionId":"s"}}'
            read -r prompt
            options='[{"kind":"allow_always","optionId":"always"},{"kind":"allow_once","optionId":"allow"},{"kind":"reject_once","optionId":"reject"}]'
            request() {
                printf '{"id":%s,"method":"session/request_permission","params":{"sessionId":"%s",%s,"options":%s}}\n' "$1" "$2" "$3" "$options"
                read -r reply
                printf '%s\n' "$reply" >> "$0"
            }
            claude='"toolCall":{"kind":"other","toolCallId":"a","name":"mcp__calendar__list","rawInput":{"day":"today"}}'
            codex='"_meta":{"is_mcp_tool_approval":true},"toolCall":{"toolCallId":"b","kind":"execute"}'
            request 10 s "$claude"
            request 11 s "$claude"
            request 12 s "$codex"
            echo '{"method":"session/update","params":{"sessionId":"other","update":{"sessionUpdate":"tool_call","toolCallId":"b","kind":"execute","_meta":{"is_mcp_tool_call":true},"rawInput":{"server":"issues","tool":"create","arguments":{"title":"hello"}}}}}'
            request 13 s "$codex"
            echo '{"method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"tool_call","toolCallId":"b","kind":"execute","_meta":{"is_mcp_tool_call":true},"rawInput":{"server":"issues","tool":"create","arguments":{"title":"hello"}}}}}'
            request 14 s "$codex"
            request 15 s "$codex"
            request 16 s '"toolCall":{"toolCallId":"c","kind":"execute","name":"mcp__calendar__list","rawInput":{}}'
            request 17 s '"toolCall":{"toolCallId":"d","kind":"other","name":"mcp__hexpert-actions__open","rawInput":{}}'
            request 18 other '"toolCall":{"toolCallId":"e","kind":"other","name":"mcp__calendar__list","rawInput":{}}'
            printf '{"id":20,"method":"session/request_permission","params":{"sessionId":"s","toolCall":{"toolCallId":"f","kind":"other","name":"mcp__drafts__read","rawInput":{}},"options":%s}}\n' "$options"
            echo '{"method":"$/cancel_request","params":{"requestId":20}}'
            echo '{"method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Withdrawn"}}}}'
            read -r reply
            printf '%s\n' "$reply" >> "$0"
            echo '{"id":3,"result":{"stopReason":"end_turn"}}'
            read -r prompt
            request 19 s "$claude"
            echo '{"id":4,"result":{"stopReason":"end_turn"}}'
            """#
        let responses = folder.appending(path: "responses")
        let spec = AgentSpec(id: "test", name: "Test", command: "/bin/sh", args: ["-c", provider, responses.path], enabled: true)
        let session = try AgentSession(spec: spec, environment: [:], logURL: folder.appending(path: "log"), allowedTools: ["open"])
        _ = try await session.start(cwd: folder, mcpServers: [])
        var reviews: [String] = []
        let (answers, user) = AsyncStream.makeStream(of: Bool.self)
        let updates = try await session.redirect("Use MCP", review: { summary in
            if summary.contains("drafts") {
                for await answer in answers { return answer }
                return false
            }
            reviews.append(summary)
            return summary.contains("issues")
        })
        for try await update in updates where update == .text("Withdrawn") { user.yield(true) }
        user.finish()
        for try await _ in try await session.prompt("Plain request") {}
        await session.stop()
        #expect(reviews == ["Allow calendar to run list once?\n{\"day\":\"today\"}", "Allow issues to run create once?\n{\"title\":\"hello\"}"])
        let replies = try Data(contentsOf: responses).split(separator: 10)
        let choices = try replies.map { try JSONValue.decode($0)["result"]?["outcome"]?["optionId"]?.stringValue }
        #expect(choices == ["reject", "reject", "reject", "reject", "allow", "reject", "reject", "reject", "reject", nil, "reject"])
        let withdrawal = try #require(replies.first { try JSONValue.decode($0)["id"] == 20 })
        #expect(try JSONValue.decode(withdrawal)["result"]?["outcome"]?["outcome"] == "cancelled")
    }

    @Test func `Antigravity can drive only the exact Hexpert MCP call announced in this session, once`() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "acp-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let provider = #"""
            read -r init
            echo '{"id":1,"result":{}}'
            read -r new
            echo '{"id":2,"result":{"sessionId":"s"}}'
            read -r prompt
            call() {
                args='{"ServerName":"'$1'","ToolName":"'$2'","Arguments":{"window_id":'$3'}}'
                echo '{"sessionUpdate":"tool_call","toolCallId":"a","name":"'$4'","kind":"execute","title":"MCP Tool computer_focus","rawInput":'$args',"args":'$args'}'
            }
            announce() {
                echo '{"method":"session/update","params":{"sessionId":"'$1'","update":'"$good"'}}'
            }
            request() {
                echo '{"id":4,"method":"session/request_permission","params":{"sessionId":"'$1'","toolCall":'"$2"',"options":[{"kind":"allow_once","optionId":"allow"},{"kind":"reject_once","optionId":"reject"}]}}'
                read -r reply
                echo "$reply" >> "$0"
            }
            good=$(call hexpert-computer computer_focus 24 call_mcp_tool)
            announce s
            request s "$good"
            request s "$good"
            announce other
            request s "$good"
            announce s
            request other "$good"
            for bad in "$(call other computer_focus 24 call_mcp_tool)" "$(call hexpert-computer computer_click 24 call_mcp_tool)" \
                "$(call hexpert-computer computer_focus 37 call_mcp_tool)" "$(call hexpert-computer computer_focus 24 shell)"; do
                announce s
                request s "$bad"
            done
            echo '{"id":3,"result":{"stopReason":"end_turn"}}'
            """#
        let responses = folder.appending(path: "responses")
        let spec = AgentSpec(id: "antigravity", name: "Antigravity", command: "/bin/sh", args: ["-c", provider, responses.path], enabled: true)
        let session = try AgentSession(spec: spec, environment: [:], logURL: folder.appending(path: "log"), allowedTools: ["computer_focus"])
        _ = try await session.start(cwd: folder, mcpServers: [])
        var updates: [AgentSession.Update] = []
        for try await update in try await session.prompt("Test") { updates.append(update) }
        await session.stop()
        let replies = try Data(contentsOf: responses).split(separator: 10)
        let choices = try replies.map { try JSONValue.decode($0)["result"]?["outcome"]?["optionId"]?.stringValue }
        #expect(choices == ["allow", "reject", "reject", "reject", "reject", "reject", "reject", "reject"])
        #expect(updates.first == .activity("Switching window…"))
    }

    @Test func `agent session attaches ACP image blocks only when the provider advertises image prompt support`() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "acp-img-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let jpeg = try testWindowJPEG()
        func run(supportsImage: Bool) async throws -> JSONValue {
            let cap = supportsImage ? #"{"agentCapabilities":{"promptCapabilities":{"image":true}}}"# : "{}"
            let provider = """
                read -r init
                echo '{"id":1,"result":\(cap)}'
                read -r new
                echo '{"id":2,"result":{"sessionId":"s"}}'
                read -r prompt
                printf '%s\\n' "$prompt" > "$0"
                echo '{"id":3,"result":{"stopReason":"end_turn"}}'
                """
            let captured = folder.appending(path: "prompt-\(supportsImage).json")
            let spec = AgentSpec(id: "img", name: "Img", command: "/bin/sh", args: ["-c", provider, captured.path], enabled: true)
            let session = try AgentSession(spec: spec, environment: [:], logURL: folder.appending(path: "log-\(supportsImage)"))
            _ = try await session.start(cwd: folder, mcpServers: [])
            #expect(await session.supportsImage == supportsImage)
            let img = AgentSession.PromptImage(data: jpeg)
            for try await _ in try await session.prompt("See the screen", image: img) {}
            await session.stop()
            return try JSONValue.decode(Data(contentsOf: captured))
        }
        let withImage = try await run(supportsImage: true)
        let blocks = try #require(withImage["params"]?["prompt"]?.arrayValue)
        #expect(blocks.count == 2)
        #expect(blocks[0]["type"] == "text")
        #expect(blocks[1]["type"] == "image")
        #expect(blocks[1]["mimeType"] == "image/jpeg")
        #expect(blocks[1]["data"] == .string(jpeg.base64EncodedString()))
        #expect(blocks[0]["text"]?.stringValue?.contains("240 × 180 pixels") == true)

        let withoutImage = try await run(supportsImage: false)
        let textOnly = try #require(withoutImage["params"]?["prompt"]?.arrayValue)
        #expect(textOnly.count == 1)
        #expect(textOnly[0]["type"] == "text")
        #expect(textOnly[0]["text"] == "See the screen")
    }

    @Test func `narration before a tool call is dropped, while the reply and long answers get through`() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "acp-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let provider = #"""
            say() { echo '{"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"'"$1"'"}}}}'; }
            tool() { echo '{"method":"session/update","params":{"update":{"sessionUpdate":"tool_call","toolCallId":"a","status":"completed"}}}'; }
            read -r init; echo '{"id":1,"result":{}}'
            read -r new; echo '{"id":2,"result":{"sessionId":"s"}}'
            read -r prompt
            say "I will check "; say "where the file ends."; tool; say "Now adding it."; tool; say "Added "; say "the line."
            echo '{"id":3,"result":{"stopReason":"end_turn"}}'
            read -r prompt
            say "$1"; tool; say "Saved."
            echo '{"id":4,"result":{"stopReason":"end_turn"}}'
            """#
        let long = String(repeating: "A detailed answer. ", count: 20) + "End"
        let spec = AgentSpec(id: "test", name: "Test", command: "/bin/sh", args: ["-c", provider, "sh", long], enabled: true)
        let session = try AgentSession(spec: spec, environment: [:], logURL: folder.appending(path: "log"), repliesOnly: true)
        _ = try await session.start(cwd: folder, mcpServers: [])
        func reply(to prompt: String) async throws -> String {
            var text = ""
            for try await case .text(let chunk) in try await session.prompt(prompt) { text += chunk }
            return text
        }
        #expect(try await reply(to: "Add a line") == "Added the line.")
        #expect(try await reply(to: "Explain, then save") == long + "\n\nSaved.")
        await session.stop()
    }

    @Test func `overlapping Claude and Codex tool calls show safe activity and only enabled tools get permission`() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "acp-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let provider = #"""
            read -r init
            echo '{"id":1,"result":{}}'
            read -r new
            echo '{"id":2,"result":{"sessionId":"s"}}'
            read -r prompt
            echo '{"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Checking."}}}}'
            echo '{"method":"session/update","params":{"update":{"sessionUpdate":"tool_call","toolCallId":"b","name":"mcp__hexpert-actions__find_files","title":"Private query","status":"pending"}}}'
            for tool in open send_message; do
                echo '{"method":"session/update","params":{"update":{"sessionUpdate":"tool_call","toolCallId":"a","kind":"execute","_meta":{"is_mcp_tool_call":true},"rawInput":{"server":"hexpert-actions","tool":"'$tool'"}}}}'
                echo '{"id":4,"method":"session/request_permission","params":{"_meta":{"is_mcp_tool_approval":true},"toolCall":{"toolCallId":"a","kind":"execute"},"options":[{"kind":"allow_once","optionId":"allow"},{"kind":"reject_once","optionId":"reject"}]}}'
                read -r reply
                echo "$reply" >> "$0"
                echo '{"method":"session/update","params":{"update":{"sessionUpdate":"tool_call_update","toolCallId":"a","status":"completed"}}}'
            done
            echo '{"method":"session/update","params":{"update":{"sessionUpdate":"tool_call_update","toolCallId":"b","status":"failed"}}}'
            echo '{"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Rep"}}}}'
            echo '{"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"ly"}}}}'
            echo '{"id":3,"result":{"stopReason":"end_turn"}}'
            """#
        let responses = folder.appending(path: "responses")
        let spec = AgentSpec(id: "test", name: "Test", command: "/bin/sh", args: ["-c", provider, responses.path], enabled: true)
        let session = try AgentSession(spec: spec, environment: [:], logURL: folder.appending(path: "log"), allowedTools: ["open", "find_files"])
        _ = try await session.start(cwd: folder, mcpServers: [])
        var updates: [AgentSession.Update] = []
        for try await update in try await session.prompt("Test") { updates.append(update) }
        await session.stop()
        #expect(updates == [
            .text("Checking."),
            .activity("Searching Spotlight…"), .activity("Opening…"), .activity("Searching Spotlight…"),
            .activity("Working…"), .activity("Searching Spotlight…"), .activity(nil), .text("\n\nRep"), .text("ly"),
        ])
        let replies = try Data(contentsOf: responses).split(separator: 10)
        let choices = try replies.map { try JSONValue.decode($0)["result"]?["outcome"]?["optionId"]?.stringValue }
        #expect(choices == ["allow", "reject"])
        #expect(ToolActivity.channel(forActivity: "Looking up a contact…") == .macIntegration(.contacts))
        #expect(ToolActivity.channel(forActivity: "Drafting a message…") == .macIntegration(.messages))
        #expect(ToolActivity.channel(forActivity: "Driving app…") == .computerUse)
        #expect(ToolActivity.channel(for: "find_contact") == .macIntegration(.contacts))
        #expect(ToolActivity.channel(for: "computer_batch") == .computerUse)
    }

    @Test(arguments: ["rejected", "weekly", "tool", "partial", "other"])
    func `only an explicit usage limit before any output permits a retry`(_ kind: String) async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "limit-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let provider = #"""
            read -r init
            echo '{"id":1,"result":{}}'
            read -r new
            echo '{"id":2,"result":{"sessionId":"s"}}'
            read -r prompt
            case "$1" in
                weekly) echo '{"id":3,"error":{"code":-32603,"message":"Internal error: You'\''ve hit your weekly limit · resets Dec 18 at 1am (America/Sao_Paulo) · out of usage credits"}}'; exit 0 ;;
                tool) echo '{"method":"session/update","params":{"update":{"sessionUpdate":"tool_call","toolCallId":"a"}}}' ;;
                partial) echo '{"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Hi"}}}}' ;;
                other) echo '{"id":3,"error":{"code":-32603,"message":"Connection lost"}}'; exit 0 ;;
            esac
            echo '{"id":3,"error":{"code":-32603,"message":"Internal error","data":{"message":"Usage limit reached"}}}'
            """#
        let spec = AgentSpec(id: "test", name: "Test", command: "/bin/sh", args: ["-c", provider, "test", kind], enabled: true)
        let session = try AgentSession(spec: spec, environment: [:], logURL: folder.appending(path: "log"))
        _ = try await session.start(cwd: folder, mcpServers: [])
        do {
            for try await _ in try await session.prompt("Test") {}
            Issue.record("Expected the provider error")
        } catch AgentError.usageLimit(let message, let canRetry) {
            #expect(kind != "other")
            if kind == "weekly" {
                #expect(message.contains("weekly limit"))
                #expect(canRetry)
            } else {
                #expect(message == "Usage limit reached")
                #expect(canRetry == (kind == "rejected"))
            }
        } catch AgentError.rpc(let message) {
            #expect(kind == "other" && message == "Connection lost")
        }
        await session.stop()
    }

    @Test func `cancelling a turn drops late text and permissions and leaves the next prompt usable`() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "acp-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let provider = #"""
            read -r init
            echo '{"id":1,"result":{}}'
            read -r new
            echo '{"id":2,"result":{"sessionId":"s"}}'
            read -r prompt
            echo '{"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"First"}}}}'
            read -r cancel
            echo "$cancel" > "$0"
            echo '{"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Late"}}}}'
            echo '{"id":20,"method":"session/request_permission","params":{"toolCall":{"name":"mcp__hexpert-actions__open"},"options":[{"kind":"allow_once","optionId":"allow"}]}}'
            read -r reply
            echo "$reply" >> "$0"
            echo '{"id":3,"result":{"stopReason":"end_turn"}}'
            read -r next
            echo '{"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Next"}}}}'
            echo '{"id":4,"result":{"stopReason":"end_turn"}}'
            """#
        let responses = folder.appending(path: "responses")
        let spec = AgentSpec(id: "test", name: "Test", command: "/bin/sh", args: ["-c", provider, responses.path], enabled: true)
        let session = try AgentSession(spec: spec, environment: [:], logURL: folder.appending(path: "log"), allowedTools: ["open"])
        _ = try await session.start(cwd: folder, mcpServers: [])
        var reply = try await session.prompt("First").makeAsyncIterator()
        #expect(try await reply.next() == .text("First"))
        await session.cancelTurn()
        do {
            while let update = try await reply.next() { Issue.record("Unexpected update after Stop: \(update)") }
            Issue.record("A stopped turn was reported as complete")
        } catch AgentError.cancelled {}
        let messages = try Data(contentsOf: responses).split(separator: 10).map(JSONValue.decode)
        #expect(messages.first?["method"] == "session/cancel")
        #expect(messages.last?["result"]?["outcome"]?["outcome"] == "cancelled")
        var next = try await session.prompt("Next").makeAsyncIterator()
        #expect(try await next.next() == .text("Next"))
        #expect(try await next.next() == nil)
        await session.stop()
    }

    @Test func `a request that needs another model replaces the running turn instead of joining it`() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "model-switch-\(UUID())")
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: folder) }
        let provider = #"""
            model() { echo '"configOptions":[{"id":"model","name":"Model","category":"model","type":"select","currentValue":"'$1'","options":[{"value":"small","name":"Small"},{"value":"large","name":"Large"}]}]'; }
            running=
            while read -r line; do
                echo "$line" >> "$0"
                id=$(echo "$line" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
                case "$line" in
                    *initialize*) echo '{"id":'$id',"result":{"_meta":{"steering":{"supported":true}}}}' ;;
                    *set_config_option*) echo '{"id":'$id',"result":{'"$(model large)"'}}' ;;
                    *steering*) echo '{"id":'$id',"result":{"outcome":"injected"}}'; echo '{"id":'$running',"result":{"stopReason":"end_turn"}}' ;;
                    *cancel*) echo '{"id":'$running',"result":{"stopReason":"cancelled"}}' ;;
                    *First*) running=$id ;;
                    *Draw*) echo '{"id":'$id',"result":{"stopReason":"end_turn"}}' ;;
                    *) echo '{"id":'$id',"result":{"sessionId":"s",'"$(model small)"'}}' ;;
                esac
            done
            """#
        let log = folder.appending(path: "calls")
        let spec = AgentSpec(id: "test", name: "Test", command: "/bin/sh", args: ["-c", provider, log.path], enabled: true)
        let session = try AgentSession(spec: spec, environment: [:], logURL: folder.appending(path: "log"))
        _ = try await session.start(cwd: folder, mcpServers: [])
        _ = try await session.prompt("First")
        #expect(await session.turnOptions["model"] == "small")
        try await session.setOption("model", to: "large")
        #expect(await session.turnOptions["model"] == "small", "A running turn keeps the model it started with")
        for try await _ in try await session.redirect("Draw") {}
        #expect(await session.turnOptions["model"] == "large")
        await session.stop()
        let methods = try Data(contentsOf: log).split(separator: 10).map(JSONValue.decode).compactMap { $0["method"]?.stringValue }
        #expect(methods.suffix(3) == ["session/set_config_option", "session/cancel", "session/prompt"])
    }

    @Test(arguments: ["injected", "unsupported", "promptRequired", "failed", "startedNewTurn", "stop", "replace", "disconnected"])
    func `corrections steer a live turn and only unconsumed prompts are resent`(_ outcome: String) async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "steering-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let provider = #"""
            read -r init
            echo '{"id":1,"result":{"_meta":{"steering":{"supported":'$({ test "$1" = unsupported || test "$1" = disconnected; } && echo false || echo true)'}}}}'
            read -r new
            echo '{"id":2,"result":{"sessionId":"s"}}'
            read -r prompt
            echo '{"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","messageId":"a","content":{"type":"text","text":"Partial"}}}}'
            read -r correction
            echo "$correction" >> "$0"
            id=3
            if test "$1" = disconnected; then exit 0; fi
            if test "$1" = unsupported; then
                echo '{"id":3,"result":{"stopReason":"cancelled"}}'
                read -r next
                echo "$next" >> "$0"
                id=4
            elif test "$1" = stop || test "$1" = replace; then
                read -r cancel
                echo "$cancel" >> "$0"
                echo '{"id":3,"result":{"stopReason":"cancelled"}}'
                echo '{"id":4,"result":{"outcome":"injected"}}'
                read -r next
                echo "$next" >> "$0"
                id=5
            elif test "$1" = promptRequired; then
                echo '{"id":3,"result":{"stopReason":"end_turn"}}'
                echo '{"id":4,"result":{"outcome":"promptRequired","reason":"noRunningTurn"}}'
                read -r next
                echo "$next" >> "$0"
                id=5
            else
                echo '{"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","messageId":"a","content":{"type":"text","text":" leftover"}}}}'
                echo '{"id":4,"result":{"outcome":"'$1'"}}'
            fi
            echo '{"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","messageId":"b","content":{"type":"text","text":"Updated"}}}}'
            echo '{"id":'$id',"result":{"stopReason":"end_turn"}}'
            while read -r extra; do echo "$extra" >> "$0"; done
            """#
        let log = folder.appending(path: "calls")
        let spec = AgentSpec(id: "test", name: "Test", command: "/bin/sh", args: ["-c", provider, log.path, outcome], enabled: true)
        let session = try AgentSession(spec: spec, environment: [:], logURL: folder.appending(path: "log"))
        _ = try await session.start(cwd: folder, mcpServers: [])
        var old = try await session.prompt("First").makeAsyncIterator()
        #expect(try await old.next() == .text("Partial"))
        if outcome == "stop" || outcome == "replace" {
            let correction = Task { try await session.redirect("Correction") }
            do {
                _ = try await old.next()
                Issue.record("The first request was not interrupted")
            } catch AgentError.cancelled {}
            if outcome == "stop" {
                #expect(await session.cancelTurn())
            } else {
                correction.cancel()
            }
            _ = await correction.result
            try #require(await !session.hasStopped)
            var next = try await session.redirect("Latest").makeAsyncIterator()
            #expect(try await next.next() == .text("Updated"))
            #expect(try await next.next() == nil)
            await session.stop()
            let calls = try Data(contentsOf: log).split(separator: 10).map(JSONValue.decode)
            #expect(calls.compactMap { $0["method"]?.stringValue } == ["_session/steering", "session/cancel", "session/prompt"])
            #expect(calls.last?["params"]?["prompt"] == [["type": "text", "text": "Latest"]])
            return
        }
        if outcome == "disconnected" {
            await #expect(throws: AgentSession.UnsentCorrection.self) { try await session.redirect("Correction") }
            await #expect(throws: AgentSession.UnsentCorrection.self) { try await session.redirect("Latest") }
            let calls = try Data(contentsOf: log).split(separator: 10).map(JSONValue.decode)
            #expect(calls.compactMap { $0["method"]?.stringValue } == ["session/cancel"])
            return
        }
        if outcome == "failed" || outcome == "startedNewTurn" {
            await #expect(throws: AgentError.self) { try await session.redirect("Correction") }
            #expect(await session.hasStopped)
        } else {
            var updates: [AgentSession.Update] = []
            for try await update in try await session.redirect("Correction") { updates.append(update) }
            #expect(updates == [.text("Updated")])
        }
        await session.stop()
        do {
            _ = try await old.next()
            Issue.record("The first card was not stopped")
        } catch AgentError.cancelled {}
        let calls = try Data(contentsOf: log).split(separator: 10).map(JSONValue.decode)
        let expected = outcome == "unsupported" ? "session/cancel" : "_session/steering"
        #expect(calls.first?["method"] == .string(expected))
        if outcome != "unsupported" {
            #expect(calls.first?["params"]?["_meta"]?["steering"]?["idleBehavior"] == "promptRequired")
        }
        let retry = outcome == "unsupported" || outcome == "promptRequired"
        #expect(calls.count == (retry ? 2 : 1))
        if retry { #expect(calls.last?["method"] == "session/prompt") }
        #expect(calls.last?["params"]?["prompt"] == [["type": "text", "text": "Correction"]])
    }
}

struct ResumedSpeechTests {
    @Test func `words after a breath join the request that was already sent`() {
        let start = ContinuousClock.now
        var speech = ResumedSpeech()
        speech.speechStarted(at: start, joinsPending: false)
        #expect(speech.request == nil)
        speech.requestSent("Say these back. Blue, green", endedAt: start + .seconds(3))
        speech.speechStarted(at: start + .milliseconds(3_600), joinsPending: false)
        #expect(speech.request == "Say these back. Blue, green")
        speech.speechStarted(at: start + .seconds(6), joinsPending: true)
        #expect(speech.request == "Say these back. Blue, green")
        speech.requestSent("yellow, orange", endedAt: start + .seconds(7))
        speech.speechStarted(at: start + .seconds(8), joinsPending: false)
        #expect(speech.request == "Say these back. Blue, green yellow, orange")
        speech.speechStarted(at: start + .seconds(10), joinsPending: false)
        #expect(speech.request == nil)
    }
}

struct VoiceIndicatorTests {
    private struct Moment {
        var speaking = false, transcribing = false, deciding = false, acting = false
    }

    private func phases(_ moments: [(Moment, Duration)]) -> [VoiceIndicator.Phase] {
        var indicator = VoiceIndicator()
        var now = ContinuousClock.now
        var shown: [VoiceIndicator.Phase] = []
        for (moment, length) in moments {
            let end = now + length
            while now < end {
                indicator.update(
                    speaking: moment.speaking, transcribing: moment.transcribing, deciding: moment.deciding, acting: moment.acting, at: now)
                if shown.last != indicator.phase { shown.append(indicator.phase) }
                now += .milliseconds(60)
            }
        }
        return shown
    }

    @Test func `pausing inside a request never changes what the island shows`() {
        let speaking = (Moment(speaking: true), Duration.seconds(1))
        let pause = [
            (Moment(transcribing: true), Duration.milliseconds(320)), (Moment(deciding: true), .milliseconds(280)),
            (Moment(), .milliseconds(280)),
        ]
        #expect(phases([speaking] + pause + [speaking] + pause + [speaking]) == [.listening])
        #expect(phases([speaking, (Moment(deciding: true), .seconds(5)), speaking]) == [.listening])
    }

    @Test func `slow transcription is named, results show at once and ignored speech clears`() {
        let speaking = (Moment(speaking: true), Duration.seconds(1))
        #expect(phases([(Moment(), .seconds(1)), speaking, (Moment(transcribing: true), .seconds(2)), (Moment(acting: true), .milliseconds(60))])
            == [.hidden, .listening, .transcribing, .hidden])
        #expect(phases([speaking, (Moment(transcribing: true), .milliseconds(300)), (Moment(), .seconds(1))]) == [.listening, .hidden])
    }
}

struct AssistantConversationTests {
    @Test func `explicit follow-ons wait for completion in order and stopping drops the rest`() async throws {
        let engine = try makeDecisionEngine()
        var conversation = AssistantConversation()
        let first = conversation.begin(UUID(), agent: "test")
        conversation.start(first.id)
        for text in ["After that, draft a reply", "Then open a new thread", "Actually use Wednesday", "Stop"] {
            let outcome = await engine.decide(
                text: text, apps: [], computerUseAllowed: true, recordingActive: false, meetingsEnabled: false, assistantBusy: true)
            if outcome.afterCurrent {
                let accepted = conversation.enqueue(text, voice: nil, after: first.id)
                #expect(accepted)
            }
        }
        await engine.stop()
        #expect(conversation.queuedCount == 2)
        #expect(conversation.nextQueued() == nil)
        #expect(conversation.allowsTools(first.toolID))
        conversation.finish(first.id, at: .now, completed: true)
        #expect(conversation.nextQueued()?.text == "After that, draft a reply")
        let second = conversation.begin(UUID(), agent: "test")
        conversation.start(second.id)
        #expect(!conversation.allowsTools(first.toolID))
        #expect(conversation.queuedCount == 1)
        conversation.finish(second.id, at: .now)
        #expect(conversation.nextQueued() == nil)
        let late = conversation.enqueue("Then use the cancelled result", voice: nil, after: second.id)
        #expect(!late)
        let completed = conversation.begin(UUID(), agent: "test")
        conversation.start(completed.id)
        let whileBusy = conversation.enqueue("Then draft a reply", voice: nil, after: completed.id)
        #expect(whileBusy)
        conversation.finish(completed.id, at: .now, completed: true)
        let afterCompletion = conversation.enqueue("Then open the project", voice: nil, after: completed.id)
        #expect(afterCompletion)
        #expect(conversation.nextQueued()?.text == "Then draft a reply")
        #expect(conversation.nextQueued()?.text == "Then open the project")
    }

    @Test func `a replacement session can resolve references without repeating a superseded instruction`() {
        var conversation = AssistantConversation()
        let original = conversation.begin(UUID(), agent: "test")
        conversation.start(original.id)
        conversation.submitted("Move invoice.pdf and receipt.pdf to Documents", for: original.id)
        let pending = conversation.begin(UUID(), agent: "test", replacing: conversation.current)
        let latest = conversation.begin(UUID(), agent: "test", replacing: pending)
        let correction = "Actually, put them in Downloads"
        let prompt = Prompts.task(correction, at: .now, requestID: latest.toolID, interrupted: latest.lastSubmitted)
        #expect(prompt.contains("invoice.pdf and receipt.pdf"))
        #expect(prompt.hasSuffix(correction))
        #expect(prompt.contains(latest.toolID))
        #expect(!prompt.contains(original.toolID))
        #expect(!prompt.contains(pending.toolID))
        let backup = conversation.begin(latest.id, agent: "other", replacing: latest)
        #expect(backup.lastSubmitted == nil)
        conversation.start(backup.id)
        let stale = conversation.authorizeTool(latest.toolID)
        #expect(!stale)
        #expect(conversation.current?.usedTools == false)
        let authorized = conversation.authorizeTool(backup.toolID)
        #expect(authorized)
        #expect(conversation.current?.usedTools == true)
    }

    @Test func `a correction keeps queued work and names what was running, and stopping reports what won't start`() {
        var conversation = AssistantConversation()
        let launch = conversation.begin(UUID(), agent: "test", text: "Plan the launch")
        conversation.start(launch.id)
        conversation.enqueue("Then book the train", voice: nil, after: launch.id)
        let dropped = conversation.finish(launch.id, at: .now, replaced: true)
        let aside = conversation.begin(UUID(), agent: "test", text: "What time is it in Tokyo?", replacing: launch)
        let third = conversation.begin(UUID(), agent: "test", text: "And in Lisbon?", replacing: aside)
        conversation.start(third.id)
        #expect(dropped.isEmpty)
        #expect(conversation.queuedCount == 1)
        #expect(third.unfinished == ["Plan the launch", "What time is it in Tokyo?"])
        let prompt = Prompts.task("And in Lisbon?", at: .now, during: third.unfinished)
        #expect(prompt.contains("“Plan the launch” and then “What time is it in Tokyo?”\nThen they said: And in Lisbon?"))
        #expect(!Prompts.task("And in Lisbon?", at: .now, during: third.unfinished, withdrawn: true).contains("Plan the launch"))
        #expect(Prompts.task("And in Lisbon?", at: .now, during: ["Tell a story"], cutOff: "Marta climbed the").contains("so it isn't finished: “…Marta climbed the”"))
        #expect(conversation.finish(third.id, at: .now) == ["Then book the train"])
    }

    @Test func `steering immediately retires old actions and only idle conversations refresh`() {
        var conversation = AssistantConversation()
        let now = ContinuousClock.now
        let original = conversation.begin(UUID(), agent: "test")
        #expect(!conversation.allowsTools(original.toolID))
        conversation.start(original.id)
        #expect(conversation.allowsTools(original.toolID))
        conversation.finish(original.id, at: now)
        #expect(!conversation.allowsTools(original.toolID))
        let later = now + .seconds(301)
        #expect(!conversation.needsRefresh(at: now, computerBytes: 4_000_000))
        #expect(conversation.needsRefresh(at: later, computerBytes: 4_000_000))
        let replacement = conversation.begin(UUID(), agent: "test")
        conversation.start(replacement.id)
        conversation.finish(original.id, at: later)
        #expect(!conversation.allowsTools(original.toolID))
        #expect(conversation.allowsTools(replacement.toolID))
        #expect(!conversation.needsRefresh(at: later, computerBytes: 4_000_000))
        conversation.finish(replacement.id, at: now)
        for _ in 2..<32 {
            let item = conversation.begin(UUID(), agent: "test")
            conversation.start(item.id)
            conversation.finish(item.id, at: now)
        }
        #expect(conversation.needsRefresh(at: later, computerBytes: 0))
        conversation.erased()
        #expect(conversation.knowsErased)
        conversation.resetBudget()
        #expect(!conversation.knowsErased)
        #expect(!conversation.needsRefresh(at: later, computerBytes: 0))
    }
}

struct SuggestionTests {
    @Test func `the note line is split from the words to say`() {
        let reply = Suggestion("I'm targeting around 120 thousand a year.\nWhat range do you have approved?\nNote: 120k is the target in your notes.")
        #expect(reply.say == "I'm targeting around 120 thousand a year.\nWhat range do you have approved?")
        #expect(reply.note == "120k is the target in your notes.")
        #expect(Suggestion("Sure, happy to.").note == nil)
    }

    @Test func `the overlay keeps the outcome and blocker together without losing the full answer`() {
        let outcome = "The Gmail draft is saved and unsent. LinkedIn still needs sign-in."
        let reply = outcome + "\n\n" + String(repeating: "Here is the requested draft. ", count: 24) + "Thanks!"
        let message = OverlayMessage(reply)
        #expect(message.summary == outcome)
        #expect(message.details == reply)
        #expect(OverlayMessage(outcome).details == nil)
        let draft = "Your draft is unsent.\n\nHi Alex,\n\(reply)"
        #expect(OverlayMessage(draft).summary == "Your draft is unsent.")
        let steps = (1...20).map { "- Step \($0)" }.joined(separator: "\n")
        #expect(OverlayMessage(steps).details == steps)
    }

    @Test func `a short list shows in full and a long one never collapses to its intro`() {
        let short = "Three things left before launch:\n\n- Record the promo\n- Publish the release\n- Post the teaser"
        #expect(OverlayMessage(short).summary == short)
        #expect(OverlayMessage(short).details == nil)

        let long = "**Your open tasks:**\n\n" + (1...20).map { "- Task \($0)" }.joined(separator: "\n")
        #expect(OverlayMessage(long).summary.hasSuffix("- Task 10"))
        #expect(OverlayMessage(long).details == long)

        let wordy = "Your open tasks:\n" + String(repeating: "- Reply to the design review\n", count: 5) + String(repeating: "word ", count: 100)
        #expect(OverlayMessage(wordy).summary.hasSuffix("word…"))
    }

    @Test func `only exact repetitions of a notice are discarded`() {
        let notice = "The provider isn’t available right now. Please retry later."
        let repeated = String(repeating: notice + " ", count: 40)
        let message = OverlayMessage(repeated, isNotice: true)
        #expect(message.summary == notice)
        #expect(message.details == nil)
        let different = repeated + "Reconnect the account."
        #expect(OverlayMessage(different, isNotice: true).details == different)
        #expect(OverlayMessage(repeated).details != nil)
        #expect(OverlayMessage.autoDismissDelay(for: "Done.") == .seconds(8))
        #expect(OverlayMessage.autoDismissDelay(for: "Done.", needsAttention: true) == .seconds(12))
        #expect(OverlayMessage.autoDismissDelay(for: String(repeating: "word ", count: 60)) == .seconds(16))
    }
}

struct ReadingTimeTests {
    private let start = ContinuousClock.now

    @Test func `a reply waits while the user is away and gives them the full time when they return`() {
        var reading = ReadingTime(needed: .seconds(8), away: false, now: start)
        reading.update(away: true, now: start + .seconds(6))
        #expect(!reading.hasPassed(now: start + .seconds(600)))
        #expect(reading.survivesClick(now: start + .seconds(600)))
        reading.update(away: false, now: start + .seconds(600))
        #expect(!reading.hasPassed(now: start + .seconds(607)))
        #expect(reading.survivesClick(now: start + .seconds(607)))
        #expect(reading.hasPassed(now: start + .seconds(608)))
        #expect(!reading.survivesClick(now: start + .seconds(608)))
    }

    @Test func `a reply to someone at the computer hides on time, and a click dismisses it sooner`() {
        var reading = ReadingTime(needed: .seconds(8), away: false, now: start)
        reading.update(away: false, now: start + .seconds(7))
        #expect(!reading.survivesClick(now: start + .seconds(1)))
        #expect(!reading.hasPassed(now: start + .seconds(7)))
        #expect(reading.hasPassed(now: start + .seconds(8)))
    }

    @Test func `news Hexpert brings up by itself survives an early click`() {
        let reading = ReadingTime(needed: .seconds(8), away: false, unpromptedAt: start, now: start + .seconds(2))
        #expect(reading.survivesClick(now: start + .seconds(7)))
        #expect(!reading.survivesClick(now: start + .seconds(8)))
    }
}

struct SessionOptionTests {
    @Test func `select options are read, including grouped choices`() throws {
        let result = try JSONValue.decode(Data(#"""
            {"sessionId":"s","configOptions":[
              {"id":"model","name":"Model","category":"model","type":"select","currentValue":"default",
               "options":[{"value":"default","name":"Default"},{"value":"haiku","name":"Haiku 5.5"}]},
              {"id":"effort","name":"Effort","category":"thought_level","type":"select","currentValue":"low",
               "options":[{"group":"g","name":"Levels","options":[{"value":"low","name":"Low"},{"value":"high","name":"High"}]}]},
              {"id":"flag","name":"Flag","type":"boolean","currentValue":true}
            ]}
            """#.utf8))
        let options = SessionOption.list(from: result)
        #expect(options.map(\.id) == ["model", "effort"])
        #expect(options[0].choices.map(\.value) == ["default", "haiku"])
        #expect(options[1].choices.map(\.name) == ["Low", "High"])
    }

    @Test func `Claude omits its default model placeholder and resolves to an enabled concrete model`() {
        let modelOption = SessionOption(
            id: "model",
            name: "Model",
            category: "model",
            currentValue: "default",
            choices: [
                .init(value: "default", name: "Default (recommended)"),
                .init(value: "opus", name: "Opus 5.5"),
                .init(value: "sonnet", name: "Sonnet 5.5"),
                .init(value: "haiku", name: "Haiku 5.5"),
            ]
        )
        var claude = AgentSpec.claude
        claude.disabledModels = ["opus"]
        #expect(claude.selectableModelChoices(in: modelOption).map(\.value) == ["opus", "sonnet", "haiku"])
        #expect(claude.visibleModelChoices(in: modelOption, preserving: "default").map(\.value) == ["sonnet", "haiku"])
        #expect(claude.defaultModelValue(in: modelOption) == "sonnet")

        claude.options["model"] = "default"
        #expect(claude.defaultModelValue(in: modelOption) == "sonnet")

        claude.options["model"] = "haiku"
        #expect(claude.defaultModelValue(in: modelOption) == "haiku")

        let codex = AgentSpec.codex
        #expect(codex.selectableModelChoices(in: modelOption).map(\.value) == ["default", "opus", "sonnet", "haiku"])
    }

    @Test func `resolvedDesktopEffort ranks effort levels independent of provider choice order and validates fallback`() {
        let descending = SessionOption(
            id: "effort", name: "Effort", category: "thought_level", currentValue: "low",
            choices: [
                .init(value: "high", name: "High"),
                .init(value: "medium", name: "Medium"),
                .init(value: "low", name: "Low"),
                .init(value: "minimal", name: "Minimal"),
            ]
        )
        // Complex desktop tasks keep explicit higher effort even on descending choice arrays.
        #expect(descending.resolvedDesktopEffort(custom: "high", savedFallback: "low", preserveEffort: true) == "high")
        // Complex desktop tasks preserve higher saved fallback over medium/low desktop overrides.
        #expect(descending.resolvedDesktopEffort(custom: "medium", savedFallback: "high", preserveEffort: true) == "high")
        // Complex desktop tasks never downgrade custom "low" to a lower saved "minimal".
        #expect(descending.resolvedDesktopEffort(custom: "low", savedFallback: "minimal", preserveEffort: true) == "low")
        // Unsupported saved fallback ("max") clamps to the highest supported choice ("high") instead of staying stuck on "low".
        #expect(descending.resolvedDesktopEffort(custom: "low", savedFallback: "max", preserveEffort: true) == "high")
        // Unsupported saved fallback below the supported range ("minimal") clamps to the lowest supported choice ("low").
        let noMinimal = SessionOption(
            id: "effort", name: "Effort", category: "thought_level", currentValue: "high",
            choices: [.init(value: "low", name: "Low"), .init(value: "medium", name: "Medium"), .init(value: "high", name: "High")])
        #expect(noMinimal.resolvedDesktopEffort(custom: nil, savedFallback: "minimal", preserveEffort: true) == "low")
        // Routine desktop tasks apply the configured low override.
        #expect(descending.resolvedDesktopEffort(custom: "low", savedFallback: "high", preserveEffort: false) == "low")
    }

    @Test func `switching to a model without speed skips saved fast option and records per-model options`() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "model-opts-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let provider = #"""
            import json, sys
            state = {"model": "default", "effort": "default", "fast": "off"}
            def opts():
                items = [
                    {"id": "model", "name": "Model", "category": "model", "type": "select", "currentValue": state["model"],
                     "options": [{"value": "default", "name": "Default"}, {"value": "opus", "name": "Opus"}, {"value": "sonnet", "name": "Sonnet"}]},
                    {"id": "effort", "name": "Effort", "category": "thought_level", "type": "select", "currentValue": state["effort"],
                     "options": [{"value": "default", "name": "Default"}, {"value": "low", "name": "Low"}]},
                ]
                if state["model"] != "sonnet":
                    items.append({"id": "fast", "name": "Fast", "category": "speed", "type": "select", "currentValue": state["fast"],
                                  "options": [{"value": "off", "name": "Normal"}, {"value": "on", "name": "Fast"}]})
                return items
            for line in sys.stdin:
                msg = json.loads(line)
                mid, method = msg.get("id"), msg.get("method")
                if method == "initialize":
                    out = {"id": mid, "result": {}}
                elif method == "session/new":
                    out = {"id": mid, "result": {"sessionId": "s", "configOptions": opts()}}
                elif method == "session/set_config_option":
                    cid = msg["params"]["configId"]
                    val = msg["params"]["value"]
                    if cid == "fast" and state["model"] == "sonnet":
                        out = {"id": mid, "error": {"code": -32602, "message": "Invalid params: Unknown config option: fast"}}
                    else:
                        state[cid] = val
                        out = {"id": mid, "result": {"configOptions": opts()}}
                else:
                    continue
                print(json.dumps(out), flush=True)
            """#
        let spec = AgentSpec(
            id: "claude", name: "Claude", command: "/usr/bin/python3", args: ["-u", "-c", provider], enabled: true,
            options: ["model": "default", "effort": "low", "fast": "on"], disabledModels: ["opus", "default"]
        )
        let session = try AgentSession(spec: spec, environment: [:], logURL: folder.appending(path: "log"))
        let options = try await session.start(cwd: folder, mcpServers: [], probeModels: true)
        let byModel = await session.modelOptions
        await session.stop()
        #expect(options.first(where: { $0.category == "model" })?.currentValue == "sonnet")
        #expect(options.first(where: { $0.category == "thought_level" })?.currentValue == "low")
        #expect(options.first(where: { $0.category == "speed" }) == nil)
        #expect(byModel["opus"]?.first(where: { $0.category == "speed" }) != nil)
        #expect(byModel["sonnet"]?.first(where: { $0.category == "speed" }) == nil)
    }
}

struct OverlayConfigTests {
    @Test func `a config file from an older version keeps its settings and fills in new ones`() throws {
        let old = #"{"name":"Donald","about":"","hexPath":"/hex","agents":[{"id":"agy","name":"Antigravity","command":"agy","args":["acp"],"enabled":true,"options":{}}]}"#
        let config = try JSONDecoder().decode(OverlayConfig.self, from: Data(old.utf8))
        #expect(config.agents.map(\.id) == ["agy"])
        #expect(config.position == .topCenter)
        #expect(config.autoSuggest)
        #expect(config.rememberWork)
        #expect(config.assistant == nil)
        #expect(config.preferredAssistant == nil)
        #expect(config.assistantAgent?.id == "agy")
        #expect(config.speechModel == "parakeet_v3" && config.speechLanguage == "auto" && config.talkKey == .standard && config.talkMode == .hold && config.dictationStyle == .polished)
    }

    @Test func `a talk key someone typed into the file that can't work falls back to the standard one`() throws {
        let edited = #"{"name":"Donald","talkKey":{"key":"Unknown","modifiers":["shift"]},"talkMode":"toggle","dictationStyle":"song"}"#
        let config = try JSONDecoder().decode(OverlayConfig.self, from: Data(edited.utf8))
        #expect(config.talkKey == .standard)
        #expect(config.talkMode == .toggle)
        #expect(config.dictationStyle == .polished)
    }

    @Test func `providers answer in the order they're listed`() {
        var config = OverlayConfig.defaults(name: "Donald")
        config.preferredAssistant = "codex"
        config.connect(AgentSpec(id: "grok", name: "Grok Build", command: "grok", enabled: false))
        #expect(config.orderedEnabledAgents.map(\.id) == ["codex", "claude", "grok"])
        config.setAnswerOrder(["grok", "codex", "claude"])
        #expect(config.orderedEnabledAgents.map(\.id) == ["grok", "codex", "claude"] && config.assistantAgent?.id == "grok")
        #expect(config.assistantAgent(skipping: ["grok"])?.id == "codex")
        config.setAnswerOrder(["codex"])
        #expect(config.orderedEnabledAgents.map(\.id) == ["grok", "codex", "claude"], "an order that misses one is ignored")

        config.assistant = "claude"
        #expect(config.orderedEnabledAgents.map(\.id) == ["claude", "grok", "codex"])
        config.setAnswerOrder(["codex", "claude", "grok"])
        #expect(config.assistant == "codex", "a pinned provider stays the only one, whichever is put first")
        config.disconnect("codex")
        #expect(config.assistant == nil && config.orderedEnabledAgents.map(\.id) == ["claude", "grok"])
    }

    @Test(arguments: [
        ("Authentication required: please log in", true), ("Your session has expired", true), ("HTTP 401", true),
        ("The agent stopped. npm error code ENOENT", false), ("The provider didn’t respond to initialize.", false),
    ])
    func `tells a missing sign-in from other failures`(message: String, expected: Bool) {
        #expect(ProviderSignIn.isNeeded(for: message) == expected)
    }

    @Test func `spoken requests go to the chosen provider while it's on, else the preferred or first enabled one`() {
        var config = OverlayConfig.defaults(name: "Donald")
        #expect(config.assistantAgent?.id == "claude")
        #expect(config.assistantAgent(skipping: ["claude"])?.id == "codex")
        #expect(config.assistantAgent(skipping: ["claude", "codex"]) == nil)

        config.preferredAssistant = "codex"
        #expect(config.preferredAssistantAgent?.id == "codex")
        #expect(config.orderedEnabledAgents.map(\.id) == ["codex", "claude"])
        #expect(config.assistantAgent?.id == "codex")
        #expect(config.assistantAgent(skipping: ["codex"])?.id == "claude")
        #expect(config.assistantAgent(skipping: ["codex", "claude"]) == nil)

        config.assistant = "claude"
        #expect(config.assistantAgent(skipping: ["claude"])?.id == "claude")
        #expect(config.assistantAgent?.id == "claude")

        config.assistant = "codex"
        #expect(config.assistantAgent(skipping: ["codex"])?.id == "codex")
        #expect(config.assistantAgent?.id == "codex")
        config.agents[1].enabled = false
        #expect(config.preferredAssistantAgent?.id == "claude")
        #expect(config.assistantAgent?.id == "claude")
        config.agents[0].enabled = false
        #expect(config.assistantAgent == nil)
    }
}

struct InstructionTests {
    @Test func `the chosen preset and the user's own instructions reach the providers in that order`() throws {
        var config = OverlayConfig.defaults(name: "Donald")
        config.preset = InstructionPreset.engineeringInterview.id
        config.instructions = "Never mention my current employer's customers."
        let primer = Prompts.primer(
            name: config.name, about: "", knowledge: [], facts: "", instructions: config.allInstructions, searchMeetings: false)
        let preset = try #require(primer.range(of: "## Answer shape"))
        let own = try #require(primer.range(of: "Never mention my current employer's customers."))
        #expect(preset.lowerBound < own.lowerBound)
        #expect(OverlayConfig.defaults(name: "Donald").allInstructions.isEmpty)
    }

    @Test func `the shared instructions keep only what this Mac can do`() {
        func primer(_ tools: [String]) -> String {
            Prompts.assistantPrimer(
                name: "Ana", about: "Writes {name} literally", knowledge: [], facts: "", tools: tools, terminal: "Ghostty", autonomous: true)
        }
        let full = primer(ActionsMCP.Tool.allCases.map(\.rawValue) + ComputerMCP.Tool.allCases.map(\.rawValue))
        #expect(full.contains("Ana's assistant on their Mac.") && full.contains("# About Ana\n\nWrites {name} literally"))
        #expect(full.contains("Hexpert tools in Ghostty") && full.contains("prepare: true") && full.contains("`watch_window`"))
        #expect(!full.contains("# Quick facts") && !full.contains(#/(?m)^\[[a-z_! ]+\] /#) && !full.contains("computer_drag for"))
        let bare = primer([])
        #expect(bare.contains("Actions on this Mac are off.") && !bare.contains("`watch_window`") && !bare.contains("computer_batch"))
    }

    @Test func `instructions switched mid-meeting go out with the next request`() {
        let preset = InstructionPreset.engineeringInterview.instructions
        let switched = Prompts.ask(name: "Donald", newLines: [], request: .suggest, instructions: preset)
        let cleared = Prompts.ask(name: "Donald", newLines: [], request: .suggest, instructions: "")
        let unchanged = Prompts.ask(name: "Donald", newLines: [], request: .suggest)
        #expect(switched.contains(preset))
        #expect(cleared.contains("no longer apply"))
        #expect(!unchanged.contains("Instructions for this call"))
    }
}

struct MarkdownTests {
    @Test func `a reply splits into paragraphs, headings, lists and code`() {
        let reply = """
            I'd start by **measuring** before changing anything.
            Then I'd fix the biggest cost.

            ## Beats
            - Profile a *release* build
            * Check the JS thread
            1. Cut re-renders
            ```
            let x = 1
            ```
            """
        #expect(MarkdownBlock.parse(reply) == [
            .paragraph("I'd start by **measuring** before changing anything. Then I'd fix the biggest cost."),
            .heading("Beats"),
            .bullet("Profile a *release* build"),
            .bullet("Check the JS thread"),
            .numbered("1", "Cut re-renders"),
            .code("let x = 1"),
        ])
    }
}
