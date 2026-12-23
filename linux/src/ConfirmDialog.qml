import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Templates as T

T.Popup {
    id: prompt
    parent: Overlay.overlay
    anchors.centerIn: parent
    modal: true
    focus: true
    width: Math.min(410, parent ? parent.width - 32 : 410)
    implicitHeight: contentItem.implicitHeight + 2 * padding
    padding: 20
    property string title
    property string body
    property string acceptLabel
    signal accepted()
    background: PopupBackground { floatsOnDesktop: !prompt.dim }
    Overlay.modal: Rectangle { color: "#66000000" }
    contentItem: ColumnLayout {
        LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 12
        Heading { text: prompt.title; font.pixelSize: theme.textSize + 3; maximumLineCount: 3; elide: Text.ElideRight }
        PanelScroll {
            id: scroll
            visible: !!prompt.body
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(description.implicitHeight, Math.max(90, (prompt.parent?.height || 600) - 245))
            InlineText { id: description; width: scroll.availableWidth - 8; text: prompt.body }
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            Layout.topMargin: 8
            ActionButton { id: cancel; text: qsTr("Cancel"); onClicked: prompt.close() }
            ActionButton {
                text: prompt.acceptLabel
                primary: true
                onClicked: {
                    prompt.close()
                    prompt.accepted()
                }
            }
        }
    }
    onOpened: {
        if (scroll.contentItem instanceof Flickable)
            (scroll.contentItem as Flickable).contentY = 0
        cancel.forceActiveFocus()
    }
}
