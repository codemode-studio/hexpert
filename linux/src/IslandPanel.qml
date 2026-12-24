import QtQuick

GlassPanel {
    property bool approval: false
    readonly property real widest: Screen.width > 0 ? Math.min(420, Screen.width - 20) : 420
    radius: theme.radius > 0 ? Math.min(20, height / 2) : 0
    border.color: approval ? Qt.alpha(theme.warning, 0.8) : theme.border
    border.width: approval ? Math.max(1, theme.borderWidth) : theme.borderWidth
}
