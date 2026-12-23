import QtQuick

ConfirmDialog {
    title: qsTr("Let Hexpert work hands-free?")
    body: qsTr("Hexpert can read and control apps without asking before each action. Password fields and security apps stay off limits. Move the pointer or press Esc twice to stop.")
    acceptLabel: qsTr("Turn On Hands-Free")
}
