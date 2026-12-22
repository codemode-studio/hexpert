import Foundation

/// Terminal emulators expose a whole session as one text area, run what is typed into them, and show password prompts as plain text.
package enum TerminalApp {
    private static let ids: Set<String> = [
        "co.zeit.hyper", "com.apple.terminal", "com.github.wez.wezterm", "com.googlecode.iterm2", "com.mitchellh.ghostty",
        "dev.warp.warp-stable", "io.alacritty", "net.kovidgoyal.kitty", "org.alacritty",
    ]

    package static func contains(_ bundleID: String) -> Bool { ids.contains(bundleID.lowercased()) }

    /// Whether any session of the terminal app `pid` reads a line without echoing it, as `sudo` and `ssh` do for a password.
    /// Shells and full-screen programs also turn echo off, but they leave line mode too.
    package static func awaitsSecret(pid: pid_t) -> Bool {
        sessions(of: pid).contains { device in
            var name = [CChar](repeating: 0, count: 64)
            let file = name.withUnsafeMutableBufferPointer { buffer in
                devname_r(device, S_IFCHR, buffer.baseAddress, Int32(buffer.count)).map { String(cString: $0) }
            }
            guard let file else { return false }
            let terminal = open("/dev/\(file)", O_RDONLY | O_NOCTTY | O_NONBLOCK)
            guard terminal >= 0 else { return false }
            defer { close(terminal) }
            var state = termios()
            guard tcgetattr(terminal, &state) == 0 else { return false }
            return state.c_lflag & tcflag_t(ECHO) == 0 && state.c_lflag & tcflag_t(ICANON) != 0
        }
    }

    /// Whether a session's last line asks for a secret. A remote `sudo` hides its prompt from the local terminal's state.
    package static func asksForSecret(_ screen: String) -> Bool {
        guard let line = screen.split(whereSeparator: \.isNewline).last(where: { !$0.allSatisfy(\.isWhitespace) }) else { return false }
        return line.lowercased().contains(
            /(password|passphrase|passcode|\bpin\b|verification code|one-time code|senha|contraseña)[^:]*:\s*[*•]*\s*$/)
    }

    private static func sessions(of pid: pid_t) -> Set<dev_t> {
        var query = [CTL_KERN, KERN_PROC, KERN_PROC_ALL]
        var size = 0
        guard sysctl(&query, 3, nil, &size, nil, 0) == 0 else { return [] }
        let stride = MemoryLayout<kinfo_proc>.stride
        var processes = [kinfo_proc](repeating: kinfo_proc(), count: size / stride + 64)
        size = processes.count * stride
        guard sysctl(&query, 3, &processes, &size, nil, 0) == 0 else { return [] }
        let children = Dictionary(grouping: processes.prefix(size / stride), by: \.kp_eproc.e_ppid)
        var devices: Set<dev_t> = []
        var visited: Set<pid_t> = [pid]
        var pending = [pid]
        while let parent = pending.popLast() {
            for child in children[parent] ?? [] where visited.insert(child.kp_proc.p_pid).inserted {
                pending.append(child.kp_proc.p_pid)
                if child.kp_eproc.e_tdev != -1 { devices.insert(child.kp_eproc.e_tdev) }
            }
        }
        return devices
    }
}

extension ComputerWindow {
    var isTerminal: Bool { TerminalApp.contains(bundleID) }
    var isSystemSettings: Bool { bundleID.caseInsensitiveCompare("com.apple.systempreferences") == .orderedSame }
}
