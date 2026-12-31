import QtQuick
import QtQuick.Controls
import QtQuick.Effects
import QtQuick.Window
import QtQuick.Layouts
import QtQuick.Templates as T

T.ComboBox {
    id: picker
    required property string selection
    property string placement: "auto"
    property real popupGap: 4
    property bool plain: false
    property string emptyLabel: qsTr("Unavailable")
    readonly property real windowHeight: Window.height
    readonly property color outline: Qt.alpha(theme.foreground, 0.15)
    readonly property real widestChoice: model.reduce((widest, item) => Math.max(widest, metrics.advanceWidth(item.label)), 0)
    implicitWidth: plain ? Math.ceil(implicitContentWidth) + leftPadding + rightPadding : 248
    Layout.preferredWidth: plain ? Math.min(180, implicitWidth) : Math.min(268, (Window.width - 276) * 0.55)
    Layout.maximumWidth: Layout.preferredWidth
    implicitHeight: Math.max(32, theme.textSize + 16)
    opacity: enabled ? 1 : 0.55
    hoverEnabled: true
    textRole: "label"
    valueRole: "value"
    currentIndex: model.findIndex(item => item.value === selection)
    leftPadding: mirrored ? 30 : 10
    rightPadding: mirrored ? 10 : 30
    font.pixelSize: theme.textSize
    FontMetrics { id: metrics; font: picker.font }

    background: Rectangle {
        visible: !picker.plain || picker.hovered || picker.down || picker.visualFocus
        radius: Math.min(theme.radius, picker.plain ? 13 : 7)
        color: picker.hovered || picker.down ? Qt.alpha(theme.foreground, 0.16) : theme.field
        border.color: picker.visualFocus || picker.down ? theme.accent : picker.outline
    }
    indicator: Glyph {
        symbol: picker.plain ? "down" : "picker"
        ink: Qt.alpha(theme.foreground, 0.8)
        width: 16
        height: 16
        x: picker.plain ? (picker.mirrored ? picker.width - label.implicitWidth - picker.rightPadding - width - 5
            : Math.min(picker.width - width - 7, picker.leftPadding + label.implicitWidth + 5)) : picker.mirrored ? 7 : picker.width - width - 7
        anchors.verticalCenter: parent.verticalCenter
    }
    contentItem: Label {
        id: label
        text: picker.currentIndex < 0 ? picker.emptyLabel : picker.displayText
        color: theme.foreground
        textFormat: Text.PlainText
        elide: Text.ElideMiddle
        verticalAlignment: Text.AlignVCenter
    }
    delegate: T.ItemDelegate {
        id: choice
        required property int index
        required property var modelData
        readonly property string title: modelData.recommended ? qsTr("%1 (Recommended)").arg(modelData.label) : modelData.label
        width: list.width
        implicitHeight: Math.max(34, implicitContentHeight + 14)
        highlighted: picker.highlightedIndex === index
        hoverEnabled: true
        leftPadding: picker.mirrored ? 28 : 10
        rightPadding: picker.mirrored ? 10 : 28
        Accessible.name: title
        Accessible.selected: picker.currentIndex === index
        contentItem: Label {
            text: choice.title
            textFormat: Text.PlainText
            font.pixelSize: theme.textSize
            wrapMode: Text.Wrap
            verticalAlignment: Text.AlignVCenter
            color: theme.foreground
        }
        background: Rectangle {
            radius: Math.min(theme.radius, 6)
            color: choice.highlighted || choice.hovered ? Qt.alpha(theme.accent, 0.18) : "transparent"
            Glyph {
                symbol: "check"
                ink: theme.accent
                visible: choice.index === picker.currentIndex
                width: 16
                height: 16
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
            }
        }
    }

    popup: T.Popup {
        id: menu
        property real topSpace: 0
        readonly property real bottomSpace: picker.windowHeight - topSpace - picker.height - 28
        readonly property bool above: picker.placement === "above" || (picker.placement === "auto"
            && bottomSpace < Math.min(210, list.contentHeight + 10) && topSpace > bottomSpace)
        onAboutToShow: topSpace = picker.mapToItem(null, 0, 0).y - 14
        y: above ? -height - picker.popupGap : picker.height + picker.popupGap
        width: picker.plain ? Math.max(picker.width, Math.min(268, Math.ceil(picker.widestChoice) + 38 + 2 * padding)) : picker.width
        height: Math.min(list.contentHeight + 2 * padding, picker.placement === "auto"
            ? Math.min(300, Math.max(48, above ? topSpace : bottomSpace)) : 220)
        margins: 10
        padding: 5
        background: PopupBackground {
            floatsOnDesktop: picker.placement !== "auto"
            radius: Math.min(12, theme.radius)
            border.color: theme.borderWidth > 0 ? theme.border : Qt.alpha(theme.foreground, 0.23)
            border.width: Math.max(1, theme.borderWidth)
            layer.enabled: menu.visible
            layer.effect: MultiEffect {
                shadowEnabled: true
                shadowColor: "#66000000"
                shadowVerticalOffset: 4
                shadowBlur: 0.45
            }
        }
        contentItem: ListView {
            id: list
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            LayoutMirroring.enabled: picker.mirrored
            LayoutMirroring.childrenInherit: true
            model: menu.visible ? picker.delegateModel : null
            currentIndex: picker.highlightedIndex
            highlightMoveDuration: 0
            ScrollBar.vertical: PanelScrollBar {}
        }
    }
}
