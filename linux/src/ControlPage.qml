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
    readonly property var allowedApps: cu.allowedApps || []
    readonly property var applications: backend.actions.applications
    readonly property var enabledProviders: agent.providers.filter(item => item.enabled)
    readonly property var activeProvider: enabledProviders.find(item => item.active)
    readonly property var providerOptions: activeProvider?.options || []
    readonly property var modelOption: providerOptions.find(opt => opt.category === "model")
    readonly property var selectedOptions: activeProvider?.desktopOptions?.length ? activeProvider.desktopOptions : providerOptions
    readonly property var effortOption: selectedOptions.find(opt =>
        ["thought_level", "reasoning_effort", "effort"].includes(opt.category))
    readonly property var speedOption: selectedOptions.find(opt => opt.category === "speed")
    readonly property var allModels: modelOption
        ? (modelOption.models || modelOption.choices || [])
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

    SetupSection { page: "control" }
    SettingsGroup {
        SettingRow {
            label: qsTr("Let Hexpert Use Your Apps")
            symbol: "pointer"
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
        SettingRule { visible: page.cuEnabled }
        SettingRow {
            visible: page.cuEnabled
            label: qsTr("When Hexpert Acts")
            symbol: "bolt"
            SegmentedPicker {
                Accessible.name: parent.label
                selection: page.autonomous ? "autonomous" : "supervised"
                model: [
                    {value: "supervised", label: qsTr("Ask First")},
                    {value: "autonomous", label: qsTr("Hands-Free")}
                ]
                onPicked: value => {
                    if (value === "autonomous")
                        autonomousConfirm.open()
                    else
                        page.setComputerUse({autonomy: value})
                }
            }
        }
    }

    InlineText {
        visible: page.cuEnabled
        text: page.autonomous
            ? (page.allowInteraction
                ? qsTr("Move the pointer or press Esc twice to stop at any time. Password fields and password managers stay off limits.")
                : qsTr("Reads non-protected apps only. Press Esc twice to stop at any time. Password fields and password managers stay off limits."))
            : (page.allowInteraction
                ? qsTr("Reads allowed apps and asks before each click, text entry, scroll or screenshot. Press Esc twice to stop at any time.")
                : qsTr("Reads allowed apps only. Asks before sharing a screenshot."))
    }

    SettingsGroup {
        visible: page.cuEnabled && page.autonomous && page.allowInteraction && backend.background.available
        SettingRow {
            label: qsTr("Browser for Background Tasks")
            symbol: "visible"
            ActionButton {
                text: qsTr("Sign In to Sites")
                enabled: !backend.background.busy
                onClicked: backend.background.openBrowser()
            }
        }
    }

    InlineText { visible: page.saveFailed; text: qsTr("Could not save this change.") }

    RowLayout {
        Layout.fillWidth: true
        visible: page.cuEnabled && !page.autonomous
        Heading { text: qsTr("Allowed Apps") }
        ActionButton {
            text: qsTr("Add Apps")
            onClicked: appSheet.open()
        }
    }
    InlineText {
        visible: page.cuEnabled && !page.autonomous && !page.allowedApps.length
        text: qsTr("Add the apps Hexpert can use.")
    }
    SettingsGroup {
        visible: page.cuEnabled && !page.autonomous && page.allowedApps.length > 0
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
                    detail: appRow.info || !page.applications.length ? "" : qsTr("Not installed")
                    ActionButton {
                        text: qsTr("Remove")
                        Accessible.name: qsTr("Remove %1").arg(appRow.appName)
                        onClicked: page.removeAllowedApp(appRow.modelData)
                    }
                }
            }
        }
    }

    AdvancedSection {
        visible: page.cuEnabled
        SettingRule { visible: page.hasProviderOptions }
        SettingRow {
            id: modelRow
            visible: Boolean(page.modelOption)
            label: qsTr("Model")
            symbol: "chip"
            SettingsPicker {
                Accessible.name: parent.label
                enabled: !page.agent.busy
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
                enabled: !page.agent.busy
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
                enabled: !page.agent.busy
                selection: page.cu.fastMode !== false ? "fast" : "standard"
                model: [
                    {value: "fast", label: qsTr("Fast")},
                    {value: "standard", label: qsTr("Standard")}
                ]
                onActivated: page.setComputerUse({fastMode: currentValue === "fast"})
            }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Click and Type")
            symbol: "keyboard"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.allowInteraction
                onToggled: {
                    if (!page.setComputerUse({allowInteraction: checked}))
                        checked = Qt.binding(() => page.allowInteraction)
                }
            }
        }
        SettingRule { visible: cursor.visible }
        SettingRow {
            id: cursor
            visible: !page.hideFromSharing
            label: qsTr("Show Hexpert’s Cursor")
            symbol: "pointer"
            SettingSwitch {
                Accessible.name: parent.label
                enabled: page.allowInteraction
                checked: page.showCursor
                onToggled: {
                    if (!page.setComputerUse({showCursor: checked}))
                        checked = Qt.binding(() => page.showCursor)
                }
            }
        }
    }
    BuiltInApps {}

    AllowedAppsSheet { id: appSheet }

    AutonomyConsent {
        id: autonomousConfirm
        onAccepted: page.setComputerUse({enabled: true, autonomy: "autonomous"})
    }
}
