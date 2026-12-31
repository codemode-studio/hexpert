import QtQuick
import QtQuick.Controls.Material

// A reply that stays beside the newest one.
Window {
    id: window
    required property string replyId
    property bool shown: false
    property bool placed: false
    signal dismiss()
    signal drawn()
    onFrameSwapped: if (visible) drawn()
    title: "Hexpert"
    transientParent: null
    color: "transparent"
    flags: Qt.FramelessWindowHint | Qt.Window
    visible: placed && shown
    width: Math.max(1, card.implicitWidth) + card.x
    height: Math.max(1, card.implicitHeight) + card.y
    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.foreground: theme.foreground
    Material.background: theme.panelBackground
    Component.onCompleted: {
        backend.placement.addReply(window)
        placed = true
    }

    ReplyCard {
        id: card
        x: 8
        y: 8
        kept: true
        agent: QtObject {
            property var cards: [backend.assistant.reply(window.replyId)]
            property bool busy: false
            property int queuedCount: 0
            signal requested()
        }
    }
    HoverHandler { id: over }
    CloseCorner { shown: over.hovered; onClicked: window.dismiss() }
}
