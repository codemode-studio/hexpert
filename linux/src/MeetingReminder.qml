import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

IslandPanel {
    id: reminder
    property var calendar: backend.calendar
    readonly property var prefs: backend.preferences
    readonly property bool allowed: Boolean(prefs && prefs.values.meetingsEnabled && !prefs.values.privateMode)
    visible: Boolean(allowed && calendar && calendar.active)
    implicitWidth: widest
    implicitHeight: body.implicitHeight + 16
    LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true
    Accessible.role: Accessible.AlertMessage
    Accessible.name: reminder.calendar ? reminder.calendar.title : ""

    ColumnLayout {
        id: body
        anchors.fill: parent
        anchors.margins: 8
        anchors.leftMargin: 16
        spacing: 0
        RowLayout {
            Layout.fillWidth: true
            spacing: 7
            Glyph {
                symbol: "meetings"
                ink: Qt.alpha(theme.foreground, 0.76)
                implicitWidth: 16
            }
            Label {
                Layout.fillWidth: true
                text: [reminder.calendar?.startTime, reminder.calendar?.provider].filter(item => item).join(" · ")
                color: Qt.alpha(theme.foreground, 0.76)
                font.pixelSize: theme.textSize
                font.weight: Font.Medium
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideRight
            }
            IconButton {
                symbol: "close"
                text: qsTr("Dismiss")
                onClicked: reminder.calendar?.dismiss()
            }
        }
        Label {
            Layout.fillWidth: true
            Layout.topMargin: 2
            Layout.rightMargin: 8
            text: reminder.allowed && reminder.calendar?.active ? reminder.calendar.title : ""
            color: theme.foreground
            font.pixelSize: theme.textSize
            font.weight: Font.Medium
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
        }
        InlineText {
            Layout.topMargin: 6
            visible: !!text
            text: reminder.calendar?.problem ?? ""
            maximumLineCount: 2
            elide: Text.ElideRight
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            Layout.topMargin: 12
            spacing: 8
            IslandButton {
                text: qsTr("Join")
                onClicked: reminder.calendar?.join(false)
            }
            IslandButton {
                primary: true
                records: true
                text: qsTr("Record & Join")
                onClicked: reminder.calendar?.join(true)
            }
        }
    }
}
