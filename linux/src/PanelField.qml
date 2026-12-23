import QtQuick
import QtQuick.Controls
import QtQuick.Templates as T

T.TextField {
    id: field
    implicitWidth: 180
    implicitHeight: Math.max(34, theme.textSize + 18)
    leftPadding: 10
    rightPadding: leftPadding
    color: theme.foreground
    verticalAlignment: TextInput.AlignVCenter
    selectionColor: theme.accent
    selectedTextColor: theme.accentForeground
    font.pixelSize: theme.textSize
    Accessible.name: placeholderText
    clip: true
    background: Rectangle {
        radius: Math.min(8, theme.radius)
        color: theme.field
        border.color: field.activeFocus ? theme.accent : Qt.alpha(theme.foreground, 0.14)
    }
    Label {
        anchors.fill: parent
        leftPadding: field.leftPadding
        rightPadding: field.rightPadding
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
        color: Qt.alpha(theme.foreground, 0.7)
        visible: !field.text && !field.preeditText
        text: field.placeholderText
        textFormat: Text.PlainText
    }
}
