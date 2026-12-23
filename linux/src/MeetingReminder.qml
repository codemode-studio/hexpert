import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

GlassPanel {
    id: reminder
    property var calendar: backend.calendar
    readonly property var prefs: backend.preferences
    readonly property bool allowed: Boolean(prefs && prefs.values.meetingsEnabled && !prefs.values.privateMode)
    visible: Boolean(allowed && calendar && calendar.active)
    implicitWidth: Screen.width > 0 ? Math.min(370, Math.max(240, Screen.width - 20)) : 370
    implicitHeight: body.implicitHeight + 24
    LayoutMirroring.enabled: typeof translator !== "undefined"
        && Qt.locale(translator.language).textDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true
    Accessible.role: Accessible.AlertMessage
    Accessible.name: reminder.calendar ? reminder.calendar.title : ""

    ColumnLayout {
        id: body
        anchors.fill: parent
        anchors.margins: 12
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 7
            Glyph {
                symbol: "meetings"
                ink: Qt.alpha(theme.foreground, 0.74)
                implicitWidth: Math.max(15, Math.round(theme.textSize * 1.15))
                implicitHeight: implicitWidth
            }
            Label {
                Layout.fillWidth: true
                text: {
                    const start = reminder.calendar ? reminder.calendar.startTime : ""
                    const provider = reminder.calendar ? reminder.calendar.provider : ""
                    return start && provider ? start + " · " + provider : (provider || start)
                }
                color: Qt.alpha(theme.foreground, 0.74)
                font.pixelSize: Math.max(12, theme.textSize - 1)
                font.weight: Font.Medium
                textFormat: Text.PlainText
                elide: Text.ElideRight
            }
            ActionButton {
                objectName: "dismissButton"
                text: qsTr("Dismiss")
                subtle: true
                onClicked: if (reminder.calendar) reminder.calendar.dismiss()
            }
        }

        Label {
            objectName: "titleLabel"
            Layout.fillWidth: true
            text: reminder.allowed && reminder.calendar && reminder.calendar.active ? reminder.calendar.title : ""
            color: theme.foreground
            font.pixelSize: theme.textSize + 1
            font.weight: Font.DemiBold
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
        }

        InlineText {
            objectName: "problemLabel"
            visible: Boolean(reminder.calendar && reminder.calendar.problem)
            text: reminder.calendar ? reminder.calendar.problem : ""
            maximumLineCount: 2
            elide: Text.ElideRight
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Item { Layout.fillWidth: true }
            ActionButton {
                objectName: "joinButton"
                text: qsTr("Join")
                onClicked: if (reminder.calendar) reminder.calendar.join(false)
            }
            ActionButton {
                objectName: "recordAndJoinButton"
                primary: true
                text: qsTr("Record & Join")
                onClicked: if (reminder.calendar) reminder.calendar.join(true)
            }
        }
    }
}
