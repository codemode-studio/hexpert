import AppKit
import HexpertCore

ConfigFile.moveHexOverlayData()

let mode = CommandLine.arguments.dropFirst().first
let version = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "dev"
if mode == "meetings" {
    Task {
        do {
            let meetings = MeetingMCP(store: ConfigFile.store, version: version, access: .all)
            let result = try await meetings.runCLI(Array(CommandLine.arguments.dropFirst(2)))
            FileHandle.standardOutput.write(try result.encoded() + Data([0x0A]))
            exit(0)
        } catch {
            FileHandle.standardError.write(Data((error.localizedDescription + "\n").utf8))
            exit(1)
        }
    }
    dispatchMain()
}

let server: (any MCPStdioServer)? = switch mode {
case "mcp": SettingsMCP(store: ConfigFile.store, version: version)
case "actions": ActionsMCP(version: version, approver: ProcessInfo.processInfo.environment[ApprovalListener.environmentKey].map(SocketApprover.init(path:)))
case "computer": ComputerMCP(version: version)
case "meeting-actions": MeetingMCP(store: ConfigFile.store, version: version, access: .controls)
case "transcripts": MeetingMCP(store: ConfigFile.store, version: version, access: .transcripts)
default: nil
}
if let server {
    Task {
        if let mode, ["actions", "meeting-actions", "computer"].contains(mode),
            let path = ProcessInfo.processInfo.environment[ApprovalListener.environmentKey]
        {
            await AssistantMCP(server, path: path).run()
        } else {
            await server.run()
        }
        exit(0)
    }
    dispatchMain()
}

// A menu bar app: no Dock icon and no SwiftUI app lifecycle. SwiftUI only draws the panel's content.
let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(.accessory)
app.run()
