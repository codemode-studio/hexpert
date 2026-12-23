import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Templates as T

Rectangle {
    id: segments
    required property var model
    required property string selection
    signal picked(string value)
    implicitWidth: choices.implicitWidth + 4
    implicitHeight: choices.implicitHeight + 4
    radius: Math.min(8, theme.radius)
    color: Qt.alpha(theme.foreground, 0.06)
    border.color: Qt.alpha(theme.foreground, 0.14)
    Accessible.role: Accessible.Grouping
    RowLayout {
        id: choices
        anchors.centerIn: parent
        spacing: 2
        Repeater {
            model: segments.model
            T.Button {
                id: segment
                required property var modelData
                checked: segments.selection === modelData.value
                text: modelData.label
                hoverEnabled: true
                leftPadding: 10
                rightPadding: 10
                topPadding: 5
                bottomPadding: 5
                implicitHeight: Math.max(28, implicitContentHeight + topPadding + bottomPadding)
                implicitWidth: implicitContentWidth + leftPadding + rightPadding
                Accessible.role: Accessible.RadioButton
                Accessible.name: text
                Accessible.checked: checked
                onClicked: if (!checked) segments.picked(modelData.value)
                contentItem: Label {
                    text: segment.text
                    color: segment.checked ? theme.accentForeground : theme.foreground
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    font.pixelSize: theme.textSize
                    font.weight: Font.Medium
                }
                background: Rectangle {
                    radius: Math.min(6, theme.radius)
                    color: segment.checked ? theme.accent
                        : Qt.alpha(theme.foreground, segment.down ? 0.16 : segment.hovered ? 0.1 : 0)
                    border.color: segment.visualFocus ? theme.accent : "transparent"
                }
                HoverHandler { cursorShape: Qt.PointingHandCursor }
            }
        }
    }
}
