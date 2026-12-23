import QtQuick
import QtQuick.Templates as T

T.ScrollView {
    id: scroll
    contentWidth: availableWidth
    clip: true
    T.ScrollBar.vertical: PanelScrollBar {
        parent: scroll
        x: scroll.mirrored ? 0 : scroll.width - width
        height: scroll.height
    }
    Component.onCompleted: (contentItem as Flickable).boundsBehavior = Flickable.StopAtBounds
}
