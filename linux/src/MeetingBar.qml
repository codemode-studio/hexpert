import QtQuick
import QtQuick.Layouts

GlassPanel {
    id: bar
    readonly property var session: backend.meeting
    readonly property string names: session.assistant.providers.filter(item => item.enabled).map(item => item.name).join(", ")
    readonly property bool automatic: backend.preferences.values.autoSuggest
    property bool confirming: false
    width: Math.min(Screen.width - 20, confirming ? 370 : controls.implicitWidth + 20)
    height: (confirming ? review.implicitHeight + 28 : controls.implicitHeight + 16)
    LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true

    onVisibleChanged: if (!visible) confirming = false
    onNamesChanged: confirming = false
    onAutomaticChanged: confirming = false
    Connections {
        target: bar.session
        function onChanged() { bar.confirming = false }
    }

    RowLayout {
        id: controls
        visible: !bar.confirming
        anchors.fill: parent
        anchors.margins: 8
        Rectangle {
            implicitWidth: 9
            implicitHeight: 9
            radius: 5
            color: theme.accent
        }
        ActionButton {
            text: bar.session.following ? qsTr("Recording in Hex") : bar.session.recording
                ? qsTr("Recording Meeting") + "  " + bar.session.duration : qsTr("Finishing…")
            subtle: true
            onClicked: backend.meetingRequested()
        }
        ActionButton {
            visible: bar.session.assistant.available && !bar.session.finishing
            text: bar.session.sharing ? qsTr("Stop Sharing") : qsTr("Share Transcript")
            onClicked: {
                if (bar.session.sharing)
                    bar.session.allowSharing(false)
                else
                    bar.confirming = true
            }
        }
        ActionButton {
            visible: bar.session.sharing && !bar.session.finishing
            enabled: !!bar.session.transcript
            text: qsTr("Suggest")
            onClicked: bar.session.ask("suggest")
        }
        ActionButton {
            visible: bar.session.recording
            text: qsTr("Stop")
            onClicked: bar.session.stop()
        }
    }
    ColumnLayout {
        id: review
        visible: bar.confirming
        anchors.fill: parent
        anchors.margins: 14
        spacing: 10
        Heading { text: qsTr("Share this transcript?") }
        InlineText {
            text: bar.automatic
                ? qsTr("%1 will receive this transcript for your questions and automatic suggestions.").arg(bar.names)
                : qsTr("%1 will receive this transcript when you ask a question.").arg(bar.names)
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            ActionButton { text: qsTr("Cancel"); onClicked: bar.confirming = false }
            ActionButton {
                primary: true
                text: qsTr("Share Transcript")
                onClicked: if (bar.confirming) bar.session.allowSharing(true)
            }
        }
    }
}
