import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: bar
    readonly property var session: backend.meeting
    readonly property string names: session.assistant.providers.filter(item => item.enabled).map(item => item.name).join(", ")
    readonly property bool automatic: backend.preferences.values.autoSuggest
    property bool confirming: false
    width: confirming ? review.implicitWidth : panel.implicitWidth
    height: confirming ? review.implicitHeight : panel.implicitHeight
    LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true

    onVisibleChanged: if (!visible) confirming = false
    onNamesChanged: confirming = false
    onAutomaticChanged: confirming = false
    Connections {
        target: bar.session
        function onChanged() { bar.confirming = false }
    }

    IslandPanel {
        id: panel
        visible: !bar.confirming
        implicitWidth: Math.max(widest, controls.implicitWidth + 23)
        implicitHeight: 42
        RowLayout {
            id: controls
            anchors.fill: parent
            anchors.leftMargin: 15
            anchors.rightMargin: 8
            spacing: 7
            Rectangle {
                visible: !bar.session.finishing
                implicitWidth: 7
                implicitHeight: 7
                radius: 3.5
                color: Qt.rgba(1, 0.41, 0.38, 1)
            }
            Label {
                Layout.fillWidth: true
                text: bar.session.following ? qsTr("Recording in Hex") : bar.session.recording
                    ? qsTr("Recording") + "  " + bar.session.duration : qsTr("Finishing…")
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignLeft
                color: Qt.alpha(theme.foreground, 0.76)
                font.pixelSize: theme.textSize
                font.weight: Font.Medium
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: backend.meetingRequested()
                }
            }
            IslandButton {
                compact: true
                visible: bar.session.assistant.available && !bar.session.finishing
                text: bar.session.sharing ? qsTr("Stop Sharing") : qsTr("Share Transcript")
                onClicked: {
                    if (bar.session.sharing)
                        bar.session.allowSharing(false)
                    else
                        bar.confirming = true
                }
            }
            IslandButton {
                compact: true
                visible: bar.session.sharing && !bar.session.finishing
                enabled: !!bar.session.transcript
                text: qsTr("Suggest")
                onClicked: bar.session.ask("suggest")
            }
            IslandButton {
                compact: true
                visible: bar.session.recording
                text: qsTr("Stop")
                onClicked: bar.session.stop()
            }
        }
    }
    PromptLayout {
        id: review
        visible: bar.confirming
        width: implicitWidth
        height: implicitHeight
        text: qsTr("Share this transcript?")
        detail: bar.automatic
            ? qsTr("%1 will receive this transcript for your questions and automatic suggestions.").arg(bar.names)
            : qsTr("%1 will receive this transcript when you ask a question.").arg(bar.names)
        buttons: [{text: qsTr("Cancel")}, {text: qsTr("Share Transcript"), primary: true}]
        onChosen: index => {
            if (index)
                bar.session.allowSharing(true)
            else
                bar.confirming = false
        }
    }
}
