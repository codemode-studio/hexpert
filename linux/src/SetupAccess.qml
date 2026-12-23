import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Templates as T

ColumnLayout {
    id: access
    signal openSettings(string page)
    readonly property var prefs: backend.preferences
    readonly property var computer: prefs.values.computerUse || ({})
    readonly property bool computerEnabled: Boolean(computer.enabled)
    readonly property string autonomy: computer.autonomy === "autonomous" ? "autonomous" : "supervised"
    readonly property string mode: !computerEnabled ? "off" : autonomy
    readonly property var allowedApps: Array.isArray(computer.allowedApps) ? computer.allowedApps : []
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
        Heading { text: qsTr("Computer Use") }
        ActionButton {
            subtle: true
            text: qsTr("Integrations")
            onClicked: access.openSettings("integrations")
        }
        ActionButton {
            subtle: true
            text: qsTr("Settings")
            onClicked: access.openSettings("computer")
        }
    }

    SettingsGroup {
        SettingRow {
            label: qsTr("Control Mode")
            symbol: "monitor"
            detail: access.mode === "off"
                ? qsTr("Let Hexpert control apps when asked.")
                : access.mode === "supervised"
                    ? qsTr("Asks before each action in allowed apps. Password fields and security apps stay off limits.")
                    : qsTr("Works across non-protected apps. Move the pointer or press Esc twice to stop.")
            Rectangle {
                implicitWidth: choices.implicitWidth + 4
                implicitHeight: choices.implicitHeight + 4
                radius: Math.min(8, theme.radius)
                color: Qt.alpha(theme.foreground, 0.06)
                border.color: Qt.alpha(theme.foreground, 0.14)
                RowLayout {
                    id: choices
                    anchors.centerIn: parent
                    spacing: 2
                    Repeater {
                        model: [
                            {value: "off", label: qsTr("Off")},
                            {value: "supervised", label: qsTr("Supervised")},
                            {value: "autonomous", label: qsTr("Autonomous")}
                        ]
                        T.Button {
                            id: segment
                            required property var modelData
                            checked: access.mode === modelData.value
                            text: modelData.label
                            hoverEnabled: true
                            leftPadding: 10
                            rightPadding: 10
                            topPadding: 5
                            bottomPadding: 5
                            implicitHeight: Math.max(28, implicitContentHeight + topPadding + bottomPadding)
                            implicitWidth: implicitContentWidth + leftPadding + rightPadding
                            Accessible.role: Accessible.RadioButton
                            Accessible.name: text
                            Accessible.checked: checked
                            onClicked: access.setMode(modelData.value)
                            contentItem: Label {
                                text: segment.text
                                color: segment.checked ? theme.accentForeground : theme.foreground
                                textFormat: Text.PlainText
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                font.pixelSize: theme.textSize
                                font.weight: Font.Medium
                            }
                            background: Rectangle {
                                radius: Math.min(6, theme.radius)
                                color: segment.checked ? theme.accent
                                    : Qt.alpha(theme.foreground, segment.down ? 0.16 : segment.hovered ? 0.1 : 0)
                                border.color: segment.visualFocus ? theme.accent : "transparent"
                            }
                            HoverHandler { cursorShape: Qt.PointingHandCursor }
                        }
                    }
                }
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
        text: qsTr("Could not update Computer Use settings.")
    }
    AllowedAppsSheet { id: appSheet }
    AutonomyConsent {
        id: autonomyConsent
        onAccepted: access.saveFailed = !access.prefs.setValue("computerUse", {enabled: true, autonomy: "autonomous"})
    }
}
