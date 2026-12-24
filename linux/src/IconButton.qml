import QtQuick
import QtQuick.Templates as T

T.Button {
    id: control
    property string symbol
    padding: 3
    implicitWidth: 26
    implicitHeight: 26
    opacity: enabled ? 1 : 0.35
    Accessible.name: text
    background: Rectangle {
        radius: theme.radius > 0 ? width / 2 : 0
        color: theme.foreground
        opacity: control.down ? 0.16 : control.hovered || control.visualFocus ? 0.1 : 0
    }
    contentItem: Glyph {
        symbol: control.symbol
        ink: Qt.alpha(theme.foreground, control.hovered ? 0.92 : 0.72)
    }
    HoverHandler { cursorShape: Qt.PointingHandCursor }
}
