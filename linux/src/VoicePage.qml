import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: page
    readonly property var prefs: backend.preferences
    readonly property var store: prefs.modelStore
    readonly property bool busy: backend.listening || backend.transcribing || backend.meeting.active
    spacing: 10
    Component.onDestruction: { languageConfirm.close(); vocabulary.close() }

    SetupSection { page: "voice" }
    SettingsGroup {
        SettingRow {
            label: qsTr("Microphone")
            symbol: "speech"
            SettingsPicker {
                Accessible.name: parent.label
                enabled: !page.busy
                selection: page.prefs.microphone
                model: [{value: "", label: qsTr("System Default")}].concat(page.prefs.inputs)
                onActivated: page.prefs.microphone = currentValue
            }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Language")
            symbol: "language"
            SettingsPicker {
                id: languagePicker
                Accessible.name: parent.label
                enabled: !page.busy && !page.store.installing
                    && (page.prefs.languages.length > 0 || page.prefs.speechLanguage !== "")
                selection: page.prefs.speechLanguage
                model: [{value: "", label: qsTr("Default")}].concat(page.prefs.languages.map(item =>
                    item.value === "auto" ? {value: "auto", label: qsTr("Auto")} : item))
                onActivated: {
                    const code = currentValue
                    const label = currentText
                    const plan = page.prefs.speechLanguagePlan(code)
                    currentIndex = Qt.binding(() => model.findIndex(item => item.value === selection))
                    if (plan.action === "apply")
                        page.prefs.applySpeechLanguage(code)
                    else if (plan.action === "switch" || plan.action === "download") {
                        languageConfirm.plan = plan
                        languageConfirm.languageLabel = label
                        languageConfirm.open()
                    }
                }
            }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Vocabulary")
            symbol: "list"
            ActionButton { text: qsTr("Edit…"); Accessible.name: qsTr("Vocabulary"); onClicked: vocabulary.open() }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Dictation Style")
            symbol: "presets"
            detail: stylePicker.model[stylePicker.currentIndex].detail
            SettingsPicker {
                id: stylePicker
                Accessible.name: parent.label
                selection: page.prefs.values.dictationStyle
                model: [
                    {value: "polished", label: qsTr("Polished"), detail: qsTr("Full sentences, fillers trimmed")},
                    {value: "casual", label: qsTr("Casual"), detail: qsTr("Texting: lowercase start, no final period")},
                    {value: "notes", label: qsTr("Notes"), detail: qsTr("Short lines, a list for several items")},
                    {value: "verbatim", label: qsTr("Verbatim"), detail: qsTr("Exact words from the model")}
                ]
                onActivated: page.prefs.setValue("dictationStyle", currentValue)
            }
        }
        SettingRule {}
        SettingRow {
            id: handsFree
            readonly property bool available: page.prefs.values.localRouting && !page.prefs.values.privateMode
            label: qsTr("Keep Listening Between Requests")
            symbol: "wave"
            detail: !available ? qsTr("Turn on “Handle Simple Commands on This Computer” and turn off Private Mode.")
                : qsTr("The microphone stays on until you stop. Recognized requests can go to your provider.")
            SettingSwitch {
                Accessible.name: parent.label
                enabled: handsFree.available && !backend.dictating
                checked: handsFree.available && backend.keepsListening
                onToggled: page.prefs.setValue("continuousListening", checked)
            }
        }
    }
    Heading { text: qsTr("Shortcuts") }
    SettingsGroup {
        SettingRow {
            label: qsTr("Global Shortcuts")
            symbol: "keyboard"
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.shortcutsEnabled
                onToggled: page.prefs.setValue("shortcutsEnabled", checked)
            }
        }
        ColumnLayout {
            visible: page.prefs.values.shortcutsEnabled
            Layout.fillWidth: true
            spacing: 0
            SettingRule {}
            ShortcutRow { label: qsTr("Talk to Hexpert"); action: "talkKey" }
            SettingRule {}
            ShortcutRow { label: qsTr("Dictate Text"); action: "dictationKey" }
            SettingRule {}
            SettingRow {
                label: qsTr("Shortcut Behavior")
                SettingsPicker {
                    Accessible.name: parent.label
                    model: [{value: "hold", label: qsTr("Hold to Talk")}, {value: "toggle", label: qsTr("Press to Start and Stop")}]
                    selection: page.prefs.values.talkMode
                    onActivated: page.prefs.setValue("talkMode", currentValue)
                }
            }
            SettingRule {}
            SettingRow {
                label: ""
                ActionButton { text: qsTr("Restore Default Shortcuts"); onClicked: backend.desktop.restore() }
            }
        }
    }
    ShortcutProblem {}
    AdvancedSection {
        SettingRule {}
        SettingRow {
            label: qsTr("Speech Model")
            symbol: "wave"
            SettingsPicker {
                id: modelPicker
                Accessible.name: parent.label
                enabled: !page.busy && page.prefs.models.length > 0
                selection: page.prefs.speechModel
                emptyLabel: selection ? qsTr("Unavailable") : qsTr("Select a model")
                model: page.prefs.defaultModel
                    ? [{value: "", label: qsTr("Default (%1)").arg(page.prefs.defaultModel)}].concat(page.prefs.models)
                    : page.prefs.models
                onActivated: page.prefs.speechModel = currentValue
            }
        }
        Repeater {
            model: page.store.available
            ColumnLayout {
                id: modelRow
                required property var modelData
                required property int index
                readonly property bool activeJob: page.store.installing === modelData.id
                Layout.fillWidth: true
                spacing: 0
                SettingRule {}
                SettingRow {
                    label: modelRow.modelData.name
                    detail: modelRow.activeJob ? qsTr("Downloading…") : modelRow.modelData.size
                    ActionButton {
                        enabled: modelRow.activeJob || (!page.busy && !page.store.installing)
                        text: modelRow.activeJob ? qsTr("Cancel") : modelRow.modelData.managed ? qsTr("Remove") : qsTr("Download")
                        onClicked: {
                            if (modelRow.activeJob)
                                page.store.cancel()
                            else {
                                confirm.item = modelRow.modelData
                                confirm.open()
                            }
                        }
                    }
                }
            }
        }
        SettingRule { visible: sleepRow.visible }
        SettingRow {
            id: sleepRow
            visible: handsFree.available && backend.keepsListening
            label: qsTr("Stop Listening When Idle")
            SettingSwitch {
                Accessible.name: parent.label
                enabled: !page.busy
                checked: page.prefs.values.autoSleepListening
                onToggled: page.prefs.setValue("autoSleepListening", checked)
            }
        }
        SettingRule { visible: duration.visible }
        SettingRow {
            id: duration
            readonly property int seconds: page.prefs.values.autoSleepSeconds
            property bool minutes: seconds % 60 === 0
            onSecondsChanged: if (seconds % 60) minutes = false
            visible: sleepRow.visible && page.prefs.values.autoSleepListening
            enabled: !page.busy
            label: qsTr("Stop After")
            PanelField {
                id: amount
                Accessible.name: duration.label
                Layout.preferredWidth: 76
                horizontalAlignment: TextInput.AlignRight
                inputMethodHints: Qt.ImhDigitsOnly
                validator: IntValidator {
                    id: range
                    bottom: duration.minutes ? 1 : 10
                    top: duration.minutes ? 60 : 3600
                    locale: "C"
                }
                maximumLength: duration.minutes ? 2 : 4
                readonly property int saved: duration.minutes ? duration.seconds / 60 : duration.seconds
                text: String(saved)
                function apply(value) {
                    const n = Math.max(range.bottom, Math.min(range.top, value))
                    const next = duration.minutes ? n * 60 : n
                    if (next !== duration.seconds)
                        page.prefs.setSleep(next)
                    text = Qt.binding(() => String(saved))
                }
                onActiveFocusChanged: {
                    if (activeFocus)
                        selectAll()
                    else
                        apply(text ? Number(text) : saved)
                }
                onAccepted: focus = false
                Keys.onUpPressed: apply(Number(text) + (duration.minutes ? 1 : 5))
                Keys.onDownPressed: apply(Number(text) - (duration.minutes ? 1 : 5))
            }
            SettingsPicker {
                Accessible.name: qsTr("Time Unit")
                Layout.preferredWidth: 144
                selection: duration.minutes ? "minutes" : "seconds"
                displayText: duration.minutes && duration.seconds === 60 ? qsTr("minute") : currentText
                model: [{value: "seconds", label: qsTr("seconds")}, {value: "minutes", label: qsTr("minutes")}]
                onActivated: {
                    duration.minutes = currentValue === "minutes"
                    if (duration.minutes)
                        amount.apply(Math.round(duration.seconds / 60))
                }
            }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Lower Other Sound While You Talk")
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.lowerOtherSound
                onToggled: page.prefs.setValue("lowerOtherSound", checked)
            }
        }
        SettingRule {}
        SettingRow {
            label: qsTr("Turn Off Microphone Between Uses")
            detail: qsTr("The first moment of speech can be clipped.")
            SettingSwitch {
                Accessible.name: parent.label
                enabled: !page.prefs.values.privateMode
                checked: page.prefs.values.privateMode || page.prefs.values.turnOffMicWhenIdle
                onToggled: page.prefs.setValue("turnOffMicWhenIdle", checked)
            }
        }
    }
    InlineText { visible: !!text && !backend.setup.missing.includes("speechModel"); text: page.store.problem }
    VocabularySheet { id: vocabulary }
    ConfirmDialog {
        id: confirm
        property var item: ({name: "", size: ""})
        title: item.managed ? qsTr("Remove %1?").arg(item.name) : qsTr("Download %1?").arg(item.name)
        body: item.managed ? qsTr("This deletes Hexpert’s local copy.") : qsTr("Hex will download %1 for Hexpert.").arg(item.size)
        acceptLabel: item.managed ? qsTr("Remove") : qsTr("Download")
        onAccepted: if (!page.busy) item.managed ? page.store.remove(item.id) : page.store.install(item.id)
    }
    ConfirmDialog {
        id: languageConfirm
        property var plan: ({action: "", language: "", modelId: "", modelName: "", size: ""})
        property string languageLabel: ""
        readonly property bool downloading: plan.action === "download"
        title: (downloading ? qsTr("Download %1?") : qsTr("Switch to %1?")).arg(plan.modelName)
        body: downloading
            ? (plan.size ? qsTr("%1 requires a different speech model. Hexpert will download %2 and switch to %3.").arg(languageLabel).arg(plan.size).arg(plan.modelName)
                : qsTr("%1 requires a different speech model. Hexpert will download and switch to %2.").arg(languageLabel).arg(plan.modelName))
            : qsTr("%1 requires a different speech model. Hexpert will switch to %2.").arg(languageLabel).arg(plan.modelName)
        acceptLabel: downloading ? (plan.size ? qsTr("Download %1").arg(plan.size) : qsTr("Download")) : qsTr("Switch")
        onAccepted: if (!page.busy && (!downloading || !page.store.installing))
            page.prefs.applySpeechLanguage(plan.language, plan.modelId)
    }
}
