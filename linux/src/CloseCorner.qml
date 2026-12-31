import QtQuick
import QtQuick.Templates as T

T.Button {
    id: control
    property bool shown: false
    width: 22
    height: 22
    padding: 4
    opacity: shown || visualFocus ? 1 : 0
    text: qsTr("Dismiss")
    Accessible.name: text
    Behavior on opacity { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
    background: GlassPanel {
        radius: theme.radius > 0 ? width / 2 : 0
        Rectangle {
            anchors.fill: parent
            radius: parent.radius
            color: theme.foreground
            opacity: control.down ? 0.16 : control.hovered ? 0.1 : 0
        }
    }
    contentItem: Glyph { symbol: "close"; ink: theme.foreground }
    HoverHandler { cursorShape: Qt.PointingHandCursor }
}
