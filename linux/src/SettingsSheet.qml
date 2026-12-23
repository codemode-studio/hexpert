import QtQuick
import QtQuick.Controls
import QtQuick.Templates as T

T.Popup {
    parent: Overlay.overlay
    anchors.centerIn: parent
    modal: true
    focus: true
    width: Math.min(570, parent ? parent.width - 40 : 570)
    height: Math.min(530, parent ? parent.height - 40 : 530)
    padding: 18
    background: PopupBackground {}
    Overlay.modal: Rectangle { color: "#66000000" }
}
