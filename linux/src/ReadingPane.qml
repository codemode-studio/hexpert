import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Templates as T

Rectangle {
    id: pane
    required property string text
    property bool live: false
    Layout.fillWidth: true
    implicitHeight: Math.min(view.contentHeight, live ? 240 : 340)
    color: theme.field
    radius: theme.radius
    Flickable {
        id: view
        anchors.fill: parent
        clip: true
        contentHeight: body.implicitHeight
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        property bool follow: true
        onContentYChanged: if (moving || bar.pressed) follow = atYEnd
        onContentHeightChanged: {
            if (pane.live && follow)
                contentY = Math.max(0, contentHeight - pane.implicitHeight)
            else
                returnToBounds()
        }
        ScrollBar.vertical: PanelScrollBar { id: bar }
        T.TextArea {
            id: body
            width: view.width
            implicitHeight: contentHeight + topPadding + bottomPadding
            font.pixelSize: theme.textSize
            text: pane.text
            textFormat: TextEdit.PlainText
            wrapMode: TextEdit.Wrap
            readOnly: true
            selectByMouse: true
            color: theme.foreground
            selectionColor: theme.accent
            selectedTextColor: theme.accentForeground
            padding: 12
        }
    }
}
