import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: section
    readonly property var prefs: backend.preferences
    readonly property var store: backend.habits
    readonly property bool masked: Boolean(prefs && prefs.values.privateMode)
    readonly property bool rememberWork: Boolean(prefs && prefs.values.rememberWork)
    readonly property bool busy: backend.assistant.busy
    readonly property var entries: store && !masked ? store.items : []
    readonly property string problem: store && !masked ? store.problem : ""

    Layout.fillWidth: true
    visible: Boolean(store) && (masked || entries.length > 0 || !!problem)
    spacing: 10

    onMaskedChanged: if (masked) confirmAll.close()
    onVisibleChanged: {
        if (!visible)
            confirmAll.close()
        else if (store && !masked)
            store.refresh()
    }
    Component.onDestruction: confirmAll.close()

    RowLayout {
        Layout.fillWidth: true
        Heading { text: qsTr("Habits") }
        ActionButton {

            visible: !section.masked && section.entries.length > 0
            enabled: !section.busy
            text: qsTr("Forget All")
            onClicked: confirmAll.open()
        }
    }

    InlineText {

        visible: section.masked
        text: section.rememberWork
            ? qsTr("Turn off Private Mode to view or erase habits. Saved habits still apply while Remember Between Sessions is on.")
            : qsTr("Turn off Private Mode to view or erase habits.")
    }

    InlineText {

        visible: !section.masked && section.entries.length > 0 && !section.rememberWork
        text: qsTr("Saved habits are not shared while Remember Between Sessions is off.")
    }

    InlineText {

        visible: !section.masked && !!section.problem
        text: section.problem
    }

    SettingsGroup {

        visible: !section.masked && section.entries.length > 0
        Repeater {
            model: section.entries
            ColumnLayout {
                id: item
                required property var modelData
                required property int index
                Layout.fillWidth: true
                spacing: 0
                SettingRule { visible: item.index > 0 }
                SettingRow {
                    label: item.modelData.text
                    detail: item.modelData.said ? qsTr("“%1”").arg(item.modelData.said) : ""
                    ActionButton {

                        enabled: !section.busy
                        text: qsTr("Erase")
                        Accessible.name: qsTr("Erase") + " " + item.modelData.text
                        onClicked: section.store.erase(item.modelData.id)
                    }
                }
            }
        }
    }

    ConfirmDialog {
        id: confirmAll

        title: qsTr("Forget all habits?")
        body: qsTr("This permanently deletes every saved habit and starts a new assistant session.")
        acceptLabel: qsTr("Forget All")
        onAccepted: if (section.store) section.store.forgetAll()
    }
}
