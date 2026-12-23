import QtQuick
import QtQuick.Layouts

Rectangle {
    id: group
    default property alias rows: body.data
    Layout.fillWidth: true
    implicitHeight: body.implicitHeight + 4
    radius: theme.radius
    color: Qt.alpha(theme.foreground, 0.055)
    border.color: Qt.alpha(theme.foreground, 0.12)
    ColumnLayout {
        id: body
        anchors.fill: parent
        anchors.margins: 2
        spacing: 0
    }
}
