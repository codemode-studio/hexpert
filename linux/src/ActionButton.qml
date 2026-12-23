import QtQuick
import QtQuick.Controls
import QtQuick.Templates as T

T.Button {
    id: button
    property bool primary: false
    property bool subtle: false
    leftPadding: 11
    rightPadding: leftPadding
    topPadding: 6
    bottomPadding: topPadding
    implicitHeight: Math.max(30, implicitContentHeight + topPadding + bottomPadding)
    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    hoverEnabled: true
    opacity: enabled ? 1 : 0.5
    contentItem: Label {
        text: button.text
        color: button.primary ? theme.accentForeground : theme.foreground
        textFormat: Text.PlainText
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
        font.pixelSize: theme.textSize
        font.weight: Font.Medium
    }
    background: Rectangle {
        radius: Math.min(8, theme.radius)
        color: button.primary ? theme.accent : Qt.alpha(theme.foreground, button.down ? 0.19
            : button.hovered ? 0.14 : button.subtle ? 0 : 0.08)
        border.color: button.visualFocus ? theme.accent : "transparent"
        opacity: button.primary && button.down ? 0.77 : 1
    }
    HoverHandler { cursorShape: Qt.PointingHandCursor }
}
