import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: page
    required property Window overlay
    readonly property var prefs: backend.preferences
    spacing: 10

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
    SettingsGroup {
        Layout.topMargin: 8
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
    Heading { text: qsTr("Bubble") }
    SettingsGroup {
        SettingRow {
            label: qsTr("Show Bubble")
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
        ShortcutRow { label: qsTr("Show or Hide"); action: "overlayKey"; symbol: "keyboard" }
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
    }
    ShortcutProblem {}
    Heading { text: qsTr("Privacy") }
    SettingsGroup {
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
}
