import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: page
    required property Window overlay
    signal setupProviders()
    readonly property var prefs: backend.preferences
    readonly property var agent: backend.assistant
    readonly property var router: backend.router
    readonly property var store: router.store
    readonly property var log: backend.routingLog
    readonly property var providers: agent.providers.filter(item => item.enabled)
    readonly property var enabledAgents: providers.map(item => ({value: item.id, label: item.name}))
    readonly property bool automatic: !prefs.values.assistant && providers.length > 1
    readonly property string primaryId: prefs.values.assistant ||
        (enabledAgents.some(item => item.value === prefs.values.preferredAssistant) ? prefs.values.preferredAssistant : enabledAgents[0]?.value || "")
    spacing: 10

    Heading { text: qsTr("Requests") }
    SettingsGroup {
        SettingRow {
            label: qsTr("Provider")
            symbol: "providers"
            ProviderPicker {
                id: providerPicker
                visible: choices.length > 0
            }
            ActionButton {
                visible: !providerPicker.choices.length
                text: qsTr("Set Up Providers")
                onClicked: page.setupProviders()
            }
        }
        SettingRule { visible: preferred.visible }
        SettingRow {
            id: preferred
            visible: page.automatic
            label: qsTr("Try First")
            symbol: "list"
            SettingsPicker {
                Accessible.name: parent.label
                selection: page.prefs.values.preferredAssistant || page.enabledAgents[0]?.value || ""
                model: page.enabledAgents
                onActivated: page.prefs.setValue("preferredAssistant", currentValue)
            }
        }
        ProviderOptions { spec: page.automatic ? null : page.providers.find(item => item.id === page.primaryId) }
    }
    InlineText {
        visible: page.automatic
        text: qsTr("If a provider fails, Automatic can share your request, profile, documents and earlier work with another enabled provider.")
    }
    Heading { visible: page.automatic; text: qsTr("Default Models") }
    Repeater {
        model: page.automatic ? page.providers : []
        SettingsGroup {
            id: defaults
            required property var modelData
            SettingRow {
                label: defaults.modelData.name
                logo: defaults.modelData.id
                detail: defaults.modelData.connecting ? qsTr("Connecting…")
                    : defaults.modelData.id === page.primaryId ? qsTr("Preferred")
                    : defaults.modelData.active ? qsTr("Active") : qsTr("Fallback")
                ActionButton {
                    visible: !!defaults.modelData.error
                    enabled: !page.agent.busy
                    text: qsTr("Check")
                    onClicked: page.agent.check(defaults.modelData.id)
                }
            }
            ProviderOptions { spec: defaults.modelData }
        }
    }
    SettingsGroup {
        SettingRow {
            label: qsTr("Fast Local Actions")
            symbol: "bolt"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.localRouting
                onToggled: page.prefs.setValue("localRouting", checked)
            }
        }
        SettingRule { visible: decision.visible }
        SettingRow {
            id: decision
            visible: (page.prefs.values.localRouting && (page.store.supported || page.router.custom)) || page.store.installing
            label: page.router.custom ? qsTr("Local Decision Model") : "d1-2B"
            symbol: "chip"
            detail: page.store.installing ? Qt.locale().toString(Math.round(page.store.progress * 100)) + "%"
                : page.router.status === "unavailable" ? qsTr("Model unavailable. Using local rules.")
                : page.router.status === "loading" ? qsTr("Loading…")
                : page.router.status === "ready" ? qsTr("Ready") : "1.1 GB"
            ActionButton {
                visible: page.router.status === "unavailable"
                text: qsTr("Retry")
                onClicked: page.router.configure()
            }
            ActionButton {
                visible: !page.router.custom || page.store.installing
                text: page.store.installing ? qsTr("Cancel") : page.store.installed ? qsTr("Remove") : qsTr("Install")
                onClicked: page.store.installing ? page.store.cancel() : decisionConfirm.open()
            }
        }
        SettingRule { visible: logging.visible }
        SettingRow {
            id: logging
            visible: page.prefs.values.localRouting
            label: qsTr("Log Routing Decisions")
            detail: qsTr("Save typed and spoken requests locally, including ignored speech.")
            symbol: "log"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.routingLog && enabled
                enabled: !page.prefs.values.privateMode
                onToggled: page.prefs.setValue("routingLog", checked)
            }
        }
        SettingRule { visible: audio.visible }
        SettingRow {
            id: audio
            visible: logging.visible && page.prefs.values.routingLog && !page.prefs.values.privateMode
            label: qsTr("Save Voice Recordings")
            detail: qsTr("Keep the last 500 clips, including overheard speech.")
            symbol: "assistant"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.routingAudio
                onToggled: page.prefs.setValue("routingAudio", checked)
            }
        }
        SettingRule { visible: page.log.saved }
        SettingRow {
            visible: page.log.saved
            label: qsTr("Saved Routing Logs")
            symbol: "knowledge"
            ActionButton { text: qsTr("Delete All"); onClicked: deleteLogs.open() }
        }
    }
    InlineText { text: page.log.problem; visible: !!text }
    ConfirmDialog {
        id: deleteLogs
        title: qsTr("Delete routing logs?")
        body: qsTr("This permanently deletes all routing decisions and their voice recordings.")
        acceptLabel: qsTr("Delete All")
        onAccepted: page.log.erase()
    }
    InlineText { text: page.store.problem; visible: !!text }
    ConfirmDialog {
        id: decisionConfirm
        title: page.store.installed ? qsTr("Remove %1?").arg("d1-2B") : qsTr("Install %1?").arg("d1-2B")
        body: page.store.installed ? qsTr("This deletes Hexpert’s local copy.") : qsTr("Download d1-2B and llama.cpp (1.1 GB) for local routing.")
        acceptLabel: page.store.installed ? qsTr("Remove") : qsTr("Install")
        onAccepted: page.store.installed ? page.store.remove() : page.store.install()
    }
    Heading { text: qsTr("Overlay") }
    SettingsGroup {
        SettingRow {
            label: qsTr("Show Overlay")
            symbol: "visible"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.overlay.visible
                onToggled: {
                    if (!checked)
                        backend.cancel()
                    page.overlay.visible = checked
                }
            }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Position")
            symbol: "monitor"
            SettingsPicker {
                Accessible.name: parent.label
                selection: page.prefs.position
                model: [
                    {value: "topLeft", label: qsTr("Top Left")},
                    {value: "topCenter", label: qsTr("Top Center")},
                    {value: "topRight", label: qsTr("Top Right")},
                    {value: "bottomLeft", label: qsTr("Bottom Left")},
                    {value: "bottomCenter", label: qsTr("Bottom Center")},
                    {value: "bottomRight", label: qsTr("Bottom Right")}
                ]
                onActivated: page.prefs.position = currentValue
            }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Show on All Workspaces")
            symbol: "workspaces"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.allSpaces
                onToggled: page.prefs.setValue("allSpaces", checked)
            }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Private Mode")
            symbol: "lock"
            detail: qsTr("Hide replies and History. Stop recording and skip saving new requests.")
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.privateMode
                onToggled: page.prefs.setValue("privateMode", checked)
            }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Hide from screen sharing")
            detail: page.prefs.values.hideFromSharing
                ? (backend.desktop.captureExclusion ? qsTr("Direct display recordings can still show Hexpert.")
                    : qsTr("Hyprland masks windows in black. Direct display recordings can still show Hexpert."))
                : ""
            symbol: "hide"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.hideFromSharing
                onToggled: page.prefs.setValue("hideFromSharing", checked)
            }
        }
    }
    Heading { text: qsTr("Keyboard Shortcuts") }
    SettingsGroup {
        SettingRow {
            label: qsTr("Global Shortcuts")
            symbol: "keyboard"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.shortcutsEnabled
                onToggled: page.prefs.setValue("shortcutsEnabled", checked)
            }
        }
        ColumnLayout {
            visible: page.prefs.values.shortcutsEnabled
            Layout.fillWidth: true
            spacing: 0
            SettingRule {}
            ShortcutRow { label: qsTr("Talk to Hexpert"); action: "talkKey" }
            SettingRule {}
            ShortcutRow { label: qsTr("Dictate"); action: "dictationKey" }
            SettingRule {}
            ShortcutRow { label: qsTr("Toggle Overlay"); action: "overlayKey" }
            SettingRule {}
            SettingRow {
                label: qsTr("Voice Shortcuts")
                SettingsPicker {
                    Accessible.name: parent.label
                    model: [{value: "toggle", label: qsTr("Press to Toggle")}, {value: "hold", label: qsTr("Hold to Talk")}]
                    selection: page.prefs.values.talkMode
                    onActivated: page.prefs.setValue("talkMode", currentValue)
                }
            }
            SettingRule {}
            SettingRow {
                label: qsTr("Stop Request")
                Label { text: "Esc  Esc" }
            }
            SettingRule {}
            SettingRow {
                label: ""
                ActionButton { text: qsTr("Restore Defaults"); onClicked: backend.desktop.restore() }
            }
        }
    }
    InlineText { text: backend.desktop.problem; visible: !!text }
    Heading { text: qsTr("General") }
    SettingsGroup {
        SettingRow {
            label: qsTr("Open at Login")
            symbol: "power"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.openAtLogin
                onToggled: page.prefs.setValue("openAtLogin", checked)
            }
        }
    }
    Heading { text: qsTr("Profile") }
    SettingsGroup {
        SettingRow {
            label: qsTr("Name")
            symbol: "person"
            PanelField {
                Layout.preferredWidth: Math.min(248, page.width * 0.55)
                Accessible.name: parent.label
                maximumLength: 200
                id: nameField
                function load() { if (!activeFocus) text = page.prefs.values.name ?? "" }
                Component.onCompleted: load()
                onEditingFinished: if (page.prefs.values.name !== text) page.prefs.setValue("name", text)
                Connections {
                    target: page.prefs
                    function onChanged() { nameField.load() }
                }
            }
        }
    }
    Heading { id: about; text: qsTr("About You") }
    SettingEditor { field: "about"; title: about.text }
}
