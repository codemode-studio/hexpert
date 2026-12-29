import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    transientParent: null
    title: qsTr("Set Up Hexpert")
    width: 680
    height: 700
    minimumWidth: 560
    minimumHeight: 460
    color: theme.panelBackground
    font.pixelSize: theme.textSize

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.background: color
    Material.foreground: theme.foreground
    Material.accent: theme.accent

    signal openSettings(string page)
    signal completed(bool skipped)
    signal cancelled()

    property bool _finished: false
    readonly property var prefs: backend.preferences
    readonly property var speechStore: prefs.modelStore
    readonly property var router: backend.router
    readonly property var decisionStore: router.store
    readonly property var agent: backend.assistant
    readonly property color line: Qt.alpha(theme.foreground, 0.12)
    readonly property bool rtl: Qt.locale(translator.language).textDirection === Qt.RightToLeft
    readonly property bool hexAvailable: Boolean(prefs.hexAvailable)
    readonly property bool speechBusy: backend.listening || backend.transcribing || backend.meeting.active
    readonly property bool speechInstalled: prefs.models.length > 0
    readonly property bool speechInstalling: !!speechStore.installing
    readonly property var selectedSpeech: prefs.speechModel
        ? prefs.models.find(item => item.value === prefs.speechModel) || null
        : null
    readonly property bool speechSelectionStale: Boolean(prefs.speechModel) && !selectedSpeech
    readonly property bool speechModelValid: Boolean(selectedSpeech)
        || (!prefs.speechModel && Boolean(String(prefs.defaultModel || "").trim()) && prefs.models.length > 0)
    readonly property bool speechReady: hexAvailable && !speechInstalling
        && prefs.modelStatus === "ready" && speechModelValid
    readonly property var downloadableSpeech: speechStore.available.filter(item => !item.managed)
    readonly property var managedSpeech: speechStore.available.find(item => item.managed && item.id === prefs.speechModel)
        || speechStore.available.find(item => item.managed) || null
    property string selectedSpeechModel: ""
    readonly property var chosenSpeech: downloadableSpeech.find(item => item.id === selectedSpeechModel)
        || downloadableSpeech[0] || null
    readonly property string activeSpeechName: selectedSpeech
        ? selectedSpeech.label
        : (!prefs.speechModel ? String(prefs.defaultModel || "").trim() : "")
    readonly property bool decisionReady: Boolean(prefs.values.localRouting)
        && !decisionStore.installing && router.status === "ready"
    readonly property bool providersEditable: !agent.busy && !backend.meeting.assistant.busy
    readonly property var discoveredProviders: agent.providers.filter(item => item.enabled || item.installed)
    property bool showAllProviders: false
    readonly property var visibleProviders: (showAllProviders || !discoveredProviders.length)
        ? discoveredProviders.concat(agent.providers.filter(item => !item.enabled && !item.installed))
        : discoveredProviders
    readonly property bool hasReadyProvider: {
        const selected = String(prefs.values.assistant || "")
        if (selected)
            return agent.providers.some(item => item.id === selected && providerReady(item))
        return agent.providers.some(item => providerReady(item))
    }
    readonly property bool nameReady: nameField.text.trim().length > 0
    readonly property bool canStart: speechReady && nameReady && (hasReadyProvider || decisionReady)
    readonly property string startTitle: access.mode === "autonomous"
        ? qsTr("Start Hands-Free") : qsTr("Start Using Hexpert")
    readonly property bool popupOpen: speechConfirm.visible || decisionConfirm.visible
        || providerConsent.visible || registry.visible || access.popupOpen

    function providerReady(item) {
        return Boolean(item && item.enabled && item.runnable && item.ready && !item.connecting && !item.error)
    }

    function refresh() {
        const saved = String(prefs.values.name || "")
        if (nameField.text !== saved)
            nameField.text = saved
        prefs.refreshSpeech()
        agent.refreshProviders()
        backend.desktop.refreshPrivacy()
    }

    function finish(skipped) {
        if (!skipped && !canStart)
            return
        const typedName = nameField.text.trim()
        if (prefs.values.name !== typedName && !prefs.setValue("name", typedName))
            return
        if (!skipped && prefs.values.openAtLogin !== login.checked && !prefs.setValue("openAtLogin", login.checked))
            return
        if (!prefs.setValue("setupComplete", true))
            return
        _finished = true
        completed(Boolean(skipped))
        win.close()
    }

    Shortcut { sequence: "Ctrl+W"; onActivated: win.close() }
    Shortcut { sequence: "Escape"; enabled: !win.popupOpen; onActivated: win.close() }

    Connections {
        target: win.prefs
        function onChanged() {
            const saved = String(win.prefs.values.name || "")
            if (!nameField.activeFocus && nameField.text !== saved)
                nameField.text = saved
        }
    }

    Component.onCompleted: if (visible) refresh()
    onVisibleChanged: {
        if (visible) {
            _finished = false
            refresh()
        } else {
            speechConfirm.close()
            decisionConfirm.close()
            providerConsent.close()
            registry.close()
            access.closePopups()
        }
    }
    onClosing: {
        if (!_finished)
            cancelled()
    }
    onActiveChanged: if (active) {
        agent.refreshProviders()
        backend.desktop.refreshPrivacy()
    }
    Component.onDestruction: backend.registry.cancel()

    ColumnLayout {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rtl
        LayoutMirroring.childrenInherit: true
        spacing: 0

        PanelScroll {
            id: scroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentHeight: form.implicitHeight + 44

            ColumnLayout {
                id: form
                width: scroll.availableWidth - 56
                x: 28
                y: 20
                spacing: 12

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 14
                    Item {
                        implicitWidth: 52
                        implicitHeight: 54
                        clip: true
                        Image {
                            anchors.centerIn: parent
                            source: "qrc:/idle.png"
                            width: 90
                            height: 86
                            mipmap: true
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 3
                        Label {
                            Layout.fillWidth: true
                            text: qsTr("Set Up Hexpert")
                            font.pixelSize: theme.textSize + 9
                            font.weight: Font.DemiBold
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                        }
                        InlineText {
                            text: qsTr("Models, settings, and history stay on this computer.")
                        }
                    }
                }

                InlineText {
                    visible: win.prefs.saveFailed
                    text: qsTr("Could not read or save settings. Check config.json.")
                }

                RowLayout {
                    Layout.fillWidth: true
                    Heading { text: qsTr("On-Device Models") }
                    ActionButton {
                        subtle: true
                        text: qsTr("Settings")
                        onClicked: win.openSettings("voice")
                    }
                }

                SettingsGroup {
                    SettingRow {
                        label: qsTr("Speech Model")
                        symbol: "wave"
                        detail: {
                            if (win.speechInstalling) {
                                const active = win.speechStore.available.find(item => item.id === win.speechStore.installing)
                                return active ? qsTr("Installing %1…").arg(active.name) : qsTr("Installing…")
                            }
                            if (!win.hexAvailable)
                                return qsTr("Hex CLI is missing. Install hex on PATH or set an absolute hexPath in config.json.")
                            if (win.prefs.modelStatus === "loading")
                                return qsTr("Checking…")
                            if (win.speechReady)
                                return win.activeSpeechName ? qsTr("Installed · %1").arg(win.activeSpeechName) : qsTr("Installed")
                            if (win.speechInstalled && win.speechSelectionStale)
                                return qsTr("Selected model unavailable. Choose an installed model in Settings.")
                            if (win.speechInstalled)
                                return qsTr("No model selected. Choose an installed model in Settings.")
                            if (win.chosenSpeech)
                                return win.downloadableSpeech.length === 1
                                    ? (win.chosenSpeech.size ? win.chosenSpeech.name + " · " + win.chosenSpeech.size : win.chosenSpeech.name)
                                    : (win.chosenSpeech.size || qsTr("No speech models installed."))
                            return win.prefs.modelStatus === "error"
                                ? qsTr("Could not list speech models.") : qsTr("No speech models installed.")
                        }
                        SettingsPicker {
                            visible: win.hexAvailable && !win.speechInstalling && !win.speechInstalled && win.downloadableSpeech.length > 1
                            Layout.preferredWidth: Math.min(210, win.width * 0.34)
                            Accessible.name: qsTr("Speech Model")
                            enabled: !win.speechBusy
                            selection: win.chosenSpeech ? win.chosenSpeech.id : ""
                            model: win.downloadableSpeech.map(item => ({
                                value: item.id,
                                label: item.size ? item.name + " (" + item.size + ")" : item.name
                            }))
                            onActivated: win.selectedSpeechModel = currentValue
                        }
                        ActionButton {
                            visible: win.speechInstalling
                            text: qsTr("Cancel")
                            onClicked: win.speechStore.cancel()
                        }
                        ActionButton {
                            visible: win.hexAvailable && !win.speechInstalling && !win.speechInstalled && !!win.chosenSpeech
                            enabled: !win.speechBusy
                            text: qsTr("Install")
                            onClicked: {
                                speechConfirm.item = win.chosenSpeech
                                speechConfirm.open()
                            }
                        }
                        ActionButton {
                            visible: win.hexAvailable && !win.speechInstalling && win.speechInstalled && !!win.managedSpeech
                            enabled: !win.speechBusy
                            text: qsTr("Remove")
                            onClicked: {
                                speechConfirm.item = win.managedSpeech
                                speechConfirm.open()
                            }
                        }
                        ActionButton {
                            visible: !win.speechInstalling && (!win.hexAvailable || (!win.speechInstalled && !win.chosenSpeech))
                                && win.prefs.modelStatus !== "loading"
                            enabled: !win.speechBusy
                            text: qsTr("Retry")
                            onClicked: win.prefs.refreshSpeech()
                        }
                    }
                    Item {
                        id: speechProgress
                        visible: win.speechInstalling
                        Layout.fillWidth: true
                        Layout.leftMargin: 14
                        Layout.rightMargin: 14
                        Layout.bottomMargin: 12
                        implicitHeight: 4
                        clip: true
                        Rectangle {
                            anchors.fill: parent
                            radius: 2
                            color: Qt.alpha(theme.foreground, 0.14)
                            Rectangle {
                                property real phase: 0
                                width: parent.width * 0.34
                                height: parent.height
                                x: -width + phase * (parent.width + width)
                                radius: 2
                                color: theme.accent
                                NumberAnimation on phase {
                                    running: speechProgress.visible && win.visible
                                    from: 0
                                    to: 1
                                    duration: 1200
                                    loops: Animation.Infinite
                                }
                            }
                        }
                    }
                    SettingRule {}
                    SettingRow {
                        label: qsTr("Microphone")
                        symbol: "speech"
                        SettingsPicker {
                            Layout.preferredWidth: Math.min(248, win.width * 0.42)
                            Accessible.name: parent.label
                            enabled: !win.speechBusy
                            selection: win.prefs.microphone
                            model: [{value: "", label: qsTr("System Default")}].concat(win.prefs.inputs)
                            onActivated: win.prefs.microphone = currentValue
                        }
                    }
                    SettingRule { visible: decisionRow.visible }
                    SettingRow {
                        id: decisionRow
                        visible: win.decisionStore.supported || win.router.custom || win.decisionStore.installing
                        label: win.router.custom ? qsTr("Local Model") : "d1-2B"
                        symbol: "chip"
                        detail: win.decisionStore.installing
                            ? qsTr("Installing… %1%").arg(Math.round(win.decisionStore.progress * 100))
                            : !win.prefs.values.localRouting ? qsTr("Off")
                            : win.router.status === "unavailable" ? qsTr("Model unavailable. Using local rules.")
                            : win.router.status === "loading" ? qsTr("Loading…")
                            : win.router.status === "ready" ? qsTr("Ready")
                            : win.decisionStore.installed ? qsTr("Installed")
                            : qsTr("1.1 GB · Local routing")
                        ActionButton {
                            visible: win.router.status === "unavailable" && !win.decisionStore.installing
                            text: qsTr("Retry")
                            onClicked: win.router.configure()
                        }
                        ActionButton {
                            visible: !win.router.custom || win.decisionStore.installing
                            text: win.decisionStore.installing ? qsTr("Cancel")
                                : win.decisionStore.installed ? qsTr("Remove") : qsTr("Install")
                            onClicked: win.decisionStore.installing ? win.decisionStore.cancel() : decisionConfirm.open()
                        }
                    }
                    Item {
                        visible: win.decisionStore.installing
                        Layout.fillWidth: true
                        Layout.leftMargin: 14
                        Layout.rightMargin: 14
                        Layout.bottomMargin: 12
                        implicitHeight: 4
                        Rectangle {
                            anchors.fill: parent
                            radius: 2
                            color: Qt.alpha(theme.foreground, 0.14)
                            Rectangle {
                                anchors.left: parent.left
                                height: parent.height
                                width: Math.max(parent.height, parent.width * Math.max(0, Math.min(1, win.decisionStore.progress)))
                                radius: 2
                                color: theme.accent
                            }
                        }
                    }
                }

                InlineText { visible: !!win.speechStore.problem; text: win.speechStore.problem }
                InlineText { visible: !!win.decisionStore.problem; text: win.decisionStore.problem }

                SetupAccess {
                    id: access
                    onOpenSettings: page => win.openSettings(page)
                }

                RowLayout {
                    Layout.fillWidth: true
                    Heading { text: qsTr("Shortcuts") }
                    ActionButton {
                        subtle: true
                        text: qsTr("Settings")
                        onClicked: win.openSettings("voice")
                    }
                }

                SettingsGroup {
                    SettingRow {
                        label: qsTr("Global Shortcuts")
                        symbol: "keyboard"
                        SettingSwitch {
                            Accessible.name: parent.label
                            checked: win.prefs.values.shortcutsEnabled
                            onToggled: win.prefs.setValue("shortcutsEnabled", checked)
                        }
                    }
                    ColumnLayout {
                        visible: win.prefs.values.shortcutsEnabled
                        Layout.fillWidth: true
                        spacing: 0
                        SettingRule {}
                        ShortcutRow { label: qsTr("Talk to Hexpert"); action: "talkKey" }
                        SettingRule {}
                        ShortcutRow { label: qsTr("Dictate Text"); action: "dictationKey" }
                        SettingRule {}
                        ShortcutRow { label: qsTr("Show or Hide"); action: "overlayKey" }
                        SettingRule {}
                        SettingRow {
                            label: qsTr("Shortcut Behavior")
                            SettingsPicker {
                                Layout.preferredWidth: Math.min(248, win.width * 0.42)
                                Accessible.name: parent.label
                                model: [{value: "hold", label: qsTr("Hold to Talk")}, {value: "toggle", label: qsTr("Press to Start and Stop")}]
                                selection: win.prefs.values.talkMode
                                onActivated: win.prefs.setValue("talkMode", currentValue)
                            }
                        }
                    }
                }

                InlineText { visible: !!backend.desktop.problem; text: backend.desktop.problem }

                RowLayout {
                    Layout.fillWidth: true
                    Heading { text: qsTr("Providers") }
                    ActionButton {
                        subtle: true
                        text: qsTr("Add Provider")
                        enabled: win.providersEditable
                        onClicked: registry.open()
                    }
                    ActionButton {
                        subtle: true
                        text: qsTr("Settings")
                        onClicked: win.openSettings("assistant")
                    }
                }

                InlineText { visible: !!backend.registry.problem && !registry.visible; text: backend.registry.problem }

                SettingsGroup {
                    visible: win.visibleProviders.length > 0
                    Repeater {
                        model: win.visibleProviders
                        ColumnLayout {
                            id: providerRow
                            required property var modelData
                            required property int index
                            Layout.fillWidth: true
                            spacing: 0
                            SettingRule { visible: providerRow.index > 0 }
                            SettingRow {
                                label: providerRow.modelData.name
                                logo: providerRow.modelData.id
                                detail: providerHint.detail
                                ActionButton {
                                    visible: providerRow.modelData.enabled && !providerRow.modelData.connecting && !providerHint.signsInHere
                                    enabled: win.providersEditable
                                    text: qsTr("Check Again")
                                    onClicked: win.agent.check(providerRow.modelData.id)
                                }
                                ChatGptSignIn {
                                    visible: providerHint.signsInHere
                                    enabled: win.providersEditable
                                }
                                SettingSwitch {
                                    visible: !providerHint.signsInHere
                                    Accessible.name: parent.label
                                    checked: providerRow.modelData.enabled
                                    enabled: win.providersEditable && (providerRow.modelData.enabled || providerRow.modelData.runnable)
                                    onToggled: {
                                        const item = providerRow.modelData
                                        if (checked) {
                                            checked = Qt.binding(() => providerRow.modelData.enabled)
                                            providerConsent.item = item
                                            providerConsent.open()
                                        } else {
                                            win.agent.enable(item.id, false)
                                        }
                                    }
                                }
                            }
                            ProviderLoginHint {
                                id: providerHint
                                spec: providerRow.modelData
                            }
                        }
                    }
                    SettingRule {
                        visible: win.discoveredProviders.length > 0 && win.discoveredProviders.length < win.agent.providers.length
                    }
                    SettingRow {
                        visible: win.discoveredProviders.length > 0 && win.discoveredProviders.length < win.agent.providers.length
                        label: ""
                        ActionButton {
                            subtle: true
                            text: win.showAllProviders ? qsTr("Show Discovered") : qsTr("Show All")
                            onClicked: win.showAllProviders = !win.showAllProviders
                        }
                    }
                }

                Heading { text: qsTr("Profile") }
                SettingsGroup {
                    SettingRow {
                        label: qsTr("Your Name")
                        symbol: "person"
                        PanelField {
                            id: nameField
                            Layout.preferredWidth: Math.min(248, win.width * 0.42)
                            Accessible.name: parent.label
                            placeholderText: qsTr("Your Name")
                            maximumLength: 200
                            text: String(win.prefs.values.name || "")
                            onEditingFinished: {
                                const trimmed = text.trim()
                                if (win.prefs.values.name !== trimmed)
                                    win.prefs.setValue("name", trimmed)
                            }
                        }
                    }
                    SettingRule {}
                    SettingRow {
                        label: qsTr("Open at Login")
                        symbol: "power"
                        SettingSwitch {
                            id: login
                            Accessible.name: parent.label
                            checked: win.prefs.values.openAtLogin || !win.prefs.values.setupComplete
                        }
                    }
                    SettingRule {}
                    SettingRow {
                        label: qsTr("Private Mode")
                        symbol: "lock"
                        detail: qsTr("Hide replies and History. Stop recording and skip saving new requests.")
                        SettingSwitch {
                            Accessible.name: parent.label
                            checked: win.prefs.values.privateMode
                            onToggled: win.prefs.setValue("privateMode", checked)
                        }
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 1
            color: win.line
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: footerRow.implicitHeight + 24
            color: Qt.alpha(theme.foreground, 0.032)
            RowLayout {
                id: footerRow
                anchors.fill: parent
                anchors.leftMargin: 28
                anchors.rightMargin: 28
                anchors.topMargin: 12
                anchors.bottomMargin: 12
                spacing: 10
                Item { Layout.fillWidth: true }
                ActionButton {
                    visible: !win.canStart
                    text: qsTr("Skip")
                    onClicked: win.finish(true)
                }
                ActionButton {
                    primary: true
                    enabled: win.canStart
                    text: win.startTitle
                    onClicked: win.finish(false)
                }
            }
        }
    }

    ConfirmDialog {
        id: speechConfirm
        property var item: ({id: "", name: "", size: "", managed: false})
        title: item.managed ? qsTr("Remove %1?").arg(item.name) : qsTr("Install %1?").arg(item.name)
        body: item.managed
            ? qsTr("This deletes Hexpert’s local copy.")
            : qsTr("Hex will download %1 for Hexpert.").arg(item.size || item.name)
        acceptLabel: item.managed ? qsTr("Remove") : qsTr("Install")
        onAccepted: if (!win.speechBusy) item.managed ? win.speechStore.remove(item.id) : win.speechStore.install(item.id)
    }

    ConfirmDialog {
        id: decisionConfirm
        title: win.decisionStore.installed ? qsTr("Remove %1?").arg("d1-2B") : qsTr("Install %1?").arg("d1-2B")
        body: win.decisionStore.installed
            ? qsTr("This deletes Hexpert’s local copy.")
            : qsTr("Download d1-2B and llama.cpp (1.1 GB) for local routing.")
        acceptLabel: win.decisionStore.installed ? qsTr("Remove") : qsTr("Install")
        onAccepted: win.decisionStore.installed ? win.decisionStore.remove() : win.decisionStore.install()
    }

    ProviderConsent { id: providerConsent }
    RegistrySheet { id: registry; consent: providerConsent }
}
