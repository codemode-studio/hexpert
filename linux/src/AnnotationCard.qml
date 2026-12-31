import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

IslandPanel {
    id: card
    readonly property var annotator: backend.annotator
    width: widest
    height: layout.implicitHeight + 16
    LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true

    ColumnLayout {
        id: layout
        anchors.fill: parent
        anchors.margins: 8
        spacing: 6
        RowLayout {
            Layout.leftMargin: 8
            Label {
                Layout.fillWidth: true
                text: qsTr("Annotation")
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignLeft
                color: Qt.alpha(theme.foreground, 0.76)
                font.pixelSize: theme.textSize
                font.weight: Font.Medium
            }
            IconButton {
                symbol: "close"
                text: qsTr("Close")
                onClicked: card.annotator.close()
            }
        }
        PanelScroll {
            id: scroll
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(rows.implicitHeight, Screen.height * 0.4)
            Column {
                id: rows
                width: scroll.availableWidth
                Repeater {
                    model: card.annotator.notes
                    AbstractButton {
                        id: row
                        required property int index
                        required property var modelData
                        width: rows.width
                        padding: 8
                        enabled: !!String(modelData.picture)
                        Accessible.name: (modelData.said + " " + modelData.subject).trim()
                        onClicked: card.annotator.openPicture(index)
                        background: Rectangle {
                            radius: theme.radius > 0 ? 10 : 0
                            color: Qt.alpha(theme.foreground, row.down ? 0.12 : row.hovered || row.visualFocus ? 0.07 : 0)
                        }
                        HoverHandler { cursorShape: Qt.PointingHandCursor }
                        contentItem: RowLayout {
                            spacing: 10
                            Rectangle {
                                visible: row.enabled
                                Layout.alignment: Qt.AlignTop
                                implicitWidth: 64
                                implicitHeight: 40
                                clip: true
                                color: Qt.alpha(theme.foreground, 0.1)
                                Image {
                                    anchors.fill: parent
                                    source: row.modelData.picture
                                    sourceSize.width: 128
                                    fillMode: Image.PreserveAspectCrop
                                    asynchronous: true
                                    cache: false
                                }
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2
                                Label {
                                    Layout.fillWidth: true
                                    visible: !!text
                                    text: row.modelData.said
                                    textFormat: Text.PlainText
                                    horizontalAlignment: Text.AlignLeft
                                    wrapMode: Text.Wrap
                                    maximumLineCount: 3
                                    elide: Text.ElideRight
                                    color: theme.foreground
                                    font.pixelSize: theme.textSize
                                }
                                Label {
                                    Layout.fillWidth: true
                                    visible: !!text
                                    text: row.modelData.subject
                                    textFormat: Text.PlainText
                                    horizontalAlignment: Text.AlignLeft
                                    wrapMode: Text.Wrap
                                    maximumLineCount: 2
                                    elide: Text.ElideRight
                                    color: Qt.alpha(theme.foreground, row.modelData.said ? 0.76 : 1)
                                    font.pixelSize: theme.textSize
                                }
                            }
                        }
                    }
                }
            }
        }
        RowLayout {
            spacing: 8
            IconButton {
                symbol: "trash"
                text: qsTr("Move to Trash")
                onClicked: card.annotator.discard()
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("Say “Send it to…”")
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignRight
                elide: Text.ElideRight
                color: Qt.alpha(theme.foreground, 0.76)
                font.pixelSize: theme.textSize
            }
            IslandButton {
                text: qsTr("Copy to Clipboard")
                primary: true
                onClicked: card.annotator.copy()
            }
        }
    }
}
