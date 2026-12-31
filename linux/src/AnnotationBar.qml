import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

IslandPanel {
    id: bar
    readonly property var annotator: backend.annotator
    width: widest
    height: 42
    LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true
    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 15
        anchors.rightMargin: 8
        spacing: 7
        Rectangle {
            visible: bar.annotator.recording
            implicitWidth: 7
            implicitHeight: 7
            radius: 3.5
            color: Qt.rgba(1, 0.41, 0.38, 1)
        }
        Label {
            visible: bar.annotator.recording
            text: bar.annotator.duration
            textFormat: Text.PlainText
            color: Qt.alpha(theme.foreground, 0.76)
            font.pixelSize: theme.textSize
            font.weight: Font.Medium
        }
        Label {
            Layout.fillWidth: true
            text: bar.annotator.writing ? qsTr("Writing notes…") : bar.annotator.unseen ? qsTr("Can’t capture this window.") : bar.annotator.heard || qsTr("Hold Alt and drag to draw.")
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignLeft
            elide: Text.ElideRight
            color: theme.foreground
            font.pixelSize: theme.textSize
        }
        IslandButton {
            compact: true
            visible: bar.annotator.recording
            text: qsTr("Stop")
            onClicked: backend.toggleAnnotation()
        }
    }
}
