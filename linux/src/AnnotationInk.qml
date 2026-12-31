import QtQuick
import QtQuick.Shapes

// Covers the screen to outline what the pointer rests on and show what is drawn. Clicks pass through to the apps below.
Window {
    id: ink
    title: "Hexpert"
    transientParent: null
    flags: Qt.FramelessWindowHint | Qt.Window | Qt.WindowDoesNotAcceptFocus | Qt.WindowTransparentForInput
    color: "transparent"
    readonly property color orange: Qt.rgba(1, 0.42, 0.1, 1)
    readonly property point origin: Qt.point(ink.screen?.virtualX ?? 0, ink.screen?.virtualY ?? 0)

    component Drawing: Shape {
        property alias points: line.path
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            strokeWidth: 4
            strokeColor: ink.orange
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathPolyline { id: line }
        }
    }
    Component {
        id: finished
        Drawing {
            id: drawing
            SequentialAnimation on opacity {
                PauseAnimation { duration: 2500 }
                NumberAnimation { to: 0; duration: 300 }
                ScriptAction { script: drawing.destroy() }
            }
        }
    }
    Connections {
        target: backend.annotator
        function onDrew(stroke) { finished.createObject(canvas, {points: stroke}) }
    }
    Item {
        id: canvas
        x: -ink.origin.x
        y: -ink.origin.y
        Rectangle {
            id: box
            readonly property rect target: backend.annotator.outline
            onTargetChanged: if (target.width > 0) {
                x = target.x - 4
                y = target.y - 4
                width = target.width + 8
                height = target.height + 8
            }
            color: "transparent"
            border.color: ink.orange
            border.width: 2.5
            radius: theme.radius > 0 ? 8 : 0
            opacity: target.width > 0 ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: 120 } }
        }
        Drawing { points: backend.annotator.stroke }
    }
}
