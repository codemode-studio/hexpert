import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: page
    readonly property var prefs: backend.preferences
    readonly property var router: backend.router
    readonly property var store: router.store
    spacing: 10

    SettingsGroup {
        SettingRow {
            label: qsTr("Handle Simple Commands on This Computer")
            detail: qsTr("Opens and switches apps instantly, without a provider.")
            symbol: "bolt"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.localRouting
                onToggled: page.prefs.setValue("localRouting", checked)
            }
        }
        SettingRule { visible: model.visible }
        SettingRow {
            id: model
            visible: (page.prefs.values.localRouting && (page.store.supported || page.router.custom)) || page.store.installing
            label: qsTr("Local Model")
            symbol: "chip"
            detail: page.store.installing
                    ? qsTr("Downloading… %1%").arg(Qt.locale().toString(Math.round(page.store.progress * 100)))
                : page.router.status === "unavailable" ? qsTr("Model unavailable. Using local rules.")
                : page.router.status === "loading" ? qsTr("Loading…")
                : page.router.custom ? qsTr("Set in config.json")
                : page.store.installed ? "d1-2B" : "d1-2B · 1.1 GB"
            ActionButton {
                visible: page.router.status === "unavailable" && !page.store.installing
                text: qsTr("Try Again")
                onClicked: page.router.configure()
            }
            ActionButton {
                visible: !page.router.custom || page.store.installing
                text: page.store.installing ? qsTr("Cancel") : page.store.installed ? qsTr("Remove") : qsTr("Download")
                onClicked: page.store.installing ? page.store.cancel() : modelConfirm.open()
            }
        }
    }
    InlineText { text: page.store.problem; visible: !!text }
    ConfirmDialog {
        id: modelConfirm
        title: page.store.installed ? qsTr("Remove %1?").arg("d1-2B") : qsTr("Download %1?").arg("d1-2B")
        body: page.store.installed ? qsTr("This deletes Hexpert’s local copy.") : qsTr("Download d1-2B and llama.cpp (1.1 GB) for local routing.")
        acceptLabel: page.store.installed ? qsTr("Remove") : qsTr("Download")
        onAccepted: page.store.installed ? page.store.remove() : page.store.install()
    }
}
