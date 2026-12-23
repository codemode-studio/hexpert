import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

SettingsSheet {
    id: sheet
    property var entries: []
    readonly property bool masked: Boolean(backend.preferences.values.privateMode)
    readonly property bool busy: Boolean(backend.assistant.busy)
    function refresh() {
        entries = masked ? [] : backend.history.earlierWork().slice().reverse()
    }
    onMaskedChanged: if (masked) { confirmation.close(); confirmAll.close(); entries = [] } else if (opened) refresh()
    onAboutToShow: refresh()
    onOpened: done.forceActiveFocus()
    onClosed: { confirmation.close(); confirmation.entry = ({}); confirmAll.close(); entries = [] }
    Connections {
        target: backend.history
        function onUpdated() { if (sheet.opened) sheet.refresh() }
    }
    contentItem: ColumnLayout {
        spacing: 12
        LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        RowLayout {
            Heading { text: qsTr("Earlier Work"); font.pixelSize: theme.textSize + 5 }
            ActionButton {
                text: qsTr("Erase All")
                enabled: !sheet.busy && !sheet.masked && sheet.entries.length > 0
                onClicked: confirmAll.open()
            }
            ActionButton { id: done; text: qsTr("Done"); onClicked: sheet.close() }
        }
        InlineText { visible: !sheet.entries.length; text: qsTr("No earlier work") }
        InlineText { visible: !!text; text: backend.history.problem }
        ListView {
            id: work
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 12
            clip: true
            model: sheet.entries
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: PanelScrollBar {}
            delegate: SettingsGroup {
                id: item
                required property var modelData
                width: work.width - 10
                SettingRow {
                    label: item.modelData.question
                    detail: item.modelData.date
                    ActionButton {
                        text: qsTr("Delete")
                        enabled: !sheet.busy && !sheet.masked
                        onClicked: {
                            confirmation.entry = item.modelData
                            confirmation.open()
                        }
                    }
                }
                SettingRule { visible: !!item.modelData.answer }
                InlineText {
                    visible: !!item.modelData.answer
                    Layout.margins: 14
                    text: item.modelData.answer
                }
            }
        }
    }
    ConfirmDialog {
        id: confirmation
        property var entry: ({})
        title: qsTr("Delete this request and its replies from History?")
        body: entry.question || ""
        acceptLabel: qsTr("Delete")
        onAccepted: backend.history.eraseRequest(entry.day, entry.id)
    }
    ConfirmDialog {
        id: confirmAll
        title: qsTr("Erase all earlier work?")
        body: qsTr("This permanently deletes every assistant request and reply from History. Meetings stay.")
        acceptLabel: qsTr("Erase All")
        onAccepted: backend.history.eraseAllAssistant()
    }
}
