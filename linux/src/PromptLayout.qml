import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The question and its buttons on one line when they fit, or the buttons underneath when they don't.
IslandPanel {
    id: prompt
    required property string text
    property string detail
    property string symbol
    property var buttons: []
    signal chosen(int index)

    readonly property real buttonsWidth: {
        let total = 0
        for (let i = 0; i < actions.count; ++i)
            total += (actions.itemAt(i)?.implicitWidth ?? 0) + (i ? 8 : 0)
        return total
    }
    readonly property real iconWidth: symbol ? 24 : 0
    readonly property bool inline: !detail && question.implicitWidth + iconWidth + buttonsWidth + 40 <= widest
    readonly property bool stacked: buttonsWidth + 16 > widest

    approval: true
    implicitWidth: widest
    implicitHeight: grid.implicitHeight + 16
    Accessible.role: Accessible.AlertMessage
    Accessible.name: text
    LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true

    GridLayout {
        id: grid
        anchors.fill: parent
        anchors.margins: 8
        columns: prompt.inline ? 2 : 1
        columnSpacing: 8
        rowSpacing: 8
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: prompt.inline ? 0 : 8
            spacing: 8
            Glyph {
                visible: !!prompt.symbol
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: 5
                symbol: prompt.symbol
                implicitWidth: 16
                ink: Qt.alpha(theme.foreground, 0.76)
            }
            PanelScroll {
                id: scroll
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(message.implicitHeight, Screen.height * 0.3)
                Column {
                    id: message
                    width: scroll.availableWidth
                    spacing: 6
                    topPadding: 5
                    bottomPadding: 5
                    Label {
                        id: question
                        width: parent.width
                        text: prompt.text
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        color: theme.foreground
                        font.pixelSize: theme.textSize
                        font.weight: Font.Medium
                    }
                    Label {
                        width: parent.width
                        visible: !!text
                        text: prompt.detail
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        color: Qt.alpha(theme.foreground, 0.76)
                        font.pixelSize: theme.textSize
                    }
                }
            }
        }
        GridLayout {
            Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
            columns: prompt.stacked ? 1 : Math.max(1, prompt.buttons.length)
            columnSpacing: 8
            rowSpacing: 6
            Repeater {
                id: actions
                model: prompt.buttons
                IslandButton {
                    required property int index
                    required property var modelData
                    Layout.alignment: Qt.AlignRight
                    Layout.maximumWidth: prompt.widest - 16
                    text: modelData.text
                    primary: !!modelData.primary
                    records: !!modelData.records
                    onClicked: prompt.chosen(index)
                }
            }
        }
    }
}
