import Foundation

/// The terminals the user let Hexpert run commands in. High-risk commands need a yes of their own every time.
@MainActor package final class TerminalAccess {
    private var allowed: Set<String> = []

    package init() {}

    func allows(_ command: String, in window: ComputerWindow) -> Bool {
        allowed.contains(window.bundleID) && TerminalRisk.line(in: command) == nil
    }

    func allow(_ command: String, in window: ComputerWindow) {
        if TerminalRisk.line(in: command) == nil { allowed.insert(window.bundleID) }
    }

    /// `action` says what Hexpert is about to do, such as “Type “ls” in Terminal”.
    func question(_ action: String, running command: String, in window: ComputerWindow) -> String {
        guard let risky = TerminalRisk.line(in: command) else {
            return "\(action)? Hexpert can then use \(window.app) until you quit Hexpert. It still asks before high-risk commands."
        }
        return action.contains(risky) ? "\(action)? This is a high-risk command." : "\(action)? This runs a high-risk command: “\(risky.prefix(300))”"
    }
}

/// Spots commands that delete, take over, publish or expose something. It catches the usual ways to write them, not a disguised one.
enum TerminalRisk {
    /// Where a command can begin: a line, a prompt, a quote, after another command, or behind one that runs it.
    private static let start =
        #"(?m)(?:^|[;&|(){`"'$%#>:]|[^\x00-\x7F]\s|(?:\b(?:sudo|doas|time|nohup|env|exec|command|xargs|then|do|else)|-exec)(?:\s+-\S+)*\s)\s*(?:\\|[^\s"'`]*/)?"#
    private static let end = #"(?=$|[\s;&|)"'`])"#
    private static let rest = #"[^\n;&|]*"#

    private static let commands = [
        "rm", "unlink", "shred", "srm", "dd", #"mkfs\S*"#, "fdisk", #"diskutil\s+(?!list|info)\S+"#, "sudo", "doas", "su", "eval",
        #"kill\s+-(?:9|KILL)"#, "killall", "pkill", "shutdown", "reboot", "halt", #"launchctl\s+(?!list|print)\S+"#, "csrutil", "spctl", "tccutil",
        "dscl", "nvram", "security", #"defaults\s+delete"#, "crontab", "osascript", "chown", #"chmod\s+(?:-\S*R\S*|\S*777)"#, "systemsetup", "dropdb",
    ].map { start + "(?:\($0))" + end }

    private static let patterns = commands + [
        #"\bgit\b"# + rest + #"\s(?:push\b"# + rest + #"\s(?:--force\S*|-\w*[fd]\w*|--delete|--mirror|[+:]\S+)|reset\b"# + rest
            + #"--hard|clean\b"# + rest + #"\s-\S*f|branch\b"# + rest + #"\s-D|stash\s+(?:drop|clear)|checkout\s+(?:\.|--\s)|restore\s|filter-\w+)"#,
        #"\bfind\b.*\s-delete\b"#,
        #"\b(?:curl|wget|base64)\b.*\|\s*(?:\S*/)?(?:(?:ba|z|da|fi)?sh|python\d?|node|ruby|perl)\b"#,
        #"\b(?:ba|z)?sh\b.*(?:<\(|\$\(|`)\s*(?:curl|wget)\b"#,
        #">\s*/(?:dev/(?!null\b|stdout\b|stderr\b|tty\b|fd/)|etc/|System/|Library/)"#,
        #"\.ssh/|\bid_(?:rsa|ed25519|ecdsa)\b|\.aws/credentials|\.netrc\b|\.gnupg/"#,
        #"\b(?:npm|pnpm|yarn|bun|cargo|gem|twine|vsce)\s+(?:\S+\s+)?(?:publish|unpublish|upload|yank)\b"#,
        #"\b(?:terraform|tofu|pulumi|cdk)\b"# + rest + #"\s(?:apply|destroy|up|deploy)\b"#,
        #"\b(?:kubectl|helm|docker|podman)\b"# + rest + #"\s(?:delete|uninstall|prune|rm|rmi|kill)\b"#,
        #"\bgh\b"# + rest + #"\s(?:delete|merge|secret)\b|\bgh\s+release\s+(?:create|edit|upload)\b"#,
        #"\baws\b"# + rest + #"\s(?:delete|terminate|rm|rb)\b"#,
        #"\b(?:wrangler|vercel|netlify|fly|flyctl|firebase|eas|npm|pnpm|yarn|bun)\b"# + rest + #"\s(?:deploy|--prod|submit)\b"#,
        #"(?i)\b(?:drop\s+(?:table|database|schema)|truncate\s+table|delete\s+from)\b"#,
        #"--(?:dangerously|yolo|no-preserve-root)"#,
    ]

    /// The first line that holds a high-risk command.
    static func line(in text: String) -> String? {
        guard let match = patterns.lazy.compactMap({ text.range(of: $0, options: .regularExpression) }).first else { return nil }
        let last = text.index(before: match.upperBound)
        return text[text.lineRange(for: last..<match.upperBound)].trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// What Return or a short answer would set off: the command after the prompt, or all of a program's question.
    static func pending(on screen: String) -> String {
        let lines = screen.split(whereSeparator: \.isNewline).filter { !$0.allSatisfy(\.isWhitespace) }
        let asks = #"(?i)\(y/n\)|\[y/n\]|yes/no|do you want|proceed\?|would you like|allow (?:once|this|command)|don.t ask again|\b1[.)]\s*yes"#
        if lines.suffix(12).contains(where: { $0.range(of: asks, options: .regularExpression) != nil }) {
            return lines.suffix(20).joined(separator: "\n")
        }
        let start = lines.dropLast().lastIndex { !$0.hasSuffix("\\") }.map { $0 + 1 } ?? 0
        return lines[min(start, lines.count)...].joined(separator: "\n")
    }
}
