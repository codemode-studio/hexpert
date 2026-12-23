import QtQuick
import QtQuick.Layouts

SettingsGroup {
    id: section
    default property alias content: body.data
    property bool expanded: false
    DisclosureRow {
        label: qsTr("Advanced")
        expanded: section.expanded
        onClicked: section.expanded = !section.expanded
    }
    ColumnLayout {
        id: body
        visible: section.expanded
        Layout.fillWidth: true
        spacing: 0
    }
}
