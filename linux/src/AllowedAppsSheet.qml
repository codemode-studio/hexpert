import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

SettingsSheet {
    id: sheet
    readonly property var prefs: backend.preferences
    readonly property var cu: prefs.values.computerUse || ({})
    readonly property var allowedIds: Array.isArray(cu.allowedApps) ? cu.allowedApps : []
    readonly property var applications: backend.actions && Array.isArray(backend.actions.applications)
        ? backend.actions.applications : []
    readonly property string query: search.text.trim().toLocaleLowerCase()
    readonly property var matches: {
        const items = applications.filter(item => {
            if (!item || !item.id)
                return false
            if (!query)
                return true
            return [item.name || "", item.id].some(text => text.toLocaleLowerCase().includes(query))
        })
        return items.slice().sort((a, b) => {
            if (Boolean(a.running) !== Boolean(b.running))
                return a.running ? -1 : 1
            return (a.name || a.id).localeCompare(b.name || b.id)
        })
    }
    property bool saveFailed: false

    function toggleApp(id) {
        const next = allowedIds.includes(id)
            ? allowedIds.filter(item => item !== id)
            : allowedIds.concat([id])
        saveFailed = !prefs.setValue("computerUse", {allowedApps: next})
    }

    onAboutToShow: {
        search.clear()
        saveFailed = false
        backend.actions.refreshApplications()
    }
    onOpened: search.forceActiveFocus()
    onClosed: {
        search.clear()
        saveFailed = false
    }

    contentItem: ColumnLayout {
        spacing: 12
        LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        RowLayout {
            Heading { text: qsTr("Add Apps"); font.pixelSize: theme.textSize + 5 }
            ActionButton { id: done; text: qsTr("Done"); onClicked: sheet.close() }
        }
        PanelField {
            id: search
            Layout.fillWidth: true
            placeholderText: qsTr("Search apps")
        }
        InlineText {
            text: qsTr("Password managers, keyrings and authentication apps stay off limits.")
        }
        InlineText {
            visible: sheet.saveFailed
            text: qsTr("Could not update allowed apps.")
        }
        InlineText {
            visible: !list.count
            text: sheet.query ? qsTr("No results") : qsTr("No applications found.")
        }
        ListView {
            id: list
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 8
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: sheet.matches
            ScrollBar.vertical: PanelScrollBar {}
            delegate: SettingsGroup {
                id: app
                required property var modelData
                readonly property bool included: sheet.allowedIds.includes(modelData.id)
                width: list.width - 10
                SettingRow {
                    label: app.modelData.name || app.modelData.id
                    detail: app.modelData.running
                        ? qsTr("Running") + " · " + app.modelData.id
                        : app.modelData.id
                    ActionButton {
                        text: app.included ? qsTr("Remove") : qsTr("Add")
                        enabled: app.included || sheet.allowedIds.length < 512
                        Accessible.name: (app.included ? qsTr("Remove %1") : qsTr("Add %1"))
                            .arg(app.modelData.name || app.modelData.id)
                        onClicked: sheet.toggleApp(app.modelData.id)
                    }
                }
            }
        }
    }
}
