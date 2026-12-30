import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import QtQuick.Templates as T

RowLayout {
    id: signIn
    ActionButton {
        visible: backend.chatGpt.connecting
        text: qsTr("Cancel")
        onClicked: backend.chatGpt.cancel()
    }
    T.Button {
        id: button
        visible: !backend.chatGpt.connecting
        text: qsTr("Continue with ChatGPT")
        leftPadding: 13
        rightPadding: leftPadding
        implicitHeight: 32
        implicitWidth: implicitContentWidth + leftPadding + rightPadding
        opacity: !enabled ? 0.5 : down ? 0.77 : 1
        contentItem: RowLayout {
            spacing: 7
            IconImage {
                source: "qrc:/providers/codex.svg"
                sourceSize: Qt.size(15, 15)
                color: theme.panelBackground
            }
            Label {
                text: button.text
                color: theme.panelBackground
                font.pixelSize: theme.textSize
                font.weight: Font.Medium
            }
        }
        background: Rectangle {
            radius: Math.min(height / 2, theme.radius > 0 ? height / 2 : 0)
            color: theme.foreground
            border.color: button.visualFocus ? theme.accent : "transparent"
            border.width: 2
        }
        onClicked: backend.chatGpt.signIn()
        HoverHandler { cursorShape: Qt.PointingHandCursor }
    }
}
