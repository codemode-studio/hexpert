import QtQuick
import QtQuick.Controls
import QtQuick.Effects
import QtQuick.Layouts

IslandPanel {
    id: pill
    required property string text
    property string symbol
    property string provider
    property string queued
    property bool driving: false
    property bool stoppable: driving
    property bool moving: false
    property bool clickable: false
    property int lines: 1
    readonly property color red: Qt.rgba(0.76, 0.18, 0.16, 1)
    signal stop()
    signal clicked()

    radius: theme.radius <= 0 ? 0 : label.lineCount > 1 ? Math.min(20, height / 2) : height / 2
    border.color: driving ? Qt.alpha(symbol === "pause" ? theme.warning : Qt.rgba(1, 0.41, 0.38, 1), 0.5) : theme.border
    implicitWidth: row.implicitWidth + (stoppable ? 23 : 28)
    implicitHeight: Math.max(row.implicitHeight, stoppable ? 26 : 0) + 16
    Accessible.role: clickable ? Accessible.Button : Accessible.StaticText
    Accessible.name: pill.text
    Accessible.onPressAction: if (clickable) pill.clicked()

    MouseArea {
        anchors.fill: parent
        enabled: pill.clickable
        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: pill.clicked()
    }
    RowLayout {
        id: row
        anchors.fill: parent
        anchors.leftMargin: pill.stoppable ? 15 : 14
        anchors.rightMargin: pill.stoppable ? 8 : 14
        spacing: 8
        ProviderTile {
            visible: !!pill.provider
            provider: pill.provider
        }
        Glyph {
            visible: !!pill.symbol
            symbol: pill.symbol
            implicitWidth: 16
            ink: !pill.driving ? theme.foreground : pill.symbol === "pause" ? theme.warning : Qt.rgba(1, 0.41, 0.38, 1)
        }
        Label {
            id: label
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: pill.text
            textFormat: Text.PlainText
            wrapMode: pill.lines > 1 ? Text.Wrap : Text.NoWrap
            maximumLineCount: pill.lines
            elide: Text.ElideRight
            color: Qt.alpha(theme.foreground, pill.moving ? 0.6 : 1)
            font.pixelSize: theme.textSize
            font.weight: Font.Medium

            Item {
                id: glint
                property real at: -0.3
                anchors.fill: parent
                visible: pill.moving
                layer.enabled: visible
                layer.effect: MultiEffect {
                    maskEnabled: true
                    maskSource: letters
                }
                Rectangle {
                    x: glint.width * glint.at - width / 2
                    width: Math.max(40, glint.width * 0.36)
                    height: glint.height
                    gradient: Gradient {
                        orientation: Gradient.Horizontal
                        GradientStop { position: 0; color: Qt.alpha(theme.foreground, 0) }
                        GradientStop { position: 0.5; color: theme.foreground }
                        GradientStop { position: 1; color: Qt.alpha(theme.foreground, 0) }
                    }
                }
                NumberAnimation on at {
                    running: pill.visible && pill.moving
                    from: -0.3
                    to: 1.3
                    duration: 1600
                    loops: Animation.Infinite
                }
            }
            Item {
                id: letters
                anchors.fill: parent
                visible: false
                layer.enabled: pill.moving
                Label {
                    anchors.fill: parent
                    text: label.text
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: "white"
                    font: label.font
                }
            }
        }
        Label {
            visible: !!pill.queued
            text: pill.queued
            textFormat: Text.PlainText
            color: Qt.alpha(theme.foreground, 0.76)
            font.pixelSize: theme.textSize
        }
        IslandButton {
            compact: true
            visible: pill.stoppable
            text: qsTr("Stop")
            symbol: "stop"
            leftPadding: 11
            ink: "white"
            fill: hovered ? Qt.lighter(pill.red, 1.12) : pill.red
            onClicked: pill.stop()
        }
    }
}
