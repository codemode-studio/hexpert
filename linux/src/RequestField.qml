import QtQuick
import QtQuick.Controls
import QtQuick.Templates as T

Rectangle {
    id: field
    required property string prompt
    property bool canSend: true
    property alias text: request.text
    signal submitted(string text)
    signal editRequested()
    property bool editing: true
    function focusInput() { request.forceActiveFocus() }

    implicitHeight: Math.max(34, theme.textSize + 16)
    radius: theme.radius
    color: request.activeFocus ? theme.focus : theme.field
    border.color: request.activeFocus ? theme.focusBorder : "transparent"

    T.TextField {
        id: request
        property bool waitingForReturn: false
        anchors.left: parent.left
        anchors.leftMargin: 12
        anchors.right: send.left
        anchors.rightMargin: 6
        anchors.verticalCenter: parent.verticalCenter
        height: parent.height
        enabled: field.editing
        color: theme.foreground
        selectionColor: theme.accent
        selectedTextColor: theme.accentForeground
        verticalAlignment: TextInput.AlignVCenter
        clip: true
        maximumLength: 1024
        font.pixelSize: theme.textSize
        Accessible.name: field.prompt
        Label {
            anchors.fill: parent
            anchors.leftMargin: 2
            verticalAlignment: Text.AlignVCenter
            visible: !request.text.length && !request.preeditText.length
            text: field.prompt
            font: request.font
            elide: Text.ElideRight
            color: Qt.alpha(theme.foreground, 0.76)
        }
        readonly property bool live: visible && enabled
        onLiveChanged: {
            if (live)
                forceActiveFocus()
            else
                clear()
        }
        onActiveFocusChanged: if (!activeFocus) waitingForReturn = false
        Keys.onPressed: event => {
            if (inputMethodComposing || (event.key !== Qt.Key_Return && event.key !== Qt.Key_Enter))
                return
            event.accepted = true
            if (!event.isAutoRepeat)
                waitingForReturn = send.enabled
        }
        Keys.onReleased: event => {
            if (!waitingForReturn || event.isAutoRepeat || (event.key !== Qt.Key_Return && event.key !== Qt.Key_Enter))
                return
            event.accepted = true
            waitingForReturn = false
            if (send.enabled)
                field.submitted(text)
        }
        onAccepted: if (send.enabled) field.submitted(text)
    }
    MouseArea {
        anchors.fill: parent
        visible: !field.editing
        cursorShape: Qt.IBeamCursor
        Accessible.role: Accessible.Button
        Accessible.name: field.prompt
        Accessible.onPressAction: field.editRequested()
        onClicked: field.editRequested()
    }
    IconButton {
        id: send
        anchors.right: parent.right
        anchors.rightMargin: 4
        anchors.verticalCenter: parent.verticalCenter
        text: qsTr("Send")
        opacity: 1
        enabled: field.editing && request.text.trim().length > 0 && field.canSend
        onClicked: field.submitted(request.text)
        background: Rectangle {
            radius: width / 2
            color: send.enabled ? theme.accent : Qt.alpha(theme.foreground, 0.23)
            opacity: send.down ? 0.7 : 1
        }
        contentItem: Glyph {
            symbol: "send"
            ink: send.enabled ? theme.accentForeground : Qt.alpha(theme.background, 1)
        }
    }
}
