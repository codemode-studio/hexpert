import QtQuick
import QtQuick.Templates as T

T.ScrollBar {
    id: bar
    implicitWidth: 10
    padding: 3
    minimumSize: 0.08
    visible: policy !== T.ScrollBar.AlwaysOff && size < 1
    contentItem: Rectangle {
        implicitWidth: 4
        radius: 2
        color: Qt.alpha(theme.foreground, bar.pressed ? 0.6 : bar.hovered ? 0.45 : 0.28)
        opacity: bar.active || bar.policy === T.ScrollBar.AlwaysOn ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: 160 } }
    }
}
