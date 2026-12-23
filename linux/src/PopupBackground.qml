import QtQuick
import QtQuick.Controls
import QtQuick.Effects

GlassPanel {
    id: panel
    property bool floatsOnDesktop: false
    color: floatsOnDesktop ? theme.panelBackground : Qt.alpha(theme.background, 1)
    border.width: Math.max(1, theme.borderWidth)
    Loader {
        anchors.fill: parent
        anchors.margins: panel.border.width
        active: visible && !panel.floatsOnDesktop && theme.panelBackground.a < 1
            && panel.ApplicationWindow.contentItem && GraphicsInfo.api !== GraphicsInfo.Software
        sourceComponent: Item {
            ShaderEffectSource {
                id: scene
                visible: false
                sourceItem: panel.ApplicationWindow.contentItem
                sourceRect: panel.mapToItem(sourceItem, 0, 0, panel.width, panel.height)
                live: false
            }
            Rectangle {
                id: shape
                visible: false
                anchors.fill: parent
                radius: panel.radius
                layer.enabled: true
            }
            MultiEffect {
                anchors.fill: parent
                source: scene
                opacity: 1 - theme.panelBackground.a
                autoPaddingEnabled: false
                blurEnabled: true
                blur: 0.7
                maskEnabled: true
                maskSource: shape
            }
        }
    }
}
