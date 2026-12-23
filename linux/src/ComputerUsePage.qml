import QtQuick
import QtQuick.Layouts
import QtQuick.Window

ColumnLayout {
    id: page
    readonly property var prefs: backend.preferences
    readonly property var agent: backend.assistant
    readonly property var cu: prefs.values.computerUse || ({})
    readonly property bool cuEnabled: Boolean(cu.enabled)
    readonly property bool autonomous: cu.autonomy === "autonomous"
    readonly property bool allowInteraction: cu.allowInteraction !== false
    readonly property bool showCursor: cu.showCursor !== false
    readonly property bool hideFromSharing: Boolean(prefs.values.hideFromSharing)
    readonly property var allowedApps: Array.isArray(cu.allowedApps) ? cu.allowedApps : []
    readonly property var applications: backend.actions && Array.isArray(backend.actions.applications)
        ? backend.actions.applications : []
    readonly property var enabledProviders: agent.providers.filter(item => item.enabled)
    readonly property var activeProvider: enabledProviders.find(item => item.active)
    readonly property var providerOptions: activeProvider?.options || []
    readonly property var modelOption: providerOptions.find(opt => opt.category === "model")
    readonly property var selectedOptions: activeProvider?.desktopOptions?.length ? activeProvider.desktopOptions : providerOptions
    readonly property var effortOption: selectedOptions.find(opt =>
        ["thought_level", "reasoning_effort", "effort"].includes(opt.category))
    readonly property var speedOption: selectedOptions.find(opt => opt.category === "speed")
    readonly property var allModels: modelOption
        ? (Array.isArray(modelOption.models) ? modelOption.models : (modelOption.choices || []))
        : []
    readonly property string selectedModel: {
        const saved = cu.model || ""
        if (!saved || !modelOption)
            return ""
        return allModels.some(item => item.value === saved) ? saved : ""
    }
    readonly property var modelChoices: {
        if (!modelOption)
            return []
        const visible = (modelOption.choices || []).slice()
        if (selectedModel && !visible.some(item => item.value === selectedModel)) {
            const preserved = allModels.find(item => item.value === selectedModel)
            if (preserved)
                visible.push({value: preserved.value, label: preserved.label})
        }
        return [{value: "", label: qsTr("Same as Assistant")}].concat(visible)
    }
    readonly property bool usesCustomModel: !modelOption || !!selectedModel
    readonly property string selectedEffort: {
        const saved = cu.effort || ""
        if (!saved || !effortOption)
            return ""
        return (effortOption.choices || []).some(item => item.value === saved) ? saved : ""
    }
    readonly property var effortChoices: effortOption
        ? [{value: "", label: qsTr("Default")}].concat(effortOption.choices || [])
        : []
    readonly property bool hasProviderOptions: Boolean(activeProvider && (modelOption || effortOption || speedOption))
    readonly property bool windowActive: Window.active
    property bool saveFailed: false
    spacing: 10

    function refreshApplications() {
        if (backend.actions && typeof backend.actions.refreshApplications === "function")
            backend.actions.refreshApplications()
    }

    function setComputerUse(patch) {
        const ok = prefs.setValue("computerUse", patch)
        saveFailed = !ok
        return ok
    }

    function removeAllowedApp(id) {
        setComputerUse({allowedApps: allowedApps.filter(item => item !== id)})
    }

    function appInfo(id) {
        return applications.find(item => item && item.id === id) || null
    }

    Component.onCompleted: if (visible) refreshApplications()
    onVisibleChanged: {
        if (visible) {
            refreshApplications()
        } else {
            appSheet.close()
            autonomousConfirm.close()
        }
    }
    onWindowActiveChanged: if (windowActive && visible) refreshApplications()

    Connections {
        target: page.prefs
        function onChanged() {
            page.saveFailed = false
            if (page.cuEnabled && page.autonomous)
                autonomousConfirm.close()
            if (page.autonomous)
                appSheet.close()
        }
    }

    SettingsGroup {
        SettingRow {
            label: qsTr("Enable Computer Use")
            symbol: "monitor"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.cuEnabled
                onToggled: {
                    if (checked && page.autonomous) {
                        checked = Qt.binding(() => page.cuEnabled)
                        autonomousConfirm.open()
                        return
                    }
                    if (!page.setComputerUse({enabled: checked}))
                        checked = Qt.binding(() => page.cuEnabled)
                }
            }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Control Mode")
            symbol: "bolt"
            SettingsPicker {
                id: autonomyPicker
                Accessible.name: parent.label
                enabled: page.cuEnabled
                selection: page.autonomous ? "autonomous" : "supervised"
                model: [
                    {value: "supervised", label: qsTr("Supervised")},
                    {value: "autonomous", label: qsTr("Autonomous (Hands-Free)")}
                ]
                onActivated: index => {
                    const mode = valueAt(index)
                    if (mode === "autonomous" && !page.autonomous)
                        autonomousConfirm.open()
                    else if (mode === "supervised" && page.autonomous)
                        page.setComputerUse({autonomy: mode})
                    currentIndex = Qt.binding(() => model.findIndex(item => item.value === selection))
                }
            }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Allow Interaction")
            symbol: "keyboard"
            SettingSwitch {
                Accessible.name: parent.label
                enabled: page.cuEnabled
                checked: page.allowInteraction
                onToggled: {
                    if (!page.setComputerUse({allowInteraction: checked}))
                        checked = Qt.binding(() => page.allowInteraction)
                }
            }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Show Assistant Cursor")
            symbol: "visible"
            detail: page.hideFromSharing ? qsTr("Unavailable while Hide from screen sharing is on.") : ""
            SettingSwitch {
                Accessible.name: parent.label
                enabled: page.cuEnabled && page.allowInteraction && !page.hideFromSharing
                checked: page.showCursor && !page.hideFromSharing
                onToggled: {
                    if (!page.setComputerUse({showCursor: checked}))
                        checked = Qt.binding(() => page.showCursor && !page.hideFromSharing)
                }
            }
        }
    }

    InlineText {
        text: page.autonomous
            ? (page.allowInteraction
                ? qsTr("Move the pointer or press Esc twice to stop at any time. Password fields and password managers stay off limits.")
                : qsTr("Reads non-protected apps only. Press Esc twice to stop at any time. Password fields and password managers stay off limits."))
            : (page.allowInteraction
                ? qsTr("Reads allowed apps and asks before each click, text entry, scroll or screenshot. Press Esc twice to stop at any time.")
                : qsTr("Reads allowed apps only. Asks before sharing a screenshot."))
    }

    InlineText { text: backend.desktop.problem; visible: !!text }
    InlineText { visible: page.saveFailed; text: qsTr("Could not update Computer Use settings.") }

    Heading {
        visible: page.hasProviderOptions
        text: qsTr("Model & Speed")
    }
    SettingsGroup {
        visible: page.hasProviderOptions
        SettingRow {
            id: modelRow
            visible: Boolean(page.modelOption)
            label: qsTr("Model")
            symbol: "chip"
            SettingsPicker {
                Accessible.name: parent.label
                enabled: page.cuEnabled && !page.agent.busy
                selection: page.selectedModel
                model: page.modelChoices
                onActivated: page.setComputerUse({model: currentValue || null})
            }
        }
        SettingRule { visible: modelRow.visible && effortRow.visible }
        SettingRow {
            id: effortRow
            visible: page.usesCustomModel && Boolean(page.effortOption)
            label: qsTr("Effort")
            symbol: "list"
            SettingsPicker {
                Accessible.name: parent.label
                enabled: page.cuEnabled && !page.agent.busy
                selection: page.selectedEffort
                model: page.effortChoices
                onActivated: page.setComputerUse({effort: currentValue || null})
            }
        }
        SettingRule { visible: (modelRow.visible || effortRow.visible) && speedRow.visible }
        SettingRow {
            id: speedRow
            visible: page.usesCustomModel && !!page.speedOption?.choices.some(
                choice => ["fast", "on", "true"].includes(choice.value.toLowerCase()))
            label: qsTr("Speed")
            symbol: "bolt"
            SettingsPicker {
                Accessible.name: parent.label
                enabled: page.cuEnabled && !page.agent.busy
                selection: page.cu.fastMode !== false ? "fast" : "standard"
                model: [
                    {value: "fast", label: qsTr("Fast")},
                    {value: "standard", label: qsTr("Standard")}
                ]
                onActivated: page.setComputerUse({fastMode: currentValue === "fast"})
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        visible: !page.autonomous
        Heading { text: qsTr("Allowed Apps") }
        ActionButton {
            text: qsTr("Add Apps")
            onClicked: appSheet.open()
        }
    }
    InlineText {
        visible: !page.autonomous && !page.allowedApps.length
        text: qsTr("No apps allowed yet. Add apps to use Supervised mode.")
    }
    SettingsGroup {
        visible: !page.autonomous && page.allowedApps.length > 0
        Repeater {
            model: page.allowedApps
            ColumnLayout {
                id: appRow
                required property string modelData
                required property int index
                readonly property var info: page.appInfo(modelData)
                readonly property string appName: info && info.name ? info.name : modelData
                Layout.fillWidth: true
                spacing: 0
                SettingRule { visible: appRow.index > 0 }
                SettingRow {
                    label: appRow.appName
                    detail: appRow.info
                        ? (appRow.info.running ? qsTr("Running") + " · " + appRow.modelData : appRow.modelData)
                        : qsTr("Not installed")
                    ActionButton {
                        text: qsTr("Remove")
                        Accessible.name: qsTr("Remove %1").arg(appRow.appName)
                        onClicked: page.removeAllowedApp(appRow.modelData)
                    }
                }
            }
        }
    }

    Heading {
        visible: page.autonomous
        text: qsTr("App Scope")
    }
    SettingsGroup {
        visible: page.autonomous
        SettingRow {
            label: qsTr("All Non-Protected Apps")
            symbol: "lock"
            detail: qsTr("Password managers, keyrings and authentication prompts stay off limits.")
        }
    }

    AllowedAppsSheet { id: appSheet }

    AutonomyConsent {
        id: autonomousConfirm
        onAccepted: page.setComputerUse({enabled: true, autonomy: "autonomous"})
    }
}
