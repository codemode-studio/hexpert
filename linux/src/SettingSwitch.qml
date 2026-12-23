import QtQuick
import QtQuick.Templates as T

T.Switch {
    id: toggle
    implicitWidth: 40
    implicitHeight: 32
    hoverEnabled: true
    opacity: enabled ? 1 : 0.5
    indicator: Rectangle {
        width: 38
        height: 22
        anchors.centerIn: parent
        radius: height / 2
        color: toggle.checked ? theme.accent : Qt.alpha(theme.foreground, toggle.hovered ? 0.34 : 0.23)
        border.color: toggle.visualFocus ? theme.foreground : "transparent"
        Rectangle {
            x: 3 + toggle.visualPosition * (parent.width - width - 6)
            y: 3
            width: 16
            height: 16
            radius: width / 2
            color: toggle.checked ? theme.accentForeground : theme.foreground
        }
    }
    HoverHandler { cursorShape: Qt.PointingHandCursor }
}
