import QtQuick

ConfirmDialog {
    id: consent
    property var item: ({})
    property bool select: false
    title: qsTr("Connect %1?").arg(item.name || "")
    body: qsTr("%1 runs with your account. It may download software and access your files. Your requests, profile and memory go to it.").arg(item.name || "")
    acceptLabel: qsTr("Connect")
    onAccepted: backend.assistant.enable(item.id, true, select, item.command)
    Connections {
        target: backend.preferences
        function onChanged() { consent.close() }
    }
}
