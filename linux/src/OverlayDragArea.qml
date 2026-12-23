import QtQuick

MouseArea {
    id: drag
    property bool bubble: false
    property bool held: false
    property bool dragged: false
    property point origin
    anchors.fill: parent
    preventStealing: true
    cursorShape: dragged ? Qt.ClosedHandCursor : bubble ? Qt.PointingHandCursor : Qt.OpenHandCursor
    onPressed: mouse => {
        origin = mapToItem(null, mouse.x, mouse.y)
        held = false
        dragged = false
    }
    onPositionChanged: mouse => {
        if (held || !(pressedButtons & Qt.LeftButton)) return
        const point = mapToItem(null, mouse.x, mouse.y)
        if (!dragged) {
            if (Math.hypot(point.x - origin.x, point.y - origin.y) < Application.styleHints.startDragDistance) return
            dragged = true
            if (bubble)
                backend.placement.beginBubbleDrag(origin.x, origin.y)
            else
                backend.placement.beginReplyDrag(origin.x, origin.y)
        }
        backend.placement.updateDrag(point.x, point.y)
    }
    onReleased: {
        if (dragged) backend.placement.endDrag()
        if (held && backend.dictating && backend.listening) backend.dictate()
    }
    onCanceled: {
        if (dragged) backend.placement.cancelDrag()
        if (held && backend.dictating) backend.cancel()
    }
}
