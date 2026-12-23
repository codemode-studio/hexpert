import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Templates as T

ColumnLayout {
    id: page
    readonly property string selectedId: presetPicker.selection
    readonly property var selectedPreset: presetPicker.selected
    readonly property string selectedName: selectedPreset ? presetPicker.currentText : ""
    property bool showPreset: false
    spacing: 10

    onSelectedIdChanged: {
        showPreset = false
        previewScroll.contentY = 0
    }
    onShowPresetChanged: if (showPreset) previewScroll.contentY = 0

    SettingsGroup {
        SettingRow {
            label: qsTr("Preset")
            symbol: "presets"
            detail: page.selectedPreset
                ? String(page.selectedPreset.summary || "")
                : (page.selectedId ? "" : qsTr("Only your own instructions"))
            PresetPicker { id: presetPicker }
        }
        SettingRule { visible: Boolean(page.selectedPreset) }
        SettingRow {
            id: previewRow
            visible: Boolean(page.selectedPreset)
            label: page.selectedName
                ? qsTr("%1 Instructions").arg(page.selectedName)
                : qsTr("Preset Instructions")
            ActionButton {
                id: togglePreview
                text: page.showPreset ? qsTr("Hide") : qsTr("Show")
                Accessible.name: page.selectedName
                    ? (page.showPreset
                        ? qsTr("Hide %1 Instructions").arg(page.selectedName)
                        : qsTr("Show %1 Instructions").arg(page.selectedName))
                    : text
                Accessible.checkable: true
                Accessible.checked: page.showPreset
                onClicked: page.showPreset = !page.showPreset
            }
        }
        Rectangle {
            id: previewFrame
            visible: Boolean(page.selectedPreset) && page.showPreset
            Layout.fillWidth: true
            Layout.leftMargin: 14
            Layout.rightMargin: 14
            Layout.bottomMargin: 12
            implicitHeight: Math.min(Math.max(72, previewBody.implicitHeight), 280)
            color: theme.field
            radius: Math.min(theme.radius, 8)
            border.color: previewBody.activeFocus ? theme.accent : Qt.alpha(theme.foreground, 0.12)
            border.width: 1

            Flickable {
                id: previewScroll
                anchors.fill: parent
                anchors.margins: 1
                clip: true
                contentWidth: width
                contentHeight: previewBody.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                flickableDirection: Flickable.VerticalFlick
                ScrollBar.vertical: PanelScrollBar {}

                function scrollBy(delta) {
                    const maxY = Math.max(0, contentHeight - height)
                    contentY = Math.max(0, Math.min(maxY, contentY + delta))
                }

                T.TextArea {
                    id: previewBody
                    width: previewScroll.width
                    implicitHeight: contentHeight + topPadding + bottomPadding
                    topPadding: 12
                    bottomPadding: 12
                    leftPadding: LayoutMirroring.enabled ? 18 : 12
                    rightPadding: LayoutMirroring.enabled ? 12 : 18
                    font.pixelSize: theme.textSize
                    text: page.selectedPreset ? String(page.selectedPreset.instructions || "") : ""
                    textFormat: TextEdit.PlainText
                    wrapMode: Text.Wrap
                    readOnly: true
                    selectByMouse: true
                    selectByKeyboard: true
                    activeFocusOnTab: true
                    color: Qt.alpha(theme.foreground, 0.88)
                    selectionColor: theme.accent
                    selectedTextColor: theme.accentForeground
                    Accessible.name: previewRow.label
                    Keys.onUpPressed: event => {
                        if (!(event.modifiers & Qt.ShiftModifier)) {
                            previewScroll.scrollBy(-40)
                            event.accepted = true
                        }
                    }
                    Keys.onDownPressed: event => {
                        if (!(event.modifiers & Qt.ShiftModifier)) {
                            previewScroll.scrollBy(40)
                            event.accepted = true
                        }
                    }
                    Keys.onPressed: event => {
                        if (event.key === Qt.Key_PageUp) {
                            previewScroll.scrollBy(-Math.max(40, previewScroll.height - 32))
                            event.accepted = true
                        } else if (event.key === Qt.Key_PageDown) {
                            previewScroll.scrollBy(Math.max(40, previewScroll.height - 32))
                            event.accepted = true
                        } else if (event.key === Qt.Key_Home && (event.modifiers & Qt.ControlModifier)) {
                            previewScroll.contentY = 0
                            event.accepted = true
                        } else if (event.key === Qt.Key_End && (event.modifiers & Qt.ControlModifier)) {
                            previewScroll.contentY = Math.max(0, previewScroll.contentHeight - previewScroll.height)
                            event.accepted = true
                        }
                    }
                }
            }
        }
    }

    Heading { id: instructions; text: qsTr("Your Instructions") }
    SettingEditor { field: "instructions"; title: instructions.text; Layout.minimumHeight: 150 }
}
