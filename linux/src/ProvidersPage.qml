import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T

ColumnLayout {
    id: page
    readonly property var agent: backend.assistant
    readonly property bool editable: !agent.busy && !backend.meeting.assistant.busy
    property string expanded: agent.providers.find(item => item.enabled)?.id || ""
    property bool choosingModels: false
    spacing: 10
    RowLayout {
        InlineText {
            text: qsTr("Enabled providers use your signed-in accounts. Automatic tries the next provider if one fails before answering.")
        }
        ActionButton { text: qsTr("Add Provider"); enabled: page.editable; onClicked: registry.open() }
    }
    InlineText { text: backend.registry.problem; visible: !!text && !registry.visible }
    RegistrySheet { id: registry; consent: confirm }
    onVisibleChanged: if (!visible) registry.close()
    Component.onDestruction: backend.registry.cancel()
    Repeater {
        model: page.agent.providers.filter(item => item.enabled || item.installed)
            .concat(page.agent.providers.filter(item => !item.enabled && !item.installed))
        SettingsGroup {
            id: provider
            required property var modelData
            readonly property bool selected: page.expanded === modelData.id
            RowLayout {
                Layout.fillWidth: true
                Layout.rightMargin: 14
                T.AbstractButton {
                    id: disclosure
                    Layout.fillWidth: true
                    implicitHeight: Math.max(51, implicitContentHeight)
                    leftPadding: 14
                    rightPadding: leftPadding
                    checked: provider.selected
                    hoverEnabled: true
                    Accessible.name: provider.modelData.name
                    Accessible.description: providerHint.detail
                    Accessible.expanded: checked
                    onClicked: {
                        page.expanded = checked ? "" : provider.modelData.id
                        page.choosingModels = false
                    }
                    contentItem: SettingRow {
                        label: provider.modelData.name
                        logo: provider.modelData.id
                        detail: providerHint.detail
                        Glyph {
                            symbol: "chevron"
                            implicitWidth: 15
                            rotation: provider.selected ? 90 : disclosure.mirrored ? 180 : 0
                        }
                    }
                    background: Rectangle {
                        radius: theme.radius
                        color: Qt.alpha(theme.foreground, disclosure.hovered || disclosure.visualFocus ? 0.07 : 0)
                    }
                }
                SettingSwitch {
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
                id: providerHint
                spec: provider.modelData
            }
            SettingRule { visible: provider.selected }
            SettingRow {
                visible: provider.selected
                label: provider.modelData.command
                ActionButton {
                    visible: provider.modelData.enabled
                    text: qsTr("Check")
                    enabled: page.editable && !provider.modelData.connecting
                    onClicked: page.agent.check(provider.modelData.id)
                }
                ActionButton {
                    visible: !provider.modelData.enabled
                    text: qsTr("Remove")
                    enabled: page.editable
                    onClicked: {
                        remove.item = provider.modelData
                        remove.open()
                    }
                }
            }
            ProviderOptions { spec: provider.selected ? provider.modelData : null }
            readonly property var models: selected ? modelData.options[0]?.models || [] : []
            SettingRule { visible: provider.models.length > 1 }
            SettingRow {
                visible: provider.models.length > 1
                label: qsTr("Models in Assistant")
                ActionButton {
                    text: page.choosingModels ? qsTr("Done") : qsTr("Choose Models")
                    onClicked: page.choosingModels = !page.choosingModels
                }
            }
            Repeater {
                model: page.choosingModels ? provider.models : []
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
        onAccepted: backend.registry.remove(item.id)
    }
    ProviderConsent { id: confirm }
}
