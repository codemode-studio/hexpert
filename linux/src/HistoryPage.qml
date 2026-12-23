import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: page
    readonly property var log: backend.history
    readonly property bool masked: backend.preferences.values.privateMode
    readonly property bool meetingsEnabled: Boolean(backend.preferences.values.meetingsEnabled)
    onMaskedChanged: {
        if (masked) { selected = ""; filter.clear(); confirm.close() }
        else if (visible) log.refresh()
    }
    onMeetingsEnabledChanged: if (visible && !masked) log.refresh()
    property string selected: ""
    signal openMeeting()
    onSelectedChanged: log.stopPlayback()
    readonly property string query: filter.text.trim().toLocaleLowerCase()
    function matchesQuery(item) {
        if (!query) return true
        if ([item.title, item.date, item.conversation, item.transcript].some(t => (t || "").toLocaleLowerCase().includes(query)))
            return true
        return (item.requests || []).some(r => (r.heading || "").toLocaleLowerCase().includes(query)
            || (r.attempts || []).some(a => (a.name || "").toLocaleLowerCase().includes(query)))
    }
    function entrySummary(item) {
        const count = Number(item.requestCount || 0)
        return [item.date, item.duration, count > 0 ? (count === 1 ? qsTr("1 request") : qsTr("%1 requests").arg(count)) : ""]
            .filter(Boolean).join(" · ")
    }
    readonly property var matches: log.entries.filter(item => matchesQuery(item))
    readonly property var entry: matches.find(item => item.id === selected)
    spacing: 10
    Component.onCompleted: log.refresh()
    Component.onDestruction: if (log) log.clear()
    onVisibleChanged: if (visible) log.refresh(); else log.stopPlayback()
    Connections {
        target: page.log
        function onUpdated() { reload.restart() }
    }
    Timer { id: reload; interval: 200; onTriggered: if (page.visible) page.log.refresh() }
    component MetaLabel: Label { textFormat: Text.PlainText; color: Qt.alpha(theme.foreground, 0.74); font.pixelSize: Math.max(12, theme.textSize - 1) }
    PanelField {
        id: filter
        visible: !page.masked
        Layout.fillWidth: true
        placeholderText: qsTr("Search History")
        onTextEdited: page.selected = ""
    }
    InlineText { visible: !!text; text: page.log.problem }
    InlineText {
        visible: page.masked || !page.matches.length
        text: page.masked ? qsTr("Turn off Private Mode to view History.") : page.query ? qsTr("No results") : qsTr("No history yet")
    }
    Repeater {
        model: page.entry ? [] : page.matches
        SettingsGroup {
            id: row
            required property var modelData
            SettingRow {
                label: row.modelData.title
                detail: page.entrySummary(row.modelData)
                symbol: row.modelData.meeting || row.modelData.external ? "meetings" : "assistant"
                ActionButton {
                    text: qsTr("Open")
                    Accessible.name: qsTr("Open %1").arg(row.modelData.title)
                    onClicked: page.selected = row.modelData.id
                }
            }
        }
    }
    RowLayout {
        visible: !!page.entry
        Layout.fillWidth: true
        ActionButton { text: qsTr("Back"); onClicked: page.selected = "" }
        Heading { text: page.entry?.title || "" }
        ActionButton {
            enabled: !page.entry?.busy
            text: qsTr("Delete")
            onClicked: { confirm.item = page.entry; confirm.open() }
        }
    }
    InlineText { visible: !!page.entry; text: page.entry ? page.entrySummary(page.entry) : "" }
    InlineText { text: page.entry?.issue || ""; visible: !!text }
    InlineText { visible: page.entry?.external === true; text: qsTr("Open Hex for this recording and transcript.") }
    Flow {
        visible: page.entry?.meeting === true && (!backend.meeting.active || (page.meetingsEnabled && !page.masked && page.entry?.hasRecording === true))
        Layout.fillWidth: true
        spacing: 6
        ActionButton {
            visible: !backend.meeting.active
            text: page.log.playing === "microphone" ? qsTr("Stop") : qsTr("Play Microphone")
            onClicked: page.log.playing === "microphone" ? page.log.stopPlayback() : page.log.play(page.entry.id, "microphone")
        }
        ActionButton {
            visible: !backend.meeting.active
            text: page.log.playing === "system" ? qsTr("Stop") : qsTr("Play System Audio")
            onClicked: page.log.playing === "system" ? page.log.stopPlayback() : page.log.play(page.entry.id, "system")
        }
        ActionButton {
            visible: !backend.meeting.active && page.meetingsEnabled && !!page.entry?.transcript
            text: qsTr("Ask about Meeting")
            onClicked: if (backend.meeting.open(page.entry.id)) page.openMeeting()
        }
        ActionButton {
            visible: page.meetingsEnabled && !page.masked && page.entry?.hasRecording === true
            text: qsTr("Open Recording Folder")
            onClicked: page.log.openRecordingFolder(page.entry.id)
        }
    }
    RowLayout {
        visible: !!page.entry && ((page.entry.requests || []).length > 0 || !!page.entry.conversation)
        Layout.fillWidth: true
        Heading { text: qsTr("Answers") }
        ActionButton { visible: !!page.entry?.conversation; text: qsTr("Copy to Clipboard"); onClicked: backend.copyText(page.entry.conversation) }
    }
    Repeater {
        model: page.entry ? (page.entry.requests || []) : []
        SettingsGroup {
            id: req
            required property var modelData
            RowLayout {
                Layout.fillWidth: true; Layout.margins: 14; spacing: 8
                Label {
                    Layout.fillWidth: true; textFormat: Text.PlainText; wrapMode: Text.Wrap; color: theme.foreground; font.weight: Font.DemiBold
                    text: req.modelData.text ? req.modelData.heading + " · " + req.modelData.text : req.modelData.heading
                }
                MetaLabel { text: [req.modelData.withdrawn ? qsTr("Withdrawn") : "", req.modelData.time || ""].filter(Boolean).join(" · ") }
            }
            Repeater {
                model: req.modelData.attempts || []
                ColumnLayout {
                    id: attempt
                    required property var modelData
                    readonly property var formatted: replyText.format(modelData.text || "")
                    Layout.fillWidth: true; spacing: 0
                    SettingRule {}
                    ColumnLayout {
                        Layout.fillWidth: true; Layout.margins: 14; spacing: 6
                        RowLayout {
                            Layout.fillWidth: true; spacing: 8
                            Label {
                                Layout.fillWidth: true; textFormat: Text.PlainText; elide: Text.ElideRight; color: theme.foreground; font.weight: Font.DemiBold
                                text: attempt.modelData.name || attempt.modelData.agent
                            }
                            MetaLabel { text: [attempt.modelData.outcomeLabel, attempt.modelData.timing].filter(Boolean).join(" · ") }
                            ActionButton {
                                visible: !!attempt.modelData.text; subtle: true; text: qsTr("Copy")
                                Accessible.name: qsTr("Copy reply from %1").arg(attempt.modelData.name || attempt.modelData.agent)
                                onClicked: backend.copyText(attempt.modelData.text)
                            }
                        }
                        InlineText { visible: attempt.modelData.outcome === "failed"; text: attempt.modelData.error || qsTr("Failed") }
                        Label {
                            visible: !!text
                            Layout.fillWidth: true; wrapMode: Text.Wrap; color: theme.foreground; lineHeight: 1.28
                            textFormat: Text.RichText
                            text: attempt.formatted.html
                        }
                        InlineText { visible: attempt.modelData.outcome !== "failed" && !!attempt.formatted.note; text: qsTr("Note: %1").arg(attempt.formatted.note) }
                        InlineText { visible: attempt.modelData.outcome !== "failed" && !!attempt.modelData.error; text: attempt.modelData.error }
                    }
                }
            }
            SettingRule { visible: !(req.modelData.attempts || []).length && !req.modelData.withdrawn }
            InlineText { visible: !(req.modelData.attempts || []).length && !req.modelData.withdrawn; Layout.margins: 14; text: qsTr("Nothing to suggest") }
        }
    }
    ReadingPane { visible: !!page.entry?.conversation && !(page.entry?.requests || []).length; text: page.entry?.conversation || "" }
    ColumnLayout {
        visible: !!page.entry?.transcript
        Layout.fillWidth: true
        RowLayout {
            Layout.fillWidth: true
            Heading { text: qsTr("Transcript") }
            ActionButton { text: qsTr("Copy to Clipboard"); onClicked: backend.copyText(page.entry.transcript) }
        }
        ReadingPane { text: page.entry?.transcript || "" }
    }
    ConfirmDialog {
        id: confirm
        property var item: ({})
        title: item.external ? qsTr("Delete these answers?") : item.meeting ? qsTr("Delete this meeting?") : qsTr("Delete this day of history?")
        body: item.external ? qsTr("The original meeting stays in Hex.") : item.meeting ? qsTr("This permanently deletes its recording, transcript and answers.")
            : qsTr("This permanently deletes every assistant request and answer from this day.")
        acceptLabel: qsTr("Delete")
        onAccepted: if (page.log.erase(item.id)) page.selected = ""
    }
}
