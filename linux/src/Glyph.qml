import QtQuick
import QtQuick.Shapes

Item {
    id: glyph
    required property string symbol
    property color ink: theme.foreground
    implicitWidth: Math.max(18, Math.round(theme.textSize * 1.5))
    implicitHeight: implicitWidth

    function circle(x, y, r) {
        return "M" + (x - r) + " " + y + "a" + r + " " + r + " 0 1 0 " + (2 * r) + " 0a" + r + " " + r + " 0 1 0 " + (-2 * r) + " 0"
    }

    readonly property string outline: {
        const round = theme.radius > 0
        switch (symbol) {
        case "settings": return "M10 2.5h4l.65 2.45 2.1 1.22 2.46-.64 2 3.46-1.8 1.83v2.36l1.8 1.83-2 3.46-2.46-.64-2.1 1.22L14 21.5h-4l-.65-2.45-2.1-1.22-2.46.64-2-3.46 1.8-1.83v-2.36L2.79 8.99l2-3.46 2.46.64 2.1-1.22Z" + circle(12, 12, 3.3)
        case "power": return "M12 2.5v9M7 5.7a8.5 8.5 0 1 0 10 0"
        case "send": return "M12 20V4M5 11l7-7 7 7"
        case "picker": return "M6.5 9l5.5-5.5L17.5 9 M6.5 15l5.5 5.5 5.5-5.5"
        case "more": return circle(5, 12, 0.8) + circle(12, 12, 0.8) + circle(19, 12, 0.8)
        case "question": return "M4 4h16v13H11l-4 4v-4H4z M9.5 8.7q.3-2 2.5-2 2.5 0 2.5 2 0 1.3-1.4 2-1 .5-1 1.5 M12.1 14.4v.2"
        case "down": return "M6 9l6 6 6-6"
        case "stop": return "M7 7h10v10H7z"
        case "close": return "M6 6l12 12M18 6L6 18"
        case "back": return "M15 5l-7 7 7 7"
        case "pause": return "M9 5v14M15 5v14"
        case "warning": return "M12 3L2 20h20Z M12 9v5 M12 17v.2"
        case "check": return "M5 12l5 5 9-10"
        case "chevron": return "M9 5l7 7-7 7"
        case "note": return "M9 18h6 M10 21h4 M12 3a6 6 0 0 0-4 10.5V15h8v-1.5A6 6 0 0 0 12 3Z"
        case "wave": return "M4 10v4M8 7v10M12 4v16M16 8v8M20 11v2"
        case "providers": return circle(12, 5, 2.5) + circle(5, 18, 2.5) + circle(19, 18, 2.5) + "M10.8 7.2L6.2 15.8M13.2 7.2l4.6 8.6M7.5 18h9"
        case "knowledge": return round ? "M3 8Q3 6 5 6H10L12 8H19Q21 8 21 10V17Q21 19 19 19H5Q3 19 3 17Z" : "M3 6h7l2 2h9v11H3z"
        case "meetings": return (round ? "M5 6H13Q15 6 15 8V16Q15 18 13 18H5Q3 18 3 16V8Q3 6 5 6Z" : "M3 6h12v12H3z") + "M15 10l6-3v10l-6-3"
        case "presets": return (round ? "M8 3H14L18 7V19Q18 21 16 21H8Q6 21 6 19V5Q6 3 8 3ZM14 3v4h4" : "M6 3h8l4 4v14H6zM14 3v4h4") + "M9 12h6M9 16h6"
        case "history": return circle(12, 12, 9) + "M12 7v5l3 2"
        case "search": return circle(10, 10, 7) + "M15 15l6 6"
        case "list": return "M4 6h16M4 12h16M4 18h16"
        case "chat": return "M4 4h16v12H9l-5 4V4 M8 8h8 M8 12h5"
        case "bolt": return "M13 2 4 14h7l-1 8 10-13h-8z"
        case "chip": return "M5 5h14v14H5z M9 9h6v6H9z M9 2v3 M15 2v3 M9 19v3 M15 19v3 M2 9h3 M2 15h3 M19 9h3 M19 15h3"
        case "log": return "M3 4h18v16H3z M6 8h1 M10 8h8 M6 12h1 M10 12h8 M6 16h1 M10 16h8"
        case "visible": return "M2 12Q12 -4 22 12Q12 28 2 12 M15 12a3 3 0 1 1-6 0 3 3 0 1 1 6 0"
        case "monitor": return (round ? "M5 4h14q2 0 2 2v10q0 2-2 2H5q-2 0-2-2V6q0-2 2-2z" : "M3 4h18v14H3z") + "M9 21h6 M12 18v3"
        case "lock": return "M5 10h14v11H5z M8 10V7a4 4 0 0 1 8 0v3 M12 14v3"
        case "hide": return "M3 3l18 18 M3 8l-1 4q5 8 13 6 M8 6q9-3 14 6l-3 4"
        case "keyboard": return "M2 5h20v14H2z M6 9h1 M11 9h1 M16 9h1 M7 14h10"
        case "workspaces": return "M6 8V5a2 2 0 0 1 2-2h11a2 2 0 0 1 2 2v9a2 2 0 0 1-2 2h-2 M5 8h10a2 2 0 0 1 2 2v9a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-9a2 2 0 0 1 2-2Z"
        case "person": return "M16 8a4 4 0 1 1-8 0 4 4 0 1 1 8 0 M4 21v-1a8 6 0 0 1 16 0v1"
        case "speech": return "M9 5a3 3 0 0 1 6 0v7a3 3 0 0 1-6 0z M5 11v1a7 7 0 0 0 14 0v-1 M12 19v3 M9 22h6"
        case "language": return "M21 12a9 9 0 1 1-18 0 9 9 0 1 1 18 0 M3 12h18 M12 3q-8 9 0 18q8-9 0-18"
        case "sparkle": return "M10 4q1 7 8 8-7 1-8 8-1-7-8-8 7-1 8-8Z M19 3v4 M17 5h4"
        case "pointer": return "M5 3l14 8-6 2-2 6Z M13.5 13.5l5 5"
        case "memory": return "M12 5.5a3 3 0 0 0-5.8.6A3.8 3.8 0 0 0 4 12a3.8 3.8 0 0 0 2.6 6A3 3 0 0 0 12 18.5Z M12 5.5a3 3 0 0 1 5.8.6A3.8 3.8 0 0 1 20 12a3.8 3.8 0 0 1-2.6 6A3 3 0 0 1 12 18.5Z M8 10.5q2 0 2 2 M16 10.5q-2 0-2 2"
        case "annotate": return "M4 20l1.2-4.4L16.5 4.3a1.8 1.8 0 0 1 2.6 0l.6.6a1.8 1.8 0 0 1 0 2.6L8.4 18.8Z M14.5 6.5l3 3 M12.5 20.5h8"
        case "trash": return "M4 6h16 M9 6V3.5h6V6 M6 6l1 14.5h10L18 6 M10 10v6.5 M14 10v6.5"
        case "labs": return "M9 3h6 M10 3v6L4.5 18.5a1.7 1.7 0 0 0 1.5 2.5h12a1.7 1.7 0 0 0 1.5-2.5L14 9V3 M7.5 14.5h9"
        default: return ""
        }
    }

    Shape {
        anchors.fill: parent
        Component.onCompleted: if ("preferredRendererType" in this) preferredRendererType = Shape.CurveRenderer
        ShapePath {
            scale: Qt.size(glyph.width / 24, glyph.height / 24)
            strokeWidth: 1.6
            strokeColor: glyph.ink
            capStyle: theme.radius > 0 ? ShapePath.RoundCap : ShapePath.SquareCap
            joinStyle: theme.radius > 0 ? ShapePath.RoundJoin : ShapePath.MiterJoin
            fillColor: glyph.symbol === "stop" ? glyph.ink : "transparent"
            PathSvg { path: glyph.outline }
        }
    }
}
