import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Templates as T

ApplicationWindow {
    id: win
    required property Window overlay
    transientParent: null
    title: qsTr("Settings")
    width: 820
    height: 600
    minimumWidth: 680
    minimumHeight: 420
    color: theme.panelBackground
    font.pixelSize: theme.textSize

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.background: color
    Material.foreground: theme.foreground
    Material.accent: theme.accent

    readonly property color line: Qt.alpha(theme.foreground, 0.12)
    readonly property bool rtl: Qt.locale(translator.language).textDirection === Qt.RightToLeft
    readonly property string query: search.text.trim().toLocaleLowerCase()
    readonly property var pages: [
        {key: "assistant", title: qsTr("Assistant"), group: 0, view: assistantPage,
            words: [qsTr("Overlay"), qsTr("Show Overlay"), qsTr("Position"), qsTr("Private Mode"), qsTr("Provider"), qsTr("About You"), qsTr("Name"),
                qsTr("Keyboard Shortcuts"), qsTr("Dictate"), qsTr("Hide from screen sharing"), qsTr("Show on All Workspaces"), qsTr("Open at Login"),
                qsTr("Hold to Talk"),
                qsTr("Local Decision Model"), qsTr("Fast Local Actions"), qsTr("Log Routing Decisions"), qsTr("Save Voice Recordings"), "d1-2B"]},
        {key: "speech", title: qsTr("Speech"), group: 0, view: speech,
            words: [qsTr("Speech Recognition"), qsTr("Microphone"), qsTr("Model"), qsTr("Language"), qsTr("Status"), "Whisper", "Parakeet",
                qsTr("Turn Off Microphone When Idle"), qsTr("Keep Listening Between Requests"), qsTr("Stop After Silence")]},
        {key: "providers", title: qsTr("Providers"), group: 0, view: providers,
            words: ["ACP", "Claude", "Codex", "Gemini", "GitHub Copilot", "Grok", "Antigravity", "OpenCode", qsTr("Model"), qsTr("Choose Models"),
                qsTr("Add Provider"), qsTr("Search ACP Registry")]},
        {key: "integrations", title: qsTr("Integrations"), group: 1, view: integrations,
            words: [qsTr("Files"), qsTr("File Search"), qsTr("Contacts"), qsTr("Mail"), qsTr("Messages"), qsTr("Shortcuts")]},
        {key: "computer", title: qsTr("Computer Use"), group: 1, view: computer,
            words: [qsTr("Supervised"), qsTr("Autonomous"), qsTr("Allowed Apps"), qsTr("Allow Interaction"), qsTr("Show Assistant Cursor")]},
        {key: "knowledge", title: qsTr("Knowledge Base"), group: 1, view: knowledge,
            words: [qsTr("Facts"), qsTr("Files and Folders"), qsTr("Add Files"), qsTr("Add Folder"), qsTr("Your Instructions"),
                qsTr("Remember Between Sessions"), qsTr("Earlier Work"), qsTr("Forget Earlier Work")]},
        {key: "meetings", title: qsTr("Meetings"), group: 2, view: meetings,
            words: [qsTr("Record Meeting"), qsTr("Recap"), qsTr("Transcript"), qsTr("Follow-ups"),
                qsTr("Local Calendar"), qsTr("Remind me 1 minute before video calls"), "iCalendar", "ics",
                qsTr("Suggest Answers Automatically"), qsTr("Allow Transcript Search"), qsTr("Follow Recordings in Hex")]},
        {key: "presets", title: qsTr("Meeting Presets"), group: 2, view: presets,
            words: [qsTr("Your Instructions"), qsTr("Preset"), qsTr("Team Meeting")]},
        {key: "history", title: qsTr("History"), group: 3, view: history,
            words: [qsTr("Transcript"), qsTr("Answers")]}
    ]
    readonly property var matches: pages.filter(entry =>
        (entry.key !== "presets" || backend.preferences.values.meetingsEnabled) &&
        (!query || [entry.title].concat(entry.words).some(word => word.toLocaleLowerCase().includes(query))))
    property string selected: "assistant"
    readonly property var current: matches.find(entry => entry.key === selected) || matches[0]
    readonly property bool speechPage: current?.key === "speech"

    function selectPage(key) {
        navigation.forceActiveFocus()
        if (!matches.some(entry => entry.key === key))
            search.clear()
        selected = key
    }
    Component { id: assistantPage; AssistantPage { overlay: win.overlay; onSetupProviders: win.selectPage("providers") } }
    Component { id: speech; SpeechPage {} }
    Component { id: providers; ProvidersPage {} }
    Component { id: integrations; IntegrationsPage {} }
    Component { id: computer; ComputerUsePage {} }
    Component { id: knowledge; KnowledgePage {} }
    Component { id: history; HistoryPage { onOpenMeeting: win.selectPage("meetings") } }
    Component { id: meetings; MeetingsPage {} }
    Component { id: presets; PresetsPage {} }

    Shortcut { sequence: "Ctrl+W"; onActivated: win.close() }
    Shortcut { sequence: "Escape"; onActivated: search.text ? search.clear() : win.close() }
    Shortcut { sequence: "Ctrl+F"; onActivated: { search.forceActiveFocus(); search.selectAll() } }
    Shortcut { sequence: "Ctrl+1"; onActivated: win.selectPage("assistant") }
    Shortcut { sequence: "Ctrl+2"; onActivated: win.selectPage("speech") }
    Shortcut { sequence: "Ctrl+3"; onActivated: win.selectPage("providers") }
    Shortcut { sequence: "Ctrl+H"; onActivated: win.selectPage("history") }
    onClosing: search.forceActiveFocus()
    onActiveChanged: if (active) {
        backend.assistant.refreshProviders()
        backend.desktop.refreshPrivacy()
    }

    RowLayout {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rtl
        LayoutMirroring.childrenInherit: true
        spacing: 0

        Rectangle {
            Layout.preferredWidth: 220
            Layout.fillHeight: true
            color: Qt.alpha(theme.foreground, 0.032)
            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 8
                spacing: 4
                PanelField {
                    id: search
                    Layout.fillWidth: true
                    Layout.margins: 5
                    Layout.bottomMargin: 10
                    leftPadding: win.rtl ? 8 : 34
                    rightPadding: win.rtl ? 34 : 8
                    placeholderText: qsTr("Search Settings")
                    Glyph {
                        anchors.left: parent.left
                        anchors.leftMargin: 9
                        anchors.verticalCenter: parent.verticalCenter
                        symbol: "search"
                    }
                    Keys.onDownPressed: navigation.forceActiveFocus()
                }
                ListView {
                    id: navigation
                    clip: true
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    model: win.matches
                    spacing: 1
                    currentIndex: win.matches.indexOf(win.current)
                    highlightMoveDuration: 0
                    boundsBehavior: Flickable.StopAtBounds
                    Keys.onDownPressed: if (currentIndex + 1 < count) win.selected = model[currentIndex + 1].key
                    Keys.onUpPressed: if (currentIndex > 0) win.selected = model[currentIndex - 1].key
                        else search.forceActiveFocus()
                    delegate: T.Button {
                        id: category
                        required property var modelData
                        required property int index
                        width: navigation.width
                        topInset: index > 0 && modelData.group !== win.matches[index - 1]?.group ? 14 : 0
                        implicitHeight: Math.max(34, Math.ceil(implicitContentHeight) + 8) + topInset
                        leftPadding: 14
                        rightPadding: 14
                        topPadding: topInset
                        hoverEnabled: true
                        text: modelData.title
                        checked: win.current?.key === modelData.key
                        Accessible.role: Accessible.ListItem
                        Accessible.name: text
                        onClicked: win.selected = modelData.key
                        background: Rectangle {
                            radius: Math.min(4, theme.radius)
                            color: category.checked ? Qt.alpha(theme.accent, 0.16) : category.hovered ? Qt.alpha(theme.foreground, 0.06) : "transparent"
                            border.color: category.visualFocus ? theme.accent : "transparent"
                        }
                        contentItem: RowLayout {
                            spacing: 14
                            Glyph { symbol: category.modelData.key }
                            Label {
                                text: category.text
                                font.pixelSize: theme.textSize + 1
                                color: theme.foreground
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                            }
                        }
                    }
                }
            }
        }
        Rectangle { Layout.fillHeight: true; implicitWidth: 1; color: win.line }
        PanelScroll {
            id: scroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentHeight: form.implicitHeight + 48
            ColumnLayout {
                id: form
                width: scroll.availableWidth - 56
                x: 28
                y: 20
                spacing: 12
                Label {
                    Layout.fillWidth: true
                    text: win.current?.title || qsTr("No results")
                    font.pixelSize: theme.textSize + 9
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                }
                InlineText {
                    visible: backend.preferences.saveFailed
                    text: qsTr("Could not read or save settings. Check config.json.")
                }
                Loader {
                    Layout.fillWidth: true
                    sourceComponent: win.current?.view || null
                    onLoaded: if (scroll.contentItem instanceof Flickable) (scroll.contentItem as Flickable).contentY = 0
                }
            }
        }
    }
}
