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
        radius: width / 2
        color: theme.foreground
        opacity: control.down ? 0.2 : control.hovered || control.visualFocus ? 0.12 : 0
    }
    contentItem: Glyph { symbol: control.symbol }
    HoverHandler { cursorShape: Qt.PointingHandCursor }
}
