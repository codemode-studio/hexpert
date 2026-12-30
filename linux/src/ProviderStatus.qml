import QtQuick

// What a provider needs from the user, in words. Commands and adapters stay out of it.
QtObject {
    id: status
    required property var spec
    readonly property bool failed: Boolean(spec?.enabled && !spec.connecting && spec.error)
    readonly property bool signIn: failed && needsLogin(spec.error)
    readonly property bool chatGpt: Boolean(spec?.id === "chatgpt" && spec.runnable)
    readonly property bool signsInHere: chatGpt && !backend.chatGpt.signedIn && (failed || !spec.enabled)
    readonly property string step: signsInHere ? backend.chatGpt.step : ""
    readonly property bool problem: step ? !backend.chatGpt.connecting : failed || !spec?.runnable
    readonly property string message: failed ? sanitize(spec.error) : ""
    readonly property string summary: {
        if (!spec?.runnable)
            return qsTr("Not installed")
        if (step)
            return step
        if (!spec.enabled)
            return ""
        if (spec.connecting)
            return qsTr("Connecting…")
        if (failed)
            return signIn || signsInHere ? qsTr("Sign in again") : qsTr("Couldn’t connect")
        return [chosen(["model"]), chosen(["thought_level", "reasoning_effort", "effort"])].filter(Boolean).join(" · ") || qsTr("Connected")
    }
    readonly property string signInCommand: !signIn || spec.source ? ""
        : ({claude: "claude auth login", codex: "codex login", grok: "grok"})[spec.id] || ""

    Component.onCompleted: if (chatGpt) backend.chatGpt.refresh()
    onFailedChanged: if (failed && chatGpt) backend.chatGpt.refresh()

    function chosen(categories) {
        const option = (spec.options || []).find(item => categories.includes(item.category))
        const choices = option ? (option.models || []).concat(option.choices || []) : []
        return choices.find(item => item.value === option.current)?.label || ""
    }

    function sanitize(raw) {
        const text = String(raw || "")
            .replace(/[\x00-\x1f\x7f]+/g, " ")
            .replace(/\s+/g, " ")
            .trim()
            .replace(/(https?:\/\/)[^\s/@]+:[^\s/@]+@/gi, "$1[redacted]@")
            .replace(/\b(Bearer|Basic)\s+[A-Za-z0-9._~+/=-]{8,}/gi, "$1 [redacted]")
            .replace(/--(api[-_]?key|access[-_]?token|auth[-_]?token|refresh[-_]?token|token|secret|password)\s+("[^"]*"|'[^']*'|[^\s,;]+)/gi, "--$1 [redacted]")
            .replace(/\b(api[_-]?key|access[_-]?token|auth[_-]?token|refresh[_-]?token|token|secret|password|authorization)\s*([:=])\s*("[^"]*"|'[^']*'|[^\s,;]+)/gi, "$1$2[redacted]")
            .replace(/\b(?:sk-[A-Za-z0-9_-]{12,}|gh[pousr]_[A-Za-z0-9]{16,}|xai-[A-Za-z0-9_-]{12,}|AIza[A-Za-z0-9_-]{20,})\b/g, "[redacted]")
        return text.length > 220 ? text.slice(0, 219).trimEnd() + "…" : text
    }

    function needsLogin(raw) {
        const text = String(raw).toLowerCase()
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
}
