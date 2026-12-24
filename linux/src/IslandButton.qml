import QtQuick
import QtQuick.Controls
import QtQuick.Templates as T

T.Button {
    id: button
    property bool primary: false
    property bool compact: false
    property bool records: false
    property string symbol
    property color fill: Qt.alpha(theme.foreground, primary ? 0.94 : compact ? (hovered ? 0.14 : 0.07) : hovered ? 0.16 : 0.1)
    property color ink: primary ? Qt.alpha(theme.background, 1) : theme.foreground
    leftPadding: compact ? 10 : 12
    rightPadding: leftPadding
    implicitHeight: compact ? 26 : 28
    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    hoverEnabled: true
    opacity: enabled ? 1 : 0.5
    scale: down ? 0.97 : 1
    Behavior on scale { NumberAnimation { duration: 100; easing.type: Easing.OutCubic } }
    Accessible.name: text
    contentItem: Item {
        implicitWidth: extras + label.implicitWidth
        implicitHeight: label.implicitHeight
        readonly property real extras: (button.records ? 14 : 0) + (button.symbol ? 21 : 0)
        Row {
            anchors.centerIn: parent
            spacing: 6
            Rectangle {
                visible: button.records
                anchors.verticalCenter: parent.verticalCenter
                width: 8
                height: 8
                radius: 4
                color: Qt.rgba(1, 0.27, 0.23, 1)
            }
            Glyph {
                visible: !!button.symbol
                anchors.verticalCenter: parent.verticalCenter
                symbol: button.symbol
                ink: button.ink
                implicitWidth: 15
            }
            Label {
                id: label
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, Math.max(0, button.availableWidth - parent.parent.extras))
                text: button.text
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: button.ink
                font.pixelSize: theme.textSize
                font.weight: Font.Medium
            }
        }
    }
    background: Rectangle {
        radius: theme.radius > 0 ? height / 2 : 0
        color: button.fill
        border.color: button.visualFocus ? theme.accent : "transparent"
    }
    HoverHandler { cursorShape: Qt.PointingHandCursor }
}
