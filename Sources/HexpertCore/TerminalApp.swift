import Foundation

/// Terminal emulators expose a whole session as one text area, run what is typed into them, and show password prompts as plain text.
package enum TerminalApp {
    /// Whether an app is a terminal, from its Info.plist or, when that says nothing, the shells it starts itself.
    /// Code editors and Electron apps start shells too, but only as one of their panels.
    package static func isTerminal(pid: pid_t, info: [String: Any], isElectron: Bool) -> Bool {
        let roles = (info["CFBundleDocumentTypes"] as? [[String: Any]] ?? []).compactMap { $0["CFBundleTypeRole"] as? String }
        let keywords = (info["MDItemKeywords"] as? String ?? "").split(separator: ",")
        if roles.contains("Shell") || keywords.contains(where: { $0.trimmingCharacters(in: .whitespaces).lowercased() == "terminal" }) {
            return true
        }
        return !isElectron && !roles.contains("Editor") && processes(of: pid, bundleID: nil).contains { $0.kp_eproc.e_ppid == pid }
    }

    /// Whether any session of the terminal app `pid` reads a line without echoing it, as `sudo` and `ssh` do for a password.
    /// Shells and full-screen programs also turn echo off, but they leave line mode too.
    package static func awaitsSecret(pid: pid_t, bundleID: String?) -> Bool {
        Set(processes(of: pid, bundleID: bundleID).map(\.kp_eproc.e_tdev)).contains { device in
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

    /// The processes with a terminal device under the app `pid`, or under a helper of `bundleID` that keeps its sessions alive.
    private static func processes(of pid: pid_t, bundleID: String?) -> [kinfo_proc] {
        var query = [CTL_KERN, KERN_PROC, KERN_PROC_ALL]
        var size = 0
        guard sysctl(&query, 3, nil, &size, nil, 0) == 0 else { return [] }
        let stride = MemoryLayout<kinfo_proc>.stride
        var all = [kinfo_proc](repeating: kinfo_proc(), count: size / stride + 64)
        size = all.count * stride
        guard sysctl(&query, 3, &all, &size, nil, 0) == 0 else { return [] }
        let running = all.prefix(size / stride)
        let parents = Dictionary(running.map { ($0.kp_proc.p_pid, $0.kp_eproc.e_ppid) }, uniquingKeysWith: { first, _ in first })
        var owned: [pid_t: Bool] = [:]
        return running.filter { process in
            guard process.kp_eproc.e_tdev != -1, process.kp_proc.p_pid != pid else { return false }
            var top = process.kp_proc.p_pid
            while top != pid, let parent = parents[top], parent > 1, parent != top { top = parent }
            if top == pid { return true }
            guard let bundleID else { return false }
            if let known = owned[top] { return known }
            let isHelper = helperID(of: top)?.hasPrefix(bundleID + ".") ?? false
            owned[top] = isHelper
            return isHelper
        }
    }

    private static func helperID(of pid: pid_t) -> String? {
        var buffer = [UInt8](repeating: 0, count: Int(MAXPATHLEN))
        let length = proc_pidpath(pid, &buffer, UInt32(buffer.count))
        guard length > 0 else { return nil }
        let path = String(decoding: buffer.prefix(Int(length)), as: UTF8.self)
        guard let end = path.range(of: ".app/Contents/MacOS/", options: .backwards) else { return nil }
        return Bundle(path: path[..<end.lowerBound] + ".app")?.bundleIdentifier
    }
}

extension ComputerWindow {
    var isSystemSettings: Bool { bundleID.caseInsensitiveCompare("com.apple.systempreferences") == .orderedSame }
}
