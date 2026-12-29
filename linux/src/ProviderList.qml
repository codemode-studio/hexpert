import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: page
    readonly property var agent: backend.assistant
    readonly property bool editable: !agent.busy && !backend.meeting.assistant.busy
    readonly property var found: agent.providers.filter(item => item.enabled || item.installed)
    readonly property bool all: showAll || !found.length
    property bool showAll: false
    property var expanded: []
    property string choosingModels: ""
    Layout.fillWidth: true
    spacing: 10

    function toggle(id) {
        expanded = expanded.includes(id) ? expanded.filter(item => item !== id) : expanded.concat([id])
    }

    RowLayout {
        Layout.fillWidth: true
        Heading { text: qsTr("Providers") }
        ActionButton {
            visible: page.found.length > 0 && page.found.length < page.agent.providers.length
            subtle: true
            text: page.showAll ? qsTr("Show Discovered") : qsTr("Show All")
            onClicked: page.showAll = !page.showAll
        }
        ActionButton { text: qsTr("Add Provider"); enabled: page.editable; onClicked: registry.open() }
    }
    InlineText { text: backend.registry.problem; visible: !!text && !registry.visible }
    RegistrySheet { id: registry; consent: confirm }
    onVisibleChanged: if (!visible) registry.close()
    Component.onDestruction: backend.registry.cancel()
    SettingsGroup {
        Repeater {
            model: page.all ? page.found.concat(page.agent.providers.filter(item => !item.enabled && !item.installed)) : page.found
            ColumnLayout {
                id: provider
                required property var modelData
                required property int index
                readonly property bool open: page.expanded.includes(modelData.id)
                readonly property var models: open ? modelData.options[0]?.models || [] : []
                readonly property bool choosing: page.choosingModels === modelData.id
                Layout.fillWidth: true
                spacing: 0
                SettingRule { visible: provider.index > 0 }
                RowLayout {
                    Layout.fillWidth: true
                    Layout.rightMargin: 14
                    DisclosureRow {
                        label: provider.modelData.name
                        logo: provider.modelData.id
                        detail: hint.detail
                        expanded: provider.open
                        onClicked: page.toggle(provider.modelData.id)
                    }
                    ChatGptSignIn {
                        visible: hint.signsInHere
                        enabled: page.editable
                    }
                    SettingSwitch {
                        visible: !hint.signsInHere
                        Accessible.name: provider.modelData.name
                        checked: provider.modelData.enabled
                        enabled: page.editable && (provider.modelData.enabled || provider.modelData.runnable)
                        onToggled: {
                            const item = provider.modelData
                            if (checked) {
                                checked = Qt.binding(() => provider.modelData.enabled)
                                confirm.item = item
                                confirm.open()
                            } else {
                                page.agent.enable(item.id, false)
                            }
                        }
                    }
                }
                ProviderLoginHint {
                    id: hint
                    spec: provider.modelData
                }
                ProviderOptions { spec: provider.open ? provider.modelData : null }
                SettingRule { visible: provider.models.length > 1 }
                DisclosureRow {
                    visible: provider.models.length > 1
                    label: qsTr("Models in Menus")
                    expanded: provider.choosing
                    onClicked: page.choosingModels = provider.choosing ? "" : provider.modelData.id
                }
                Repeater {
                    model: provider.choosing ? provider.models : []
                    SettingRow {
                        id: modelRow
                        required property var modelData
                        label: modelData.label
                        SettingSwitch {
                            Accessible.name: parent.label
                            checked: modelRow.modelData.enabled
                            enabled: page.editable
                            onToggled: page.agent.showModel(provider.modelData.id, modelRow.modelData.value, checked)
                        }
                    }
                }
                SettingRule { visible: planRow.visible }
                SettingRow {
                    id: planRow
                    visible: provider.open && provider.modelData.id === "chatgpt" && backend.chatGpt.signedIn
                    label: qsTr("Using ChatGPT Plan")
                    detail: backend.chatGpt.email
                    ActionButton {
                        text: qsTr("Manage Usage")
                        onClicked: Qt.openUrlExternally("https://chatgpt.com/settings/usage")
                    }
                    ActionButton {
                        text: qsTr("Sign Out")
                        enabled: page.editable
                        onClicked: {
                            page.agent.enable("chatgpt", false)
                            backend.chatGpt.signOut()
                        }
                    }
                }
                SettingRule { visible: provider.open }
                SettingRow {
                    visible: provider.open
                    label: provider.modelData.command
                    ActionButton {
                        visible: provider.modelData.enabled && !hint.signsInHere
                        text: qsTr("Check Again")
                        enabled: page.editable && !provider.modelData.connecting
                        onClicked: page.agent.check(provider.modelData.id)
                    }
                    ActionButton {
                        visible: !provider.modelData.enabled || hint.signsInHere
                        text: qsTr("Remove Provider")
                        enabled: page.editable
                        onClicked: {
                            remove.item = provider.modelData
                            remove.open()
                        }
                    }
                }
            }
        }
    }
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
        onAccepted: {
            if (item.id === "chatgpt") {
                page.agent.enable(item.id, false)
                backend.chatGpt.remove()
            }
            backend.registry.remove(item.id)
        }
    }
    ProviderConsent { id: confirm }
}
