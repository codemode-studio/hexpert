import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T

ColumnLayout {
    id: details
    required property var spec
    required property bool first
    required property bool editable
    readonly property var agent: backend.assistant
    readonly property var models: spec.options[0]?.models || []
    readonly property var shown: models.filter(item => item.enabled)
    readonly property bool signedIn: entry.status.chatGpt && backend.chatGpt.signedIn
    property bool choosing: false
    signal closed()
    signal answerFirst()
    signal disconnected()
    spacing: 10

    T.AbstractButton {
        id: back
        text: qsTr("Providers")
        implicitHeight: 30
        implicitWidth: implicitContentWidth + 14
        Layout.leftMargin: -6
        rightPadding: 8
        hoverEnabled: true
        onClicked: details.closed()
        contentItem: RowLayout {
            spacing: 4
            Glyph { symbol: "back"; implicitWidth: 16; rotation: back.mirrored ? 180 : 0 }
            InlineText { text: back.text }
        }
        background: Rectangle {
            radius: Math.min(6, theme.radius)
            color: Qt.alpha(theme.foreground, back.hovered ? 0.07 : 0)
            border.color: back.visualFocus ? theme.accent : "transparent"
        }
        HoverHandler { cursorShape: Qt.PointingHandCursor }
        Component.onCompleted: forceActiveFocus()
    }
    RowLayout {
        Layout.fillWidth: true
        Layout.bottomMargin: 6
        spacing: 12
        ProviderEntry { id: entry; Layout.fillWidth: true; spec: details.spec; tile: 46; nameSize: theme.textSize + 6; summaryLines: 4 }
        AnswersFirst { visible: details.first && details.agent.order.length > 1 }
        ActionButton {
            visible: !details.first
            enabled: details.editable
            text: qsTr("Answer First")
            onClicked: details.answerFirst()
        }
    }
    SettingsGroup {
        visible: entry.status.failed && !entry.status.signsInHere
        SettingRow {
            label: entry.status.signInCommand ? qsTr("Run %1 in a terminal to sign in").arg(entry.status.signInCommand) : entry.status.message
            detail: entry.status.signInCommand ? entry.status.message : ""
            ActionButton {
                text: qsTr("Check Again")
                enabled: details.editable && !details.spec.connecting
                onClicked: details.agent.check(details.spec.id)
            }
        }
    }
    SettingsGroup {
        visible: details.spec.options.length > 0
        ProviderOptions { spec: details.spec }
        SettingRule { visible: details.models.length > 1 }
        DisclosureRow {
            visible: details.models.length > 1
            label: qsTr("Models in Menus")
            detail: qsTr("%1 of %2").arg(details.shown.length).arg(details.models.length)
            expanded: details.choosing
            onClicked: details.choosing = !details.choosing
        }
        Repeater {
            model: details.choosing ? details.models : []
            SettingRow {
                id: choice
                required property var modelData
                label: modelData.label
                SettingSwitch {
                    Accessible.name: parent.label
                    checked: choice.modelData.enabled
                    enabled: details.editable
                    onToggled: details.agent.showModel(details.spec.id, choice.modelData.value, checked)
                }
            }
        }
    }
    SettingsGroup {
        visible: details.signedIn
        SettingRow {
            label: qsTr("Using ChatGPT Plan")
            detail: backend.chatGpt.email
            ActionButton {
                text: qsTr("Manage Usage")
                onClicked: Qt.openUrlExternally("https://chatgpt.com/settings/usage")
            }
        }
    }
    RowLayout {
        spacing: 8
        ChatGptSignIn { visible: entry.status.signsInHere; enabled: details.editable }
        ActionButton {
            text: details.signedIn ? qsTr("Sign Out") : qsTr("Disconnect")
            enabled: details.editable
            onClicked: details.disconnected()
        }
    }
}
