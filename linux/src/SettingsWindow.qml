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
        {key: "general", title: qsTr("General"), symbol: "settings", group: 0, view: general,
            words: [qsTr("Name"), qsTr("About You"), qsTr("Open at Login"), qsTr("Bubble"), qsTr("Show Bubble"), qsTr("Position"),
                qsTr("Show or Hide"), qsTr("Show on All Workspaces"), qsTr("Shortcuts"), qsTr("Privacy"), qsTr("Private Mode"),
                qsTr("Hide from screen sharing")]},
        {key: "voice", title: qsTr("Voice"), symbol: "speech", group: 1, view: voice,
            words: [qsTr("Microphone"), qsTr("Language"), qsTr("Vocabulary"), qsTr("Dictation Style"), qsTr("Speech Model"), "Hex", "Whisper", "Parakeet",
                qsTr("Shortcuts"), qsTr("Global Shortcuts"), qsTr("Talk to Hexpert"), qsTr("Dictate Text"), qsTr("Shortcut Behavior"),
                qsTr("Hold to Talk"), qsTr("Keep Listening Between Requests"), qsTr("Stop Listening When Idle"),
                qsTr("Turn Off Microphone Between Uses")]},
        {key: "assistant", title: qsTr("Assistant"), symbol: "sparkle", group: 1, view: assistant,
            words: [qsTr("Handle Simple Commands on This Computer"), qsTr("Local Model"), "d1-2B"]},
        {key: "providers", title: qsTr("Providers"), symbol: "providers", group: 1, view: providers,
            words: ["ACP", "ChatGPT", "OpenAI", "Claude", "Codex", "Gemini", "GitHub Copilot", "Grok", "Antigravity", "OpenCode", qsTr("Answer First"),
                qsTr("Model"), qsTr("Models in Menus"), qsTr("Add Provider"), qsTr("Connect"), qsTr("Disconnect")]},
        {key: "control", title: qsTr("App Control"), symbol: "pointer", group: 1, view: control,
            words: [qsTr("Let Hexpert Use Your Apps"), qsTr("Ask First"), qsTr("Hands-Free"), qsTr("Allowed Apps"), qsTr("Click and Type"),
                qsTr("Show Hexpert’s Cursor"), qsTr("Accessibility"), qsTr("Built-in Apps"), qsTr("Files"), qsTr("File Search"),
                qsTr("Contacts"), qsTr("Mail"), qsTr("Messages"), qsTr("Shortcuts")]},
        {key: "memory", title: qsTr("Memory"), symbol: "memory", group: 1, view: memory,
            words: [qsTr("Quick Facts"), qsTr("Files and Folders"), qsTr("Add Files"), qsTr("Add Folder"), qsTr("Habits"),
                qsTr("Remember Between Sessions"), qsTr("Earlier Work"), qsTr("Forget Earlier Work")]},
        {key: "meetings", title: qsTr("Meetings"), symbol: "meetings", group: 1, view: meetings,
            words: [qsTr("Record Meeting"), qsTr("Recap"), qsTr("Transcript"), qsTr("Follow-ups"),
                qsTr("Local Calendar"), qsTr("Remind Me Before Video Calls"), "iCalendar", "ics",
                qsTr("Suggest Answers Automatically"), qsTr("Instructions"), qsTr("Your Instructions"), qsTr("Preset"), qsTr("Team Meeting"),
                qsTr("Shortcuts"), qsTr("Recordings and Transcripts"), qsTr("Let Providers Search Past Meetings")]},
        {key: "monitors", title: qsTr("Monitors"), symbol: "visible", group: 1, view: monitors,
            words: [qsTr("Monitoring"), qsTr("Watched window"), qsTr("Scheduled task")]},
        {key: "labs", title: qsTr("Labs"), symbol: "labs", group: 2, view: labs,
            words: [qsTr("Follow Recordings in the Hex App"), qsTr("Log Routing Decisions"), qsTr("Save Voice Recordings"), qsTr("Saved Logs")]},
        {key: "history", title: qsTr("History"), symbol: "history", group: 3, view: history,
            words: [qsTr("Transcript"), qsTr("Answers")]}
    ]
    readonly property var matches: pages.filter(entry =>
        !query || [entry.title].concat(entry.words).some(word => word.toLocaleLowerCase().includes(query)))
    property string selected: "general"
    readonly property var current: matches.find(entry => entry.key === selected) || matches[0]
    readonly property string currentPage: current?.key || ""

    function selectPage(key) {
        navigation.forceActiveFocus()
        if (!matches.some(entry => entry.key === key))
            search.clear()
        selected = key
    }
    SetupStatus { id: setupStatus }
    Component { id: general; GeneralPage { overlay: win.overlay } }
    Component { id: voice; VoicePage {} }
    Component { id: assistant; AssistantPage {} }
    Component { id: providers; ProvidersPage {} }
    Component { id: control; ControlPage {} }
    Component { id: memory; MemoryPage {} }
    Component { id: meetings; MeetingsPage {} }
    Component { id: monitors; MonitorsPage {} }
    Component { id: labs; LabsPage {} }
    Component { id: history; HistoryPage { onOpenMeeting: win.selectPage("meetings") } }

    Shortcut { sequence: "Ctrl+W"; onActivated: win.close() }
    Shortcut { sequence: "Escape"; onActivated: search.text ? search.clear() : win.close() }
    Shortcut { sequence: "Ctrl+F"; onActivated: { search.forceActiveFocus(); search.selectAll() } }
    Shortcut { sequence: "Ctrl+1"; onActivated: win.selectPage("general") }
    Shortcut { sequence: "Ctrl+2"; onActivated: win.selectPage("voice") }
    Shortcut { sequence: "Ctrl+3"; onActivated: win.selectPage("assistant") }
    Shortcut { sequence: "Ctrl+4"; onActivated: win.selectPage("providers") }
    Shortcut { sequence: "Ctrl+5"; onActivated: win.selectPage("control") }
    Shortcut { sequence: "Ctrl+6"; onActivated: win.selectPage("memory") }
    Shortcut { sequence: "Ctrl+7"; onActivated: win.selectPage("meetings") }
    Shortcut { sequence: "Ctrl+8"; onActivated: win.selectPage("monitors") }
    Shortcut { sequence: "Ctrl+9"; onActivated: win.selectPage("labs") }
    Shortcut { sequence: "Ctrl+H"; onActivated: win.selectPage("history") }
    onClosing: search.forceActiveFocus()
    onActiveChanged: if (active) {
        backend.assistant.refreshProviders()
        backend.desktop.refreshPrivacy()
        backend.setup.refresh()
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
                        implicitHeight: Math.max(34, Math.ceil(implicitContentHeight) + (missing ? 14 : 8)) + topInset
                        leftPadding: 14
                        rightPadding: 14
                        topPadding: topInset
                        hoverEnabled: true
                        readonly property string missing: setupStatus.line(modelData.key)
                        text: modelData.title
                        checked: win.current?.key === modelData.key
                        Accessible.role: Accessible.ListItem
                        Accessible.name: text
                        Accessible.description: missing
                        onClicked: win.selected = modelData.key
                        Accessible.onPressAction: clicked()
                        background: Rectangle {
                            radius: Math.min(4, theme.radius)
                            color: category.checked ? Qt.alpha(theme.accent, 0.16) : category.hovered ? Qt.alpha(theme.foreground, 0.06) : "transparent"
                            border.color: category.visualFocus ? theme.accent : "transparent"
                        }
                        contentItem: RowLayout {
                            spacing: 12
                            Glyph { symbol: category.modelData.symbol }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 1
                                Label {
                                    text: category.text
                                    font.pixelSize: theme.textSize + 1
                                    color: theme.foreground
                                    horizontalAlignment: Text.AlignLeft
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                }
                                Label {
                                    visible: !!text
                                    text: category.missing
                                    font.pixelSize: Math.max(11, theme.textSize - 2)
                                    color: category.checked ? Qt.alpha(theme.foreground, 0.74) : theme.warning
                                    horizontalAlignment: Text.AlignLeft
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                }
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
                RowLayout {
                    visible: !view.item?.covered
                    Layout.fillWidth: true
                    Label {
                        Layout.fillWidth: true
                        text: win.current?.title || qsTr("No results")
                        font.pixelSize: theme.textSize + 9
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                    }
                    Loader { sourceComponent: view.item?.action || null }
                }
                InlineText {
                    visible: backend.preferences.saveFailed
                    text: qsTr("Could not read or save settings. Check config.json.")
                }
                Loader {
                    id: view
                    Layout.fillWidth: true
                    sourceComponent: win.current?.view || null
                    onLoaded: if (scroll.contentItem instanceof Flickable) (scroll.contentItem as Flickable).contentY = 0
                }
            }
        }
    }
}
