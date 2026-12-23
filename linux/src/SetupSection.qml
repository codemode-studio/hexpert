import QtQuick
import QtQuick.Layouts

SettingsGroup {
    id: section
    required property string page
    signal chooseCalendar(bool folder)
    readonly property var prefs: backend.preferences
    readonly property var store: prefs.modelStore
    readonly property var needs: status.missing(page)
    readonly property var downloads: store.available.filter(item => !item.managed)
    readonly property bool stacked: width < 480
    visible: needs.length > 0
    SetupStatus { id: status }
    Repeater {
        model: section.needs
        ColumnLayout {
            id: entry
            required property string modelData
            required property int index
            readonly property bool speech: modelData === "speechModel"
            readonly property bool choosing: speech && !section.store.installing && section.prefs.models.length > 0
            readonly property bool downloadable: speech && !section.store.installing && !choosing && section.downloads.length > 0
            Layout.fillWidth: true
            spacing: 0
            SettingRule { visible: entry.index > 0 }
            GridLayout {
                Layout.fillWidth: true
                columns: section.stacked ? 1 : 2
                rowSpacing: 0
                columnSpacing: 0
                SettingRow {
                    label: status.title(entry.modelData)
                    symbol: status.symbol(entry.modelData)
                    tint: theme.warning
                    detail: [status.reason(entry.modelData), entry.downloadable ? download.selected?.size : ""].filter(Boolean).join(" ")
                }
                RowLayout {
                    visible: entry.modelData !== "provider"
                    Layout.leftMargin: section.stacked ? 14 : 0
                    Layout.rightMargin: 14
                    Layout.bottomMargin: section.stacked ? 12 : 0
                    spacing: 10
                    SettingsPicker {
                        visible: entry.choosing
                        Layout.preferredWidth: section.stacked ? 260 : 200
                        Accessible.name: status.title(entry.modelData)
                        selection: section.prefs.speechModel
                        emptyLabel: qsTr("Select a model")
                        model: section.prefs.models
                        onActivated: section.prefs.speechModel = currentValue
                    }
                    SettingsPicker {
                        id: download
                        visible: entry.downloadable
                        Layout.preferredWidth: section.stacked ? 260 : 200
                        Accessible.name: status.title(entry.modelData)
                        selection: section.downloads[0]?.id || ""
                        model: section.downloads.map(item => ({value: item.id, label: item.name}))
                        readonly property var selected: section.downloads[currentIndex]
                    }
                    ActionButton {
                        visible: entry.downloadable
                        primary: true
                        text: qsTr("Download")
                        onClicked: section.store.install(download.currentValue)
                    }
                    ActionButton {
                        visible: entry.speech && !!section.store.installing
                        text: qsTr("Cancel")
                        onClicked: section.store.cancel()
                    }
                    ActionButton {
                        visible: ["hex", "microphone", "accessibility"].includes(entry.modelData)
                            || entry.speech && !section.store.installing && !entry.choosing && !entry.downloadable
                        text: qsTr("Check Again")
                        onClicked: backend.setup.refresh()
                    }
                    ActionButton {
                        visible: entry.modelData === "stopKey"
                        text: qsTr("Try Again")
                        onClicked: backend.desktop.configure(true)
                    }
                    ActionButton {
                        visible: entry.modelData === "calendar"
                        primary: true
                        text: qsTr("Choose File")
                        onClicked: section.chooseCalendar(false)
                    }
                    ActionButton {
                        visible: entry.modelData === "calendar"
                        text: qsTr("Choose Folder")
                        onClicked: section.chooseCalendar(true)
                    }
                }
            }
        }
    }
}
