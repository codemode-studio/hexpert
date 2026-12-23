import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T

T.TextArea {
    id: editor
    required property string field
    required property string title
    Accessible.name: title
    Layout.fillWidth: true
    Layout.minimumHeight: 88
    implicitHeight: contentHeight + topPadding + bottomPadding
    padding: 12
    color: theme.foreground
    selectionColor: theme.accent
    selectedTextColor: theme.accentForeground
    font.pixelSize: theme.textSize
    textFormat: TextEdit.PlainText
    wrapMode: TextEdit.Wrap
    function load() {
        if (!activeFocus)
            text = backend.preferences.values[field] ?? ""
    }
    Component.onCompleted: load()
    onFieldChanged: load()
    Connections {
        target: backend.preferences
        function onChanged() { editor.load() }
    }
    function save() {
        if (field && text !== backend.preferences.values[field])
            backend.preferences.setValue(field, text)
    }
    onActiveFocusChanged: if (!activeFocus) save()
    background: Rectangle {
        radius: theme.radius
        color: theme.field
        border.color: editor.activeFocus ? theme.accent : Qt.alpha(theme.foreground, 0.14)
    }
}
