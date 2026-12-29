import QtQuick
import QtQuick.Layouts

Repeater {
    id: options
    required property var spec
    model: spec?.options || []
    ColumnLayout {
        id: option
        required property var modelData
        required property int index
        Layout.fillWidth: true
        spacing: 0
        SettingRule { visible: option.index > 0 }
        SettingRow {
            label: option.modelData.category === "model" ? qsTr("Model") : option.modelData.name
            SettingsPicker {
                Accessible.name: parent.label
                enabled: !backend.assistant.busy && !backend.meeting.assistant.busy
                selection: option.modelData.current
                model: option.modelData.choices
                onActivated: backend.assistant.selectOption(options.spec.id, option.modelData.id, currentValue)
            }
        }
    }
}
