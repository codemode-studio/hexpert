import QtQuick

MouseArea {
    id: drag
    property bool bubble: false
    property bool holds: false
    property bool held: false
    property bool dragged: false
    property point origin
    signal heldDown()
    anchors.fill: parent
    preventStealing: true
    cursorShape: dragged ? Qt.ClosedHandCursor : bubble ? Qt.PointingHandCursor : Qt.OpenHandCursor
    onPressed: mouse => {
        origin = mapToItem(null, mouse.x, mouse.y)
        held = false
        dragged = false
        if (holds && mouse.button === Qt.LeftButton)
            hold.restart()
    }
    onPositionChanged: mouse => {
        if (held || !(pressedButtons & Qt.LeftButton)) return
        const point = mapToItem(null, mouse.x, mouse.y)
        if (!dragged) {
            if (Math.hypot(point.x - origin.x, point.y - origin.y) < Application.styleHints.startDragDistance) return
            dragged = true
            hold.stop()
            if (bubble)
                backend.placement.beginBubbleDrag(origin.x, origin.y)
            else
                backend.placement.beginReplyDrag(origin.x, origin.y, drag.Window.window)
        }
        backend.placement.updateDrag(point.x, point.y)
    }
    onReleased: {
        hold.stop()
        release.stop()
        if (dragged) backend.placement.endDrag()
        if (held && backend.dictating && backend.listening) backend.dictate()
    }
    onCanceled: {
        hold.stop()
        release.stop()
        if (dragged) backend.placement.cancelDrag()
        if (held && backend.dictating) backend.cancel()
    }
    Timer { id: hold; interval: 320; onTriggered: release.start() }
    // After a stall this timer can run out before a release that already happened has been read.
    Timer { id: release; interval: 30; onTriggered: if (drag.pressed && !drag.dragged) drag.heldDown() }
}
