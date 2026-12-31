import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: page
    readonly property var prefs: backend.preferences
    readonly property var session: backend.meeting
    readonly property var log: backend.routingLog
    spacing: 10

    SettingsGroup {
        SettingRow {
            label: qsTr("Annotations")
            detail: qsTr("Notes what you say and point at on the screen, with pictures. Hold Alt and drag to draw.")
            symbol: "annotate"
            SettingSwitch {
                Accessible.name: parent.label
                enabled: !page.prefs.values.privateMode
                checked: page.prefs.values.annotations
                onToggled: page.prefs.setValue("annotations", checked)
            }
        }
        SettingRule { visible: shortcut.visible }
        ShortcutRow {
            id: shortcut
            visible: page.prefs.values.annotations
            label: qsTr("Start or Stop Annotation")
            symbol: "keyboard"
            action: "annotationKey"
        }
        SettingRule { visible: kept.visible }
        SettingRow {
            id: kept
            visible: backend.annotator.saved
            label: qsTr("Saved Annotations")
            symbol: "knowledge"
            ActionButton { text: qsTr("Open Folder"); onClicked: backend.annotator.openFolder() }
            ActionButton {
                text: qsTr("Move All to Trash")
                enabled: !backend.annotator.recording && !backend.annotator.writing
                onClicked: backend.annotator.discard(true)
            }
        }
    }
    SettingsGroup {
        visible: page.prefs.hexAppInstalled || page.prefs.values.followHexMeetings
        SettingRow {
            label: qsTr("Follow Recordings in the Hex App")
            symbol: "meetings"
            detail: page.session.followProblem
            SettingSwitch {
                Accessible.name: parent.label
                enabled: page.prefs.values.meetingsEnabled && !page.prefs.values.privateMode
                    && (!page.session.active || page.session.following)
                checked: page.prefs.values.followHexMeetings
                onToggled: page.prefs.setValue("followHexMeetings", checked)
            }
        }
    }
    SettingsGroup {
        SettingRow {
            label: qsTr("Log Routing Decisions")
            detail: qsTr("Records what Hexpert hears, including speech it ignores, on this computer only.")
            symbol: "log"
            SettingSwitch {
                Accessible.name: parent.label
                enabled: page.prefs.values.localRouting && !page.prefs.values.privateMode
                checked: page.prefs.values.routingLog && enabled
                onToggled: page.prefs.setValue("routingLog", checked)
            }
        }
        SettingRule { visible: audio.visible }
        SettingRow {
            id: audio
            visible: page.prefs.values.localRouting && page.prefs.values.routingLog && !page.prefs.values.privateMode
            label: qsTr("Save Voice Recordings")
            detail: qsTr("Keeps the last 500 clips, including overheard speech, on this computer only.")
            symbol: "wave"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.routingAudio
                onToggled: page.prefs.setValue("routingAudio", checked)
            }
        }
        SettingRule { visible: page.log.saved }
        SettingRow {
            visible: page.log.saved
            label: qsTr("Saved Logs")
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
}
