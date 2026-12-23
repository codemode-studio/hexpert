import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T

T.AbstractButton {
    id: disclosure
    required property string label
    property string symbol: ""
    property string logo: ""
    property string detail: ""
    property bool expanded: false
    Layout.fillWidth: true
    implicitHeight: Math.max(51, implicitContentHeight)
    leftPadding: 14
    rightPadding: leftPadding
    hoverEnabled: true
    Accessible.name: label
    Accessible.description: detail
    Accessible.expanded: expanded
    contentItem: SettingRow {
        label: disclosure.label
        symbol: disclosure.symbol
        logo: disclosure.logo
        detail: disclosure.detail
        Glyph {
            symbol: "chevron"
            implicitWidth: 15
            rotation: disclosure.expanded ? 90 : disclosure.mirrored ? 180 : 0
        }
    }
    background: Rectangle {
        radius: theme.radius
        color: Qt.alpha(theme.foreground, disclosure.hovered || disclosure.visualFocus ? 0.07 : 0)
    }
    HoverHandler { cursorShape: Qt.PointingHandCursor }
}
