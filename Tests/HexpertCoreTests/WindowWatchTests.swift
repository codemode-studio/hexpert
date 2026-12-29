import Foundation
import Testing

@testable import HexpertCore

struct WindowWatchTests {
    let window = ComputerWindow(id: 91, pid: 700, bundleID: "com.example.agents", app: "Agents", title: "Shop / Release flow", isElectron: true)

    /// Rows as cua-driver prints them for a coding-agent window with a thread list.
    func agents(release: String = ", Working", other: String = ", Working", chat: String = "        - [65] AXStaticText = \"Working 1h 50m\"\n") -> WindowContent {
        WindowContent(tree: """
            - [0] AXWindow "Shop / Release flow (GitHub, AWS)" [actions=[raise]]
              - AXGroup "Shop / Release flow (GitHub, AWS)"
                - [1] AXWebArea "Shop / Release flow (GitHub, AWS)"
                  - AXGroup (Threads)
                    - [18] AXButton "Working 2" [actions=[press]]
                    - [21] AXButton (Release flow (GitHub, AWS)\(release), Shop) [actions=[press]]
                      - [22] AXStaticText = "Release flow (GitHub, AWS)"
                      - [24] AXButton (Settle thread) [actions=[press]]
                    - [27] AXButton (Feature parity\(other), Shop) [actions=[press]]
                      - [28] AXStaticText = "Feature parity"
                  - AXGroup (Conversation)
            \(chat)        - [70] AXStaticText = "Checks pass. Still working on the description, then Working again."
            """)
    }

    func plan(_ arguments: [String: JSONValue]) throws -> WindowWatch.Plan {
        guard case .start(.window(let plan), _, _, _) = try MonitorRequest.Action.watch(
            .object(["window_id": 91, "title": "Release flow finishes"].merging(arguments) { _, new in new }))
        else { throw ToolError("Not a window watch") }
        return plan
    }

    @Test func `a thread is done when its own row stops saying it works, whichever thread is open`() throws {
        let watch = try WindowWatch(plan(["item": "Release flow (GitHub, AWS)", "while_shown": "Working"]), in: window, showing: agents())
        #expect(watch.check(agents(), in: window) == .waiting)
        #expect(watch.check(agents(other: ""), in: window) == .waiting)
        #expect(watch.check(agents(release: "", chat: ""), in: window) == .happened)
        #expect(watch.check(agents(release: ""), in: window.retitled("Shop / Feature parity")) == .happened)
    }

    @Test func `a watch that can't tell which one is working says what to pass`() throws {
        let error = #expect(throws: ToolError.self) { try WindowWatch(plan(["while_shown": "Working"]), in: window, showing: agents()) }
        #expect(error?.localizedDescription.contains("Feature parity, Working") == true)
        #expect(throws: ToolError.self) {
            try WindowWatch(plan(["item": "Feature parity", "while_shown": "Working"]), in: window, showing: agents(other: ""))
        }
        #expect(throws: ToolError.self) { try WindowWatch(plan(["item": "Checkout", "while_shown": "Working"]), in: window, showing: agents()) }
        #expect(throws: ToolError.self) { try WindowWatch(plan(["until_shown": "Checks pass"]), in: window, showing: agents()) }
    }

    @Test func `text that went away with its tab, row or page isn't news`() throws {
        let one = WindowContent(tree: "- [0] AXWindow \"Build\"\n  - [1] AXWebArea \"Build\"\n    - [2] AXStaticText = \"In progress 4m 12s\"")
        let empty = WindowContent(tree: "- [0] AXWindow \"Build\"\n  - [1] AXWebArea \"Build\"\n    - [2] AXStaticText = \"Success\"")
        let watch = try WindowWatch(plan(["while_shown": "In progress 3m 58s"]), in: window, showing: one)
        #expect(watch.check(one, in: window) == .waiting)
        #expect(watch.check(empty, in: window) == .happened)
        #expect(watch.check(empty, in: window.retitled("Inbox")) == .outOfView)
        #expect(watch.check(WindowContent(tree: empty.tree, isComplete: false), in: window) == .outOfView)
        #expect(watch.check(WindowContent(tree: "- [0] AXWindow \"Build\""), in: window) == .outOfView)

        let thread = try WindowWatch(plan(["item": "Release flow", "while_shown": "Working"]), in: window, showing: agents())
        #expect(thread.check(empty, in: window) == .outOfView)
    }

    @Test func `a terminal and a table row keep their state apart from their name`() throws {
        let terminal = ComputerWindow(id: 91, pid: 700, bundleID: "com.example.terminal", app: "Terminal", title: "✳ build", isTerminal: true)
        let busy = WindowContent(tree: "- [0] AXWindow \"✳ build\"\n  - AXTextArea = \"$ claude\n✻ Cooking… (12s · esc to interrupt)\n> \"")
        let idle = WindowContent(tree: "- [0] AXWindow \"build\"\n  - AXTextArea = \"$ claude\nAll tests pass.\n> \"")
        let agent = try WindowWatch(plan(["while_shown": "esc to interrupt"]), in: terminal, showing: busy)
        #expect(agent.check(busy, in: terminal) == .waiting)
        #expect(agent.check(idle, in: terminal.retitled("build")) == .happened)

        func checks(_ build: String) -> WindowContent {
            WindowContent(tree: """
                - [0] AXWebArea "Checks"
                  - AXTable
                    - [1] AXRow
                      - [2] AXCell
                        - [3] AXStaticText = "build"
                      - [4] AXCell
                        - [5] AXStaticText = "\(build)"
                    - [6] AXRow
                      - [7] AXCell
                        - [8] AXStaticText = "lint"
                      - [9] AXCell
                        - [10] AXStaticText = "Passed"
                """)
        }
        let build = try WindowWatch(plan(["item": "build", "until_shown": "Passed"]), in: window, showing: checks("Running"))
        #expect(build.check(checks("Running"), in: window) == .waiting)
        #expect(build.check(checks("Passed"), in: window) == .happened)
    }

    @Test func `a watch for prompts stays with its thread and ends with the work`() throws {
        func thread(_ rows: String...) -> WindowContent {
            WindowContent(tree: "- [0] AXWindow \"QA plan\"\n  - [1] AXWebArea \"QA plan\"\n" + rows.map { "    - [2] AXButton \"\($0)\"" }.joined(separator: "\n"))
        }
        let asking = thread("Claude is responding", "Allow once")
        let prompts = try plan(["while_shown": "Claude is responding", "until_shown": "Allow once", "task": "Allow Jira edits once"])
        let watch = try WindowWatch(prompts, in: window, showing: asking)
        #expect(watch.check(asking, in: window) == .happened)
        #expect(watch.check(thread("Claude is responding"), in: window) == .waiting)
        #expect(watch.check(thread("Allow once"), in: window) == .happened)
        #expect(watch.check(thread("Send"), in: window) == .ended)
        #expect(watch.check(asking, in: window.retitled("Another thread")) == .outOfView)
        #expect(watch.check(thread("Send"), in: window.retitled("Another thread")) == .outOfView)
        #expect(throws: ToolError.self) { try WindowWatch(prompts, in: window, showing: thread("Allow once")) }
        #expect(throws: ToolError.self) { try plan(["while_shown": "Claude is responding", "until_shown": "Allow once"]) }
    }
}
