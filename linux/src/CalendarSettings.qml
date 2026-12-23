import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: section
    readonly property var prefs: backend.preferences
    readonly property var calendar: backend.calendar
    readonly property var picker: backend.filePicker
    readonly property bool allowed: Boolean(prefs && prefs.values.meetingsEnabled && !prefs.values.privateMode)
    readonly property bool remindersEnabled: Boolean(prefs && prefs.values.meetingReminders)
    readonly property string selectedPath: prefs && prefs.values.calendarPath ? prefs.values.calendarPath : ""
    property bool picking: false
    property bool portalError: false
    property string selectionError: ""

    Layout.fillWidth: true
    visible: allowed
    spacing: 10

    function openPicker(folder) {
        if (!picker || !allowed)
            return
        portalError = false
        selectionError = ""
        picking = true
        picker.open(folder)
    }

    function cancelPicker() {
        if (!picking)
            return
        picking = false
        if (picker)
            picker.cancel()
    }

    function choose(urls) {
        portalError = false
        selectionError = ""
        const paths = prefs ? prefs.localPaths(urls) : []
        if (paths.length !== 1 || !calendar || !calendar.validPath(paths[0])) {
            selectionError = qsTr("Choose a local .ics file or folder.")
            return false
        }
        if (!prefs.setValue("calendarPath", paths[0])) {
            selectionError = qsTr("Could not save the calendar path.")
            return false
        }
        return true
    }

    onVisibleChanged: if (!visible) cancelPicker()
    onRemindersEnabledChanged: if (!remindersEnabled) cancelPicker()
    onSelectedPathChanged: selectionError = ""
    Component.onDestruction: cancelPicker()

    Connections {
        target: section.picker
        function onSelected(urls) {
            if (!section.picking)
                return
            section.picking = false
            section.choose(urls)
        }
        function onFailed() {
            if (!section.picking)
                return
            section.picking = false
            section.portalError = true
        }
    }

    SettingsGroup {
        SettingRow {
            label: qsTr("Remind me 1 minute before video calls")
            symbol: "history"
            detail: qsTr("Reads only the local .ics file or folder you choose. Never starts recording automatically.")
            SettingSwitch {
                objectName: "calendarRemindersSwitch"
                Accessible.name: parent.label
                enabled: section.allowed
                checked: section.remindersEnabled
                onToggled: {
                    section.portalError = false
                    section.selectionError = ""
                    section.prefs.setValue("meetingReminders", checked)
                }
            }
        }
        SettingRule { visible: section.remindersEnabled }
        SettingRow {
            visible: section.remindersEnabled
            label: qsTr("Local Calendar")
            detail: section.selectedPath ? section.selectedPath : qsTr("No .ics file or folder selected.")
            ActionButton {
                objectName: "chooseFileButton"
                text: qsTr("Choose File")
                onClicked: section.openPicker(false)
            }
            ActionButton {
                objectName: "chooseFolderButton"
                text: qsTr("Choose Folder")
                onClicked: section.openPicker(true)
            }
            ActionButton {
                objectName: "clearCalendarButton"
                visible: !!section.selectedPath
                text: qsTr("Clear")
                onClicked: {
                    section.portalError = false
                    section.selectionError = ""
                    section.prefs.setValue("calendarPath", "")
                }
            }
        }
    }

    InlineText {
        objectName: "portalErrorLabel"
        visible: section.remindersEnabled && section.portalError
        text: qsTr("The desktop file chooser is unavailable. Drop an .ics file or folder here.")
    }

    InlineText {
        objectName: "selectionErrorLabel"
        visible: section.remindersEnabled && !!section.selectionError
        text: section.selectionError
    }

    InlineText {
        objectName: "calendarProblemLabel"
        visible: section.remindersEnabled && !section.selectionError && Boolean(section.calendar && section.calendar.problem)
        text: section.calendar ? section.calendar.problem : ""
    }

    Rectangle {
        visible: section.remindersEnabled
        Layout.fillWidth: true
        implicitHeight: Math.max(54, dropLabel.implicitHeight + 24)
        color: drop.containsDrag ? Qt.alpha(theme.accent, 0.12) : "transparent"
        radius: theme.radius
        border.color: drop.containsDrag ? theme.accent : Qt.alpha(theme.foreground, 0.24)
        InlineText {
            id: dropLabel
            anchors.centerIn: parent
            width: parent.width - 16
            horizontalAlignment: Text.AlignHCenter
            text: qsTr("Drop an .ics file or folder")
        }
        DropArea {
            id: drop
            anchors.fill: parent
            keys: ["text/uri-list"]
            onDropped: event => {
                if (section.choose(event.urls))
                    event.accept(Qt.CopyAction)
            }
        }
    }
}
