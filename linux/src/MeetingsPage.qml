import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: page
    readonly property var prefs: backend.preferences
    readonly property var session: backend.meeting
    readonly property var agent: session.assistant
    readonly property bool allowed: prefs.values.meetingsEnabled && !prefs.values.privateMode
    readonly property bool canAsk: session.sharing && !!session.transcript
    spacing: 10

    SettingsGroup {
        SettingRow {
            label: qsTr("Meetings")
            symbol: "meetings"
            detail: qsTr("Recordings save your microphone, system audio and transcript locally. Get everyone’s permission first.")
            SettingSwitch {
                Accessible.name: parent.label
                enabled: !page.session.active
                checked: page.prefs.values.meetingsEnabled
                onToggled: page.prefs.setValue("meetingsEnabled", checked)
            }
        }
        SettingRule { visible: page.allowed }
        SettingRow {
            visible: page.allowed
            label: qsTr("Follow Recordings in Hex")
            detail: page.session.followProblem
            SettingSwitch {
                Accessible.name: parent.label
                enabled: !page.session.active || page.session.following
                checked: page.prefs.values.followHexMeetings
                onToggled: page.prefs.setValue("followHexMeetings", checked)
            }
        }
        SettingRule { visible: page.allowed }
        SettingRow {
            visible: page.allowed
            label: qsTr("Suggest Answers Automatically")
            detail: qsTr("Only during recordings where you share the transcript.")
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.autoSuggest
                onToggled: page.prefs.setValue("autoSuggest", checked)
            }
        }
        SettingRule { visible: page.allowed }
        SettingRow {
            visible: page.allowed
            label: qsTr("Allow Transcript Search")
            detail: qsTr("Let MCP clients and the CLI read saved meeting transcripts.")
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.prefs.values.searchMeetings
                onToggled: page.prefs.setValue("searchMeetings", checked)
            }
        }
    }
    InlineText {
        visible: page.prefs.values.meetingsEnabled && page.prefs.values.privateMode
        text: qsTr("Turn off Private Mode to record or ask about a meeting.")
    }
    InlineText { visible: !!text; text: page.session.problem }
    RowLayout {
        Layout.fillWidth: true
        visible: page.allowed && !page.session.active
        PanelField {
            id: titleField
            Layout.fillWidth: true
            maximumLength: 200
            placeholderText: qsTr("Meeting title")
        }
        ActionButton {
            primary: true
            text: qsTr("Record Meeting")
            onClicked: if (page.session.start(titleField.text)) titleField.clear()
        }
    }
    CalendarSettings {}
    SettingsGroup {
        visible: page.allowed && !!page.session.title
        SettingRow {
            label: page.session.title
            detail: page.session.following ? qsTr("Recording in Hex") : page.session.recording ? qsTr("Recording Meeting") + " · " + page.session.duration
                : page.session.finishing ? qsTr("Finishing…") : ""
            ActionButton {
                primary: page.session.recording
                text: page.session.following ? qsTr("Stop Following") : page.session.recording ? qsTr("Stop Recording")
                    : page.session.finishing ? qsTr("Skip Transcription") : qsTr("Close")
                onClicked: {
                    if (page.session.following)
                        page.prefs.setValue("followHexMeetings", false)
                    else if (page.session.recording)
                        page.session.stop()
                    else if (page.session.finishing)
                        skip.open()
                    else
                        page.session.close()
                }
            }
        }
        SettingRule { visible: sharing.visible }
        SettingRow {
            id: sharing
            visible: page.agent.available && page.allowed
            label: qsTr("Share Transcript for Questions")
            detail: {
                const names = page.agent.providers.filter(item => item.enabled).map(item => item.name).join(", ")
                return page.prefs.values.autoSuggest && (page.session.recording || page.session.following)
                    ? qsTr("Automatic suggestions from %1").arg(names) : names
            }
            SettingSwitch {
                Accessible.name: parent.label
                checked: page.session.sharing
                onToggled: page.session.allowSharing(checked)
            }
        }
    }
    ColumnLayout {
        Layout.fillWidth: true
        visible: page.session.sharing
        spacing: 8
        RowLayout {
            Layout.fillWidth: true
            PanelField {
                id: question
                Layout.fillWidth: true
                placeholderText: qsTr("Ask about this meeting")
                maximumLength: 2048
                onAccepted: if (send.enabled) send.clicked()
            }
            ActionButton {
                id: send
                enabled: page.canAsk && !!question.text.trim()
                primary: true
                text: qsTr("Send")
                onClicked: if (page.session.ask("question", question.text)) question.clear()
            }
        }
        Flow {
            Layout.fillWidth: true
            enabled: page.canAsk
            spacing: 5
            ActionButton { text: qsTr("Recap"); onClicked: page.session.ask("recap") }
            ActionButton { text: qsTr("Follow-ups"); onClicked: page.session.ask("followUps") }
            ActionButton { text: qsTr("Suggest an answer"); onClicked: page.session.ask("suggest") }
        }
        ReplyCard {
            Layout.fillWidth: true
            agent: page.agent
            embedded: true
            visible: !!page.agent.question
            onFollowUp: question.forceActiveFocus()
        }
    }
    RowLayout {
        Layout.fillWidth: true
        visible: !!page.session.title
        Heading { text: qsTr("Transcript") }
        ActionButton {
            visible: !!page.session.transcript
            text: qsTr("Copy to Clipboard")
            onClicked: backend.copyText(page.session.transcript)
        }
    }
    ReadingPane {
        visible: !!page.session.transcript
        live: page.session.active
        text: page.session.transcript
    }
    InlineText {
        visible: !!page.session.title && !page.session.transcript
        text: page.session.active ? qsTr("Listening…") : qsTr("No speech detected.")
    }
    Heading {
        visible: page.prefs.values.meetingsEnabled && page.prefs.values.shortcutsEnabled
        text: qsTr("Keyboard Shortcuts")
    }
    SettingsGroup {
        visible: page.prefs.values.meetingsEnabled && page.prefs.values.shortcutsEnabled
        ShortcutRow { label: qsTr("Record Meeting"); action: "recordKey" }
        SettingRule {}
        ShortcutRow { label: qsTr("Suggest an answer"); action: "suggestKey" }
    }
    ConfirmDialog {
        id: skip
        title: qsTr("Skip remaining transcription?")
        body: qsTr("Audio will be saved. The transcript will be incomplete.")
        acceptLabel: qsTr("Skip Transcription")
        onAccepted: page.session.skipTranscription()
    }
}
