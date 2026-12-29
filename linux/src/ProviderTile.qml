import QtQuick
import QtQuick.Controls.impl

Rectangle {
    id: tile
    required property string provider
    readonly property var brand: ({
        chatgpt: ["codex", "#2b2e30"], claude: ["claude", "#d97857"], codex: ["codex", "#2b2e30"], antigravity: ["agy", "#3b70d9"], grok: ["grok", "#000000"],
        gemini: ["gemini", "#1a73e8"], copilot: ["copilot", "#24292e"], cursor: ["cursor", "#000000"], local: ["", "#ff9f0a"]
    })[provider] || ["", "#474747"]
    implicitWidth: 14
    implicitHeight: 14
    radius: theme.radius > 0 ? width * 0.27 : 0
    color: brand[1]
    border.color: width > 20 ? "#26ffffff" : "transparent"
    IconImage {
        anchors.centerIn: parent
        visible: !!tile.brand[0]
        source: tile.brand[0] ? "qrc:/providers/" + tile.brand[0] + ".svg" : ""
        width: tile.width * 0.62
        height: width
        sourceSize: Qt.size(width * 2, width * 2)
        color: "white"
    }
    Glyph {
        anchors.centerIn: parent
        visible: !tile.brand[0]
        symbol: tile.provider === "local" ? "bolt" : "providers"
        ink: "white"
        implicitWidth: Math.max(10, tile.width * 0.55)
    }
}
