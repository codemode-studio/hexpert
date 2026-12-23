import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: page
    readonly property var prefs: backend.preferences
    readonly property var kb: prefs.knowledge
    readonly property int contextBudget: 120000
    readonly property int factsTokens: Math.floor((prefs.values.facts || "").length / 4)
    readonly property int instructionsTokens: {
        const values = prefs.values
        const preset = values.meetingsEnabled && prefs.presets.find(item => item.id === values.preset)
        return Math.floor(((values.instructions || "").length + (preset ? preset.instructions.length : 0)) / 4)
    }
    readonly property int totalTokens: kb.tokens + factsTokens + instructionsTokens
    spacing: 10

    function short(tokens) {
        const text = tokens < 1000 ? tokens.toLocaleString(Qt.locale(), "f", 0)
            : (tokens / 1000).toLocaleString(Qt.locale(), "f", tokens % 1000 < 50 || tokens >= 100000 ? 0 : 1) + "k"
        return "\u2066" + text + "\u2069"
    }

    function sourceDetail(item) {
        if (!item.enabled)
            return item.path
        if (kb.loading)
            return qsTr("Reading…")
        if (item.missingPdfTool)
            return qsTr("Install pdftotext to read PDF files")
        if (!item.files)
            return item.truncated ? qsTr("Over limit") : qsTr("No readable files")
        const parts = [item.path]
        if (item.isFolder)
            parts.push(item.files === 1 ? qsTr("1 file") : qsTr("%1 files").arg(item.files))
        parts.push(qsTr("%1 tokens").arg(short(item.tokens)))
        if (item.truncated)
            parts.push(qsTr("Trimmed"))
        return parts.map(part => "\u2068" + part + "\u2069").join(" · ")
    }

    function choose(urls) {
        portalError.visible = false
        confirm.paths = prefs.localPaths(urls)
        problem.visible = !confirm.paths.length
        if (confirm.paths.length)
            confirm.open()
    }
    Heading { id: facts; text: qsTr("Quick Facts") }
    SettingEditor { field: "facts"; title: facts.text }
    Connections {
        target: backend.filePicker
        function onSelected(urls) { page.choose(urls) }
        function onFailed() { portalError.visible = true }
    }
    onVisibleChanged: if (!visible) {
        backend.filePicker.cancel()
        previous.close()
        confirm.close()
    }
    Component.onDestruction: backend.filePicker.cancel()
    InlineText {
        id: portalError
        text: qsTr("The desktop file chooser is unavailable. Drop files or folders here.")
        visible: false
    }
    GridLayout {
        Layout.fillWidth: true
        columns: page.width < 480 ? 1 : 2
        Heading { text: qsTr("Files and Folders") }
        RowLayout {
            ActionButton {
                visible: page.kb.sources.length > 0
                enabled: !page.kb.loading
                text: qsTr("Refresh")
                onClicked: page.kb.reload()
            }
            ActionButton { text: qsTr("Add Files"); onClicked: backend.filePicker.open(false) }
            ActionButton { text: qsTr("Add Folder"); onClicked: backend.filePicker.open(true) }
        }
    }
    InlineText {
        id: problem
        visible: false
        text: qsTr("Choose a new file or folder with readable text documents.")
    }
    SettingsGroup {
        visible: page.kb.sources.length > 0
        Repeater {
            model: page.kb.sources
            ColumnLayout {
                id: source
                required property var modelData
                required property int index
                Layout.fillWidth: true
                spacing: 0
                SettingRule { visible: source.index > 0 }
                SettingRow {
                    label: source.modelData.name || source.modelData.path
                    symbol: source.modelData.isFolder ? "knowledge" : "presets"
                    detail: page.sourceDetail(source.modelData)
                    SettingSwitch {
                        Accessible.name: parent.label
                        checked: source.modelData.enabled
                        onToggled: {
                            if (!page.prefs.changeKnowledge(source.modelData.id, checked, false))
                                checked = Qt.binding(() => source.modelData.enabled)
                        }
                    }
                    ActionButton {
                        text: qsTr("Remove")
                        Accessible.name: qsTr("Remove %1").arg(parent.label)
                        onClicked: page.prefs.changeKnowledge(source.modelData.id, false, true)
                    }
                }
            }
        }
    }
    Rectangle {
        Layout.fillWidth: true
        implicitHeight: Math.max(54, dropLabel.implicitHeight + 24)
        color: drop.containsDrag ? Qt.alpha(theme.accent, 0.12) : "transparent"
        radius: theme.radius
        border.color: drop.containsDrag ? theme.accent : Qt.alpha(theme.foreground, 0.24)
        InlineText {
            id: dropLabel
            anchors.centerIn: parent
            width: parent.width - 16
            horizontalAlignment: Text.AlignHCenter
            text: qsTr("Drop files or folders")
        }
        DropArea {
            id: drop
            anchors.fill: parent
            keys: ["text/uri-list"]
            onDropped: event => {
                page.choose(event.urls)
                if (confirm.paths.length)
                    event.accept(Qt.CopyAction)
            }
        }
    }
    InlineText {
        visible: page.totalTokens > 0
        color: page.totalTokens > page.contextBudget || page.kb.truncated ? theme.warning : Qt.alpha(theme.foreground, 0.74)
        text: page.kb.truncated
            ? qsTr("Some source text was omitted. Providers receive up to 96 KB of documents.")
            : qsTr("%1 of %2 tokens used").arg(page.short(page.totalTokens)).arg(page.short(page.contextBudget))
    }
    property bool forgotten: false
    Habits {}
    SettingsGroup {
        SettingRow {
            label: qsTr("Remember Between Sessions")
            detail: qsTr("Share recent requests and results from History with your assistant.")
            symbol: "history"
            SettingSwitch {
                Accessible.name: parent.label
                enabled: !page.prefs.values.privateMode
                checked: page.prefs.values.rememberWork && !page.prefs.values.privateMode
                onToggled: page.prefs.setValue("rememberWork", checked)
            }
        }
        SettingRule { visible: earlier.visible }
        SettingRow {
            id: earlier
            visible: page.prefs.values.rememberWork && !page.prefs.values.privateMode
            label: qsTr("Earlier Work")
            symbol: "list"
            ActionButton { text: qsTr("Show"); Accessible.name: qsTr("Show %1").arg(earlier.label); onClicked: previous.open() }
            ActionButton {
                enabled: !backend.assistant.busy && !page.forgotten
                text: qsTr("Forget")
                Accessible.name: qsTr("Forget Earlier Work")
                onClicked: page.forgotten = backend.assistant.forget()
            }
        }
    }
    EarlierWork { id: previous }
    Connections {
        target: page.prefs
        function onChanged() {
            if (page.prefs.values.privateMode || !page.prefs.values.rememberWork)
                previous.close()
        }
    }
    Connections {
        target: backend.assistant
        function onRequested() { page.forgotten = false }
    }
    InlineText { text: backend.history.problem; visible: !!text }
    ConfirmDialog {
        id: confirm
        property var paths: []
        title: qsTr("Share this knowledge with providers?")
        body: qsTr("Text files and PDFs in subfolders are included.") + "\n\n" + paths.join("\n")
        acceptLabel: qsTr("Add")
        onAccepted: problem.visible = !page.prefs.updateKnowledge(paths, false)
    }
}
