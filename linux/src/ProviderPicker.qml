import QtQuick

SettingsPicker {
    id: picker
    readonly property var choices: backend.assistant.providers.filter(item => item.enabled || item.installed && item.runnable)
    readonly property bool confirming: consent.visible
    readonly property bool hasProvider: choices.some(item => item.enabled)
    enabled: !backend.assistant.busy && !backend.meeting.assistant.busy
    Accessible.name: qsTr("Provider")
    selection: backend.preferences.values.assistant
    emptyLabel: hasProvider ? qsTr("Unavailable") : qsTr("Choose Provider")
    model: (hasProvider ? [{value: "", label: qsTr("Automatic")}] : []).concat(choices.map(item => ({
        value: item.id, label: item.enabled ? item.name : qsTr("Enable %1…").arg(item.name)
    })))
    onActivated: {
        const provider = choices.find(item => item.id === currentValue)
        if (provider && !provider.enabled) {
            currentIndex = Qt.binding(() => model.findIndex(item => item.value === selection))
            consent.item = provider
            consent.open()
        } else {
            backend.preferences.setValue("assistant", currentValue)
        }
    }
    onVisibleChanged: if (!visible) {
        popup.close()
        consent.close()
    }
    onEnabledChanged: if (!enabled) consent.close()
    ProviderConsent {
        id: consent
        select: true
        dim: picker.placement === "auto"
    }
}
