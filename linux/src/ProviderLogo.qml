import QtQuick
import QtQuick.Controls.impl

Item {
    id: logo
    required property string provider
    readonly property string file: ({chatgpt: "codex", claude: "claude", codex: "codex", antigravity: "agy", grok: "grok",
        gemini: "gemini", copilot: "copilot", cursor: "cursor"})[provider] || ""
    implicitWidth: 18
    implicitHeight: 18
    IconImage {
        anchors.centerIn: parent
        visible: !!logo.file
        source: logo.file ? "qrc:/providers/" + logo.file + ".svg" : ""
        sourceSize: Qt.size(16, 16)
        color: theme.foreground
    }
    Glyph {
        anchors.centerIn: parent
        visible: !logo.file
        symbol: logo.provider === "local" ? "bolt" : "providers"
    }
}
