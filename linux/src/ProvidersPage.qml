import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: page
    readonly property var agent: backend.assistant
    readonly property var prefs: backend.preferences
    readonly property bool editable: !agent.busy && !backend.meeting.assistant.busy
    readonly property var connected: agent.order.map(id => agent.providers.find(item => item.id === id)).filter(Boolean)
    readonly property var ready: agent.providers.filter(item => !item.enabled && (item.installed || item.source))
    readonly property var pinned: connected.find(item => item.id === prefs.values.assistant)
    readonly property var opened: connected.find(item => item.id === open)
    readonly property bool covered: !!opened
    readonly property Component action: Component {
        ActionButton { text: qsTr("Add Provider"); enabled: page.editable; onClicked: registry.open() }
    }
    property string open: ""
    spacing: 10

    SetupSection { page: "providers"; visible: !page.covered && needs.length > 0 }
    InlineText { text: backend.registry.problem; visible: !!text && !registry.visible && !page.covered }

    Loader {
        Layout.fillWidth: true
        active: page.covered
        visible: active
        sourceComponent: ProviderDetails {
            spec: page.opened
            first: page.connected[0]?.id === page.open
            editable: page.editable
            onClosed: page.open = ""
            onAnswerFirst: page.agent.reorder([page.open].concat(page.agent.order.filter(id => id !== page.open)))
            onDisconnected: backend.disconnectProvider(page.open)
        }
    }

    ProviderOrder {
        visible: !page.covered && page.connected.length > 0
        providers: page.connected
        editable: page.editable
        onOpened: id => page.open = id
        onReordered: ids => page.agent.reorder(ids)
    }
    RowLayout {
        visible: !page.covered && page.connected.length > 1
        Layout.fillWidth: true
        InlineText {
            text: page.pinned ? qsTr("Only %1 answers.").arg(page.pinned.name)
                : qsTr("If one fails or reaches its limit, the next one answers and receives your request, profile, memory and earlier work.")
        }
        ActionButton {
            visible: !!page.pinned
            enabled: page.editable
            text: qsTr("Let the Others Take Over")
            onClicked: page.prefs.setValue("assistant", "")
        }
    }
    Heading { visible: !page.covered && page.ready.length > 0; text: qsTr("Ready to Connect"); Layout.topMargin: 14 }
    Repeater {
        model: page.covered ? [] : page.ready
        RowLayout {
            id: found
            required property var modelData
            Layout.fillWidth: true
            Layout.minimumHeight: 50
            spacing: 8
            ProviderEntry { id: entry; Layout.fillWidth: true; spec: found.modelData; summaryLines: 4 }
            ChatGptSignIn { visible: entry.status.signsInHere; enabled: page.editable }
            ActionButton {
                visible: !!found.modelData.source
                subtle: true
                enabled: page.editable
                text: qsTr("Remove")
                Accessible.name: qsTr("Remove %1").arg(found.modelData.name)
                onClicked: {
                    remove.item = found.modelData
                    remove.open()
                }
            }
            ActionButton {
                visible: found.modelData.runnable && !entry.status.signsInHere
                enabled: page.editable
                text: qsTr("Connect")
                Accessible.name: qsTr("Connect %1").arg(found.modelData.name)
                onClicked: {
                    consent.item = found.modelData
                    consent.open()
                }
            }
        }
    }

    RegistrySheet { id: registry; consent: consent }
    onVisibleChanged: if (!visible) registry.close()
    Component.onDestruction: backend.registry.cancel()
    Connections {
        target: backend.preferences
        function onChanged() { remove.close() }
    }
    ConfirmDialog {
        id: remove
        property var item: ({})
        title: qsTr("Remove %1?").arg(item.name || "")
        body: qsTr("This removes the provider and any executable downloaded by Hexpert. Your history stays.")
        acceptLabel: qsTr("Remove")
        onAccepted: backend.registry.remove(item.id)
    }
    ProviderConsent { id: consent }
}
