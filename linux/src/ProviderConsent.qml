import QtQuick

ConfirmDialog {
    id: consent
    property var item: ({})
    property bool select: false
    title: qsTr("Enable %1?").arg(item.name || "")
    body: qsTr("This runs %1 as your user. It may download software and access local files. Your questions, profile and enabled knowledge go to this provider.").arg(item.command || "")
    acceptLabel: qsTr("Enable")
    onAccepted: backend.assistant.enable(item.id, true, select, item.command)
    Connections {
        target: backend.preferences
        function onChanged() { consent.close() }
    }
}
