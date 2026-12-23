import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

GlassPanel {
    id: prompt
    readonly property var actions: backend.actions
    readonly property string title: actions.reviewRequired ? qsTr("Private request") : actions.question
    implicitWidth: Math.min(394, Screen.width - 20)
    implicitHeight: body.implicitHeight + 28
    Accessible.role: Accessible.AlertMessage
    Accessible.name: title
    LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true

    ColumnLayout {
        id: body
        anchors.fill: parent
        anchors.margins: 14
        spacing: 9
        PanelScroll {
            id: scroll
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(question.implicitHeight, Screen.height * 0.30)
            Column {
                id: question
                width: scroll.availableWidth - 8
                spacing: 6
                Label {
                    text: prompt.title
                    textFormat: Text.PlainText
                    width: parent.width
                    wrapMode: Text.Wrap
                    font.pixelSize: theme.textSize + 1
                    font.weight: Font.DemiBold
                    color: theme.foreground
                }
                Label {
                    text: prompt.actions.detail
                    visible: !!text
                    textFormat: Text.PlainText
                    width: parent.width
                    wrapMode: Text.Wrap
                    font.pixelSize: theme.textSize
                    color: Qt.alpha(theme.foreground, 0.85)
                }
            }
        }
        Repeater {
            model: prompt.actions.choices
            ActionButton {
                required property string modelData
                Layout.fillWidth: true
                text: modelData
                onClicked: prompt.actions.answer(modelData)
            }
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            ActionButton {
                text: prompt.actions.needsAnswer ? qsTr("Cancel") : qsTr("Decline")
                onClicked: prompt.actions.decline()
            }
            ActionButton {
                text: prompt.actions.reviewRequired ? qsTr("Review")
                    : prompt.actions.needsAnswer ? qsTr("Type Answer") : prompt.actions.verb
                primary: true
                onClicked: {
                    if (prompt.actions.reviewRequired)
                        prompt.actions.review()
                    else if (prompt.actions.needsAnswer)
                        backend.edit(true)
                    else
                        prompt.actions.approve()
                }
            }
        }
    }
}
