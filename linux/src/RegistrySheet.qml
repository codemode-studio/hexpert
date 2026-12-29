import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

SettingsSheet {
    id: sheet
    required property var consent
    readonly property var store: backend.registry
    readonly property string query: search.text.trim().toLocaleLowerCase()
    onAboutToShow: {
        search.clear()
        store.load()
    }
    onOpened: search.forceActiveFocus()
    onClosed: {
        confirm.close()
        store.cancel()
    }
    Connections {
        target: sheet.store
        function onAdded(id) {
            if (!sheet.visible)
                return
            const item = backend.assistant.providers.find(provider => provider.id === id)
            sheet.close()
            if (item?.runnable && !item.enabled) {
                sheet.consent.item = item
                sheet.consent.open()
            }
        }
    }
    contentItem: ColumnLayout {
        spacing: 12
        LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        RowLayout {
            Heading { text: qsTr("Add Provider"); font.pixelSize: theme.textSize + 5 }
            ActionButton { text: qsTr("Cancel"); onClicked: sheet.close() }
        }
        PanelField {
            id: search
            Layout.fillWidth: true
            placeholderText: qsTr("Search ACP Registry")
        }
        InlineText { visible: sheet.store.busy; text: qsTr("Loading…") }
        RowLayout {
            visible: !!sheet.store.problem
            InlineText { text: sheet.store.problem }
            ActionButton { text: qsTr("Retry"); onClicked: sheet.store.load() }
        }
        InlineText {
            text: qsTr("No results")
            visible: !sheet.store.busy && !sheet.store.problem && !list.count
        }
        ListView {
            id: list
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 8
            clip: true
            enabled: !backend.assistant.busy && !backend.meeting.assistant.busy
            boundsBehavior: Flickable.StopAtBounds
            model: backend.assistant.providers.filter(item => !item.enabled && !item.installed && !item.source)
                .map(item => ({id: item.id, name: item.name, version: "", detail: "", source: "", binary: false, builtIn: item}))
                .concat(sheet.store.items).filter(item => !sheet.query || [item.name, item.id, item.detail]
                .some(value => value.toLocaleLowerCase().includes(sheet.query)))
            ScrollBar.vertical: PanelScrollBar {}
            delegate: SettingsGroup {
                id: provider
                required property var modelData
                width: list.width - 10
                SettingRow {
                    label: provider.modelData.name
                    logo: provider.modelData.builtIn ? provider.modelData.id : ""
                    detail: provider.modelData.builtIn?.runnable === false ? qsTr("Not installed")
                        : [provider.modelData.version, provider.modelData.source].filter(Boolean).join(" · ")
                    ActionButton {
                        visible: provider.modelData.builtIn?.runnable !== false
                        enabled: !sheet.store.busy || !provider.modelData.version
                        text: provider.modelData.binary ? qsTr("Download") : qsTr("Add")
                        onClicked: {
                            if (provider.modelData.builtIn) {
                                sheet.close()
                                sheet.consent.item = provider.modelData.builtIn
                                sheet.consent.open()
                            } else if (provider.modelData.binary) {
                                confirm.item = provider.modelData
                                confirm.open()
                            } else {
                                sheet.store.add(provider.modelData.id)
                            }
                        }
                    }
                }
                InlineText {
                    Layout.leftMargin: 14
                    Layout.rightMargin: 14
                    Layout.bottomMargin: 12
                    maximumLineCount: 3
                    elide: Text.ElideRight
                    text: provider.modelData.detail
                    visible: !!text
                }
            }
        }
    }
    ConfirmDialog {
        id: confirm
        property var item: ({})
        title: qsTr("Download %1?").arg(item.name || "")
        body: qsTr("Download version %1 from %2. The provider stays off until you enable it.").arg(item.version || "").arg(item.source || "")
        acceptLabel: qsTr("Download")
        onAccepted: sheet.store.add(item.id)
    }
}
