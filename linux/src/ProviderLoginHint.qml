import QtQuick
import QtQuick.Layouts

InlineText {
    id: hint
    required property var spec
    readonly property bool signsInHere: spec?.id === "chatgpt" && spec.runnable && !backend.chatGpt.signedIn

    function programName(command) {
        const raw = String(command || "").trim()
        if (!raw)
            return ""
        const first = raw.split(/\s+/)[0] || ""
        const slash = first.lastIndexOf("/")
        const base = slash >= 0 ? first.slice(slash + 1) : first
        return base.replace(/[\x00-\x1f\x7f]/g, "").slice(0, 64)
    }

    function sanitize(raw) {
        let text = String(raw || "")
            .replace(/[\x00-\x1f\x7f]+/g, " ")
            .replace(/\s+/g, " ")
            .trim()
        if (!text)
            return ""
        text = text
            .replace(/(https?:\/\/)[^\s/@]+:[^\s/@]+@/gi, "$1[redacted]@")
            .replace(/\b(Bearer|Basic)\s+[A-Za-z0-9._~+/=-]{8,}/gi, "$1 [redacted]")
            .replace(/--(api[-_]?key|access[-_]?token|auth[-_]?token|refresh[-_]?token|token|secret|password)\s+("[^"]*"|'[^']*'|[^\s,;]+)/gi, "--$1 [redacted]")
            .replace(/\b(api[_-]?key|access[_-]?token|auth[_-]?token|refresh[_-]?token|token|secret|password|authorization)\s*([:=])\s*("[^"]*"|'[^']*'|[^\s,;]+)/gi, "$1$2[redacted]")
            .replace(/\b(?:sk-[A-Za-z0-9_-]{12,}|gh[pousr]_[A-Za-z0-9]{16,}|xai-[A-Za-z0-9_-]{12,}|AIza[A-Za-z0-9_-]{20,})\b/g, "[redacted]")
        if (text.length > 220)
            text = text.slice(0, 219).trimEnd() + "…"
        return text
    }

    function builtInLoginKey(item) {
        if (!item || item.source)
            return ""
        const id = String(item.id || "")
        const cmd = String(item.command || "").trim()
        if (id === "claude" && (cmd === "claude-agent-acp"
                || /^npx -y @agentclientprotocol\/claude-agent-acp@[0-9][A-Za-z0-9.+_-]*$/.test(cmd)))
            return "claude"
        if (id === "codex" && (cmd === "codex-acp"
                || /^npx -y @agentclientprotocol\/codex-acp@[0-9][A-Za-z0-9.+_-]*$/.test(cmd)))
            return "codex"
        if (id === "grok" && cmd === "grok agent stdio")
            return "grok"
        return ""
    }

    function needsLogin(item) {
        if (!item || !item.enabled || !item.runnable || item.connecting || item.ready)
            return false
        const raw = String(item.error || "").trim()
        if (!raw)
            return false
        const text = raw.toLowerCase()
        if (/\bexited with code\b/.test(text) || /\btimed out\b/.test(text) || /\bcould not (find|start|open)\b/.test(text))
            return false
        return /\b(unauthenticated|unauthorized|not\s+authenticated|not\s+authorized|not\s+logged\s+in|not\s+signed\s+in)\b/.test(text)
            || /\b(auth(enticat(e|ed|ion)|oriz(e|ed|ation))?)\s+(required|failed|error|needed|expired|missing|invalid)\b/.test(text)
            || /\b(invalid|missing|expired)\s+(auth(entication)?|oauth|session|login|credentials?)\b/.test(text)
            || /\bcredentials?\s+(missing|expired|invalid|not\s+found|required)\b/.test(text)
            || /\b(login|log\s+in|sign\s+in|signin)\s+(required|needed|failed|expired|first|again|to\s+continue)\b/.test(text)
            || /\b(please|must|need|needs)\s+(to\s+)?(be\s+)?(logged\s+in|signed\s+in|log\s+in|sign\s+in|login|authenticate|run\s+\/?login)\b/.test(text)
            || /\b(failed\s+to\s+(authenticate|log\s+in|sign\s+in)|re-?authenticate|re-?login|session\s+expired|token\s+expired)\b/.test(text)
            || /\b(claude\s+auth\s+login|codex\s+login|http\s*401|status\s*401|401\s+unauthorized)\b/.test(text)
            || /(?:^|[\s(:])\/login(?=$|[\s).,;:])/.test(text)
    }

    readonly property string detail: {
        const item = spec || ({})
        if (signsInHere)
            return backend.chatGpt.step
        if (!item.runnable) {
            const program = programName(item.command)
            return program ? qsTr("Missing %1").arg(program) : qsTr("Not installed")
        }
        if (item.enabled && item.connecting)
            return qsTr("Connecting…")
        if (item.enabled && item.error)
            return sanitize(item.error)
        if (item.enabled && item.ready)
            return qsTr("Ready")
        if (item.installed)
            return item.needsAdapter ? qsTr("Installed · ACP adapter via npx") : qsTr("Installed")
        if (item.source)
            return sanitize(item.source)
        if (item.needsAdapter)
            return qsTr("ACP adapter via npx")
        return programName(item.command) || qsTr("Not installed")
    }

    text: {
        const key = builtInLoginKey(spec)
        if (!key || !needsLogin(spec))
            return ""
        if (key === "claude")
            return qsTr("Run claude auth login in a terminal, then choose Check Again.")
        if (key === "codex")
            return qsTr("Run codex login in a terminal, then choose Check Again.")
        if (key === "grok")
            return qsTr("Run grok in a terminal to sign in, then choose Check Again.")
        return ""
    }
    visible: !!text
    Component.onCompleted: if (spec?.id === "chatgpt") backend.chatGpt.refresh()
    readonly property bool failed: spec?.id === "chatgpt" && !!spec.error
    onFailedChanged: if (failed) backend.chatGpt.refresh()
    Layout.leftMargin: 14
    Layout.rightMargin: 14
    Layout.bottomMargin: 10
    font.pixelSize: Math.max(12, theme.textSize - 1)
}
