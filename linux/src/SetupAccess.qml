import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: access
    signal openSettings(string page)
    readonly property var prefs: backend.preferences
    readonly property var computer: prefs.values.computerUse || ({})
    readonly property bool computerEnabled: Boolean(computer.enabled)
    readonly property string autonomy: computer.autonomy === "autonomous" ? "autonomous" : "supervised"
    readonly property string mode: !computerEnabled ? "off" : autonomy
    readonly property var allowedApps: computer.allowedApps || []
    readonly property bool popupOpen: appSheet.visible || autonomyConsent.visible
    property bool saveFailed: false

    Layout.fillWidth: true
    spacing: 10

    function closePopups() {
        appSheet.close()
        autonomyConsent.close()
    }

    function setMode(next) {
        if (next === mode)
            return
        if (next === "autonomous")
            autonomyConsent.open()
        else
            saveFailed = !prefs.setValue("computerUse", next === "off"
                ? {enabled: false} : {enabled: true, autonomy: "supervised"})
    }

    RowLayout {
        Layout.fillWidth: true
        Heading { text: qsTr("App Control") }
        ActionButton {
            subtle: true
            text: qsTr("Settings")
            onClicked: access.openSettings("control")
        }
    }

    SettingsGroup {
        SettingRow {
            label: qsTr("Let Hexpert Use Your Apps")
            symbol: "pointer"
            detail: access.mode === "off"
                ? ""
                : access.mode === "supervised"
                    ? qsTr("Asks before each action in allowed apps. Password fields and security apps stay off limits.")
                    : qsTr("Works across non-protected apps. Move the pointer or press Esc twice to stop.")
            SegmentedPicker {
                Accessible.name: parent.label
                selection: access.mode
                model: [
                    {value: "off", label: qsTr("Off")},
                    {value: "supervised", label: qsTr("Ask First")},
                    {value: "autonomous", label: qsTr("Hands-Free")}
                ]
                onPicked: value => access.setMode(value)
            }
        }
        SettingRule { visible: access.mode === "supervised" }
        SettingRow {
            visible: access.mode === "supervised"
            label: qsTr("Allowed Apps")
            symbol: "list"
            detail: access.allowedApps.length === 0 ? qsTr("No apps selected.")
                : access.allowedApps.length === 1 ? qsTr("1 app allowed")
                : qsTr("%1 apps allowed").arg(access.allowedApps.length)
            ActionButton {
                text: qsTr("Choose Apps")
                onClicked: appSheet.open()
            }
        }
    }

    InlineText {
        visible: access.saveFailed
        text: qsTr("Could not save this change.")
    }
    AllowedAppsSheet { id: appSheet }
    AutonomyConsent {
        id: autonomyConsent
        onAccepted: access.saveFailed = !access.prefs.setValue("computerUse", {enabled: true, autonomy: "autonomous"})
    }
}
