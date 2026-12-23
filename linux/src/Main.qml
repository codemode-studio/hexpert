import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Shapes
import QtQuick.Templates as T

ApplicationWindow {
    id: win
    title: "Hexpert"
    color: "transparent"
    flags: Qt.FramelessWindowHint | Qt.Window
    property alias panelWindow: panels
    property alias responseWindow: response
    property alias cursorWindow: indicator
    readonly property Item pinned: !backend.editing ? null : prompt.visible ? prompt : glance.visible ? glance : null
    readonly property Item panel: approval.visible ? approval : prompt.visible && !pinned ? prompt : card.visible ? card
        : dictation.visible ? dictation : glance.visible ? glance : reminder.visible ? reminder : recording.visible ? recording : null
    width: 52
    height: 54
    readonly property var editorMenu: backend.editingMeeting ? meetingPreset.popup : providerMenu.popup
    readonly property bool canAskMeeting: backend.meeting.sharing && !!backend.meeting.transcript
    property bool showReply: false
    property var replyAgent: backend.assistant
    readonly property bool bottom: !backend.placement.below
    readonly property bool working: showReply && replyAgent.busy && !replyAgent.answer
    readonly property bool driving: !!backend.actions.activity
    readonly property bool locked: showReply && backend.preferences.values.privateMode && !reply.revealed
    readonly property bool free: !expanded && !approval.visible && !backend.manualCopy && !prompt.visible
    property SettingsWindow settings
    property SetupWindow setup
    onVisibleChanged: if (!visible && !backend.placement.away) {
        reply.revealed = false
        if (backend.control.pending) backend.control.respond(false)
        if (backend.actions.pending || win.driving) backend.assistant.stop()
        if (backend.listening || backend.editing) backend.cancel()
    }

    Component { id: settingsComponent; SettingsWindow { overlay: win } }
    Component {
        id: setupComponent
        SetupWindow {
            onOpenSettings: page => {
                win.showSettings()
                win.settings.selectPage(page)
            }
            onCompleted: win.visible = true
        }
    }
    function showSetup() {
        if (!setup)
            setup = setupComponent.createObject(win)
        setup.showNormal()
        setup.requestActivate()
    }
    function showSettings() {
        win.showReply = false
        if (!settings)
            settings = settingsComponent.createObject(win)
        if (!settings.visible || settings.visibility === Window.Minimized)
            settings.showNormal()
        settings.requestActivate()
    }
    Connections {
        target: backend
        function onSettingsRequested() { win.showSettings() }
        function onSetupRequested() { win.showSetup() }
        function onReplyRequested(agent) {
            if (backend.editing) backend.cancel()
            win.replyAgent = agent
            reply.revealed = true
            win.showReply = true
        }
        function onAnswerArrived() {
            win.replyAgent = backend.assistant
            win.showReply = true
            win.visible = true
        }
        function onOverlayRequested(toggle) { win.visible = !toggle || !win.visible }
        function onMeetingRequested() {
            win.showSettings()
            win.settings.selectPage("meetings")
        }
    }
    Connections {
        target: backend.control
        property bool restoreHidden: false
        function onShowRequest() {
            if (backend.control.pending && !win.visible) {
                restoreHidden = true
                win.show()
            }
        }
        function onChanged() {
            if (restoreHidden && !backend.control.pending) {
                restoreHidden = false
                win.hide()
            }
        }
    }
    Connections {
        target: backend.assistant
        function onRequested() { win.replyAgent = backend.assistant; win.showReply = true }
    }
    Connections {
        target: backend.meeting.assistant
        function onRequested() {
            win.replyAgent = backend.meeting.assistant
            win.showReply = !win.settings?.visible
        }
    }
    Connections {
        target: backend.meeting
        function onChanged() {
            if (backend.meeting.recording && win.replyAgent !== backend.meeting.assistant)
                win.showReply = false
        }
    }
    Item {
        id: bubble
        anchors.fill: parent
        clip: true
        Accessible.role: Accessible.Button
        Accessible.name: backend.continuous ? qsTr("Stop Listening") : backend.listening ? qsTr("Finish Speaking")
            : win.busy ? qsTr("Cancel") : backend.editing ? qsTr("Dismiss") : qsTr("Talk to Hexpert")
        Accessible.onPressAction: backend.toggle()

        BubbleWave {
            anchors.centerIn: parent
            listening: backend.listening
            hearing: backend.hearingSpeech
            transcribing: win.busy
        }
        OverlayDragArea {
            bubble: true
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            holds: true
            onHeldDown: {
                if (win.free && !backend.listening) {
                    held = true
                    backend.dictate()
                }
            }
            onClicked: mouse => {
                if (held || dragged || backend.control.pending) return
                if (mouse.button === Qt.RightButton) {
                    if (win.expanded)
                        backend.cancel()
                    else
                        backend.edit()
                } else if (reply.agent.busy && !backend.listening && !backend.actions.needsAnswer) {
                    reply.agent.stop()
                } else {
                    backend.toggle()
                }
            }
        }
    }

    readonly property bool busy: backend.transcribing || backend.routing
    readonly property bool expanded: backend.editing || busy || backend.message.length > 0 ||
        backend.hearingSpeech || (backend.continuous && backend.dictating)

    component IconButton: T.Button {
        id: control
        padding: 3
        implicitWidth: 26
        implicitHeight: 26
        Accessible.name: text
        background: Rectangle {
            radius: width / 2
            color: theme.foreground
            opacity: control.down ? 0.2 : control.hovered || control.visualFocus ? 0.12 : 0
        }
        HoverHandler { cursorShape: Qt.PointingHandCursor }
    }

    Window {
        id: indicator
        title: "Hexpert"
        transientParent: null
        flags: Qt.FramelessWindowHint | Qt.Window | Qt.WindowDoesNotAcceptFocus | Qt.WindowTransparentForInput
        width: 44
        height: 44
        color: "transparent"
        function point() { show(); fade.restart() }
        Timer { id: fade; interval: 1400; onTriggered: indicator.hide() }
        Shape {
            anchors.fill: parent
            layer.enabled: true
            layer.samples: 4
            ShapePath {
                strokeWidth: 1.5
                strokeColor: theme.accentForeground
                fillColor: theme.accent
                joinStyle: ShapePath.RoundJoin
                PathSvg { path: "M 6 5 L 12 32 L 18 25 L 24 37 L 30 34 L 24 22 L 34 21 Z" }
            }
        }
    }

    Window {
        id: response
        title: "Hexpert"
        transientParent: null
        color: "transparent"
        flags: Qt.FramelessWindowHint | Qt.Window | Qt.WindowDoesNotAcceptFocus
        visible: win.visible && win.showReply && !win.locked && !win.editorMenu.visible && !providerMenu.confirming && !recording.confirming && !!reply.agent.question &&
            (!reply.agent.busy || !!reply.agent.answer)
        width: reply.implicitWidth
        height: reply.implicitHeight
        Material.theme: theme.light ? Material.Light : Material.Dark
        Material.accent: theme.accent
        Material.foreground: theme.foreground
        Material.background: theme.panelBackground
        ReplyCard {
            id: reply
            agent: win.replyAgent
            onDismiss: { win.showReply = false; revealed = false }
            onFollowUp: {
                if (agent === backend.assistant)
                    backend.edit(true)
                else if (backend.meeting.active)
                    backend.edit()
                else
                    backend.meetingRequested()
            }
        }
    }

    ApplicationWindow {
        id: panels
        title: "Hexpert"
        transientParent: null
        color: "transparent"
        flags: Qt.FramelessWindowHint | Qt.Window
        visible: win.visible && !!win.panel
        width: Math.max(win.panel ? win.panel.width : bubble.width, win.pinned ? win.pinned.width : 0)
        height: (win.panel ? win.panel.height : bubble.height) + pinnedSpace + menuSpace
        readonly property real pinnedSpace: win.pinned ? win.pinned.height + 8 : 0
        readonly property real menuSpace: providerMenu.confirming ? 280 : win.editorMenu.visible ? win.editorMenu.height + 12 : 0
        Material.theme: theme.light ? Material.Light : Material.Dark
        Material.accent: theme.accent
        Material.background: theme.panelBackground
        Material.foreground: theme.foreground

        onActiveChanged: {
            if (!active && backend.editing)
                backend.cancel()
        }

        Shortcut { sequence: "Ctrl+Q"; onActivated: backend.requestQuit() }
        Shortcut {
            sequence: "Escape"
            onActivated: {
                if (recording.confirming)
                    recording.confirming = false
                else if (backend.choices.length)
                    backend.cancel()
                else if (backend.control.pending)
                    backend.control.respond(false)
                else if (backend.actions.pending && !backend.editing)
                    backend.actions.decline()
                else if (response.visible && !backend.editing)
                    win.showReply = false
                else
                    backend.cancel()
            }
        }
        Shortcut { sequence: "Ctrl+L"; onActivated: backend.edit() }
        Shortcut { sequence: "Ctrl+,"; onActivated: win.showSettings() }

        ActionPrompt {
            id: prompt
            visible: backend.actions.pending && !(backend.editing && backend.actions.needsAnswer) && !approval.visible && !backend.manualCopy
            anchors.horizontalCenter: parent.horizontalCenter
            y: win.bottom && win.pinned ? panels.menuSpace + card.height + 8 : 0
        }

        ActionButton {
            id: glance
            anchors.horizontalCenter: parent.horizontalCenter
            y: win.bottom && win.pinned ? panels.menuSpace + card.height + 8 : 0
            visible: (win.free || (backend.editing && !prompt.visible)) && (win.driving || win.working || (win.locked && !!win.replyAgent.question))
            width: Math.min(implicitWidth, 320, Screen.width - 20)
            text: backend.actions.waiting && !settling.running ? qsTr("Waiting for you to pause")
                : win.driving ? (backend.preferences.values.privateMode ? qsTr("Stop Request")
                : qsTr("Stop · %1").arg(backend.actions.activity))
                : win.working ? (win.replyAgent.activity || qsTr("Thinking…")) : qsTr("Answer ready")
            onClicked: {
                if (win.driving)
                    backend.assistant.stop()
                else if (win.working)
                    win.replyAgent.stop()
                else
                    reply.revealed = true
            }
            background: GlassPanel { radius: height / 2 }
            Timer { id: settling; interval: 600; running: backend.actions.waiting }
        }

        MeetingReminder {
            id: reminder
            visible: win.free && !glance.visible && backend.calendar.active
        }

        GlassPanel {
            id: approval
            property bool reviewed: false
            readonly property bool masked: backend.preferences.values.privateMode && !reviewed
            readonly property string request: backend.choices.length ? backend.message : backend.control.title
            onVisibleChanged: reviewed = false
            onRequestChanged: reviewed = false
            visible: backend.choices.length > 0 || (backend.control.pending && !win.expanded)
            width: Math.min(370, Screen.width - 20)
            height: approvalBody.implicitHeight + 28
            ColumnLayout {
                id: approvalBody
                anchors.fill: parent
                anchors.margins: 14
                spacing: 10
                Heading {
                    text: approval.masked ? qsTr("Private request")
                        : backend.choices.length ? backend.message : backend.control.stopping ? qsTr("Stop this recording?")
                        : qsTr("Record microphone and system audio?")
                }
                InlineText {
                    text: approval.masked ? "" : backend.control.title
                    visible: !!text
                    maximumLineCount: 3
                    elide: Text.ElideRight
                }
                Repeater {
                    model: approval.masked ? [] : backend.choices
                    ActionButton {
                        required property string modelData
                        required property int index
                        Layout.fillWidth: true
                        text: modelData
                        onClicked: backend.selectAction(index)
                    }
                }
                RowLayout {
                    Layout.alignment: Qt.AlignRight
                    ActionButton {
                        text: backend.choices.length ? qsTr("Cancel") : qsTr("Decline")
                        onClicked: backend.choices.length ? backend.cancel() : backend.control.respond(false)
                    }
                    ActionButton {
                        visible: approval.masked || backend.control.pending
                        primary: true
                        text: approval.masked ? qsTr("Review")
                            : backend.control.stopping ? qsTr("Stop Recording") : qsTr("Record Meeting")
                        onClicked: {
                            if (approval.masked)
                                approval.reviewed = true
                            else
                                backend.control.respond(true)
                        }
                    }
                }
            }
        }

        MeetingBar {
            id: recording
            visible: backend.meeting.active && win.free && !glance.visible && !reminder.visible
        }

        GlassPanel {
            id: dictation
            visible: backend.manualCopy
            width: Math.min(435, Screen.width - 20)
            height: copyBody.implicitHeight + 24
            ColumnLayout {
                id: copyBody
                anchors.fill: parent
                anchors.margins: 12
                spacing: 9
                Heading { text: backend.message }
                InlineText {
                    text: backend.preferences.values.privateMode ? "" : backend.lastDictation
                    visible: !!text
                    maximumLineCount: 7
                    elide: Text.ElideRight
                }
                RowLayout {
                    ActionButton {
                        primary: true
                        text: qsTr("Copy to Clipboard")
                        onClicked: {
                            backend.copyText(backend.lastDictation)
                            backend.cancel()
                        }
                    }
                    ActionButton { text: qsTr("Dismiss"); onClicked: backend.cancel() }
                }
            }
        }

        GlassPanel {
            id: card
            opacity: providerMenu.confirming ? 0 : 1
            anchors.horizontalCenter: parent.horizontalCenter
            y: win.bottom ? panels.menuSpace : panels.pinnedSpace
            visible: win.expanded && !backend.manualCopy && !approval.visible && !prompt.visible
            width: Math.max(bubble.width, Math.min(win.screen.width - 16, backend.editingMeeting ? 432
                : backend.editing ? 344 : Math.min(344, Math.ceil(status.implicitWidth) + 28)))
            height: backend.editing ? Math.max(50, theme.textSize + 32) + contextHeight : Math.ceil(status.implicitHeight) + 16
            readonly property var monitors: backend.editing && !backend.editingMeeting && !backend.actions.needsAnswer ? backend.actions.monitors.items : []
            readonly property real contextHeight: (monitors.length ? watching.height + 6 : 0) + (contextRow.visible ? contextRow.implicitHeight + 6
                : answerContext.visible ? answerContext.height + 8 : 0)
            readonly property var currentAgent: backend.editingMeeting ? backend.meeting.assistant : backend.assistant
            LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                id: status
                visible: !backend.editing
                anchors.centerIn: parent
                width: Math.max(0, parent.width - 28)
                text: backend.listening && backend.dictating
                    ? (backend.continuous
                        ? (!backend.preferences.values.privateMode && backend.dictatingInto
                            ? qsTr("Dictating into %1. Say “Done” to finish.").arg(backend.dictatingInto)
                            : qsTr("Dictating. Say “Done” to finish."))
                        : qsTr("Dictating…"))
                    : backend.listening ? qsTr("Listening…") : backend.transcribing ? qsTr("Transcribing…")
                    : backend.routing ? qsTr("Opening…") : backend.message
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                maximumLineCount: 4
                elide: Text.ElideRight
                font.pixelSize: theme.textSize
                font.weight: Font.Medium
                Accessible.role: Accessible.StaticText
                Accessible.name: text
            }

            PanelScroll {
                id: watching
                visible: card.monitors.length > 0
                anchors.top: contextRow.visible ? contextRow.bottom : parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.margins: 8
                anchors.topMargin: contextRow.visible ? 6 : 8
                height: visible ? Math.min(rows.implicitHeight, 116) : 0
                Column {
                    id: rows
                    width: watching.availableWidth
                    spacing: 2
                    Repeater {
                        model: card.monitors
                        RowLayout {
                            required property var modelData
                            width: rows.width
                            spacing: 8
                            Glyph { symbol: "visible"; Layout.leftMargin: 8 }
                            Label {
                                Layout.fillWidth: true
                                text: backend.preferences.values.privateMode ? qsTr("Monitoring") : modelData.title
                                textFormat: Text.PlainText
                                horizontalAlignment: Text.AlignLeft
                                elide: Text.ElideRight
                                color: theme.foreground
                                font.pixelSize: theme.textSize
                            }
                            ActionButton {
                                text: qsTr("Stop Monitoring")
                                onClicked: backend.actions.monitors.stop(modelData.id)
                            }
                        }
                    }
                }
            }
            PanelScroll {
                id: answerContext
                visible: backend.editing && backend.actions.needsAnswer
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.margins: 10
                height: Math.min(answerLabel.implicitHeight, win.screen.height * 0.3)
                Label {
                    id: answerLabel
                    width: answerContext.availableWidth - 8
                    text: backend.actions.question
                    textFormat: Text.PlainText
                    color: theme.foreground
                    font.pixelSize: theme.textSize
                    wrapMode: Text.Wrap
                }
            }
            RowLayout {
                id: contextRow
                visible: backend.editing && !backend.actions.needsAnswer && (backend.editingMeeting || !!providerMenu.choices.length || !!card.currentAgent.question)
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.margins: 8
                spacing: 6
                ProviderPicker {
                    id: providerMenu
                    visible: !backend.editingMeeting && !!choices.length
                    placement: win.bottom ? "above" : "below"
                    popupGap: win.bottom ? 12 : card.height - 8 - height + 4
                    Layout.preferredWidth: 196
                    onConfirmingChanged: if (!confirming && backend.editing) request.forceActiveFocus()
                    Connections {
                        target: win.editorMenu
                        function onClosed() { if (backend.editing && !providerMenu.confirming) request.forceActiveFocus() }
                    }
                }
                ActionButton {
                    visible: backend.editingMeeting
                    text: qsTr("Recap")
                    enabled: win.canAskMeeting
                    onClicked: if (backend.meeting.ask("recap")) backend.cancel()
                }
                ActionButton {
                    visible: backend.editingMeeting
                    text: qsTr("Follow-ups")
                    enabled: win.canAskMeeting
                    onClicked: if (backend.meeting.ask("followUps")) backend.cancel()
                }
                PresetPicker {
                    id: meetingPreset
                    visible: backend.editingMeeting
                    placement: win.bottom ? "above" : "below"
                    popupGap: win.bottom ? 12 : card.height - 8 - height + 4
                    Layout.fillWidth: true
                    Layout.preferredWidth: 194
                    Layout.minimumWidth: 80
                }
                Item { visible: !backend.editingMeeting; Layout.fillWidth: true }
                IconButton {
                    visible: !!card.currentAgent.question
                    text: qsTr("Show Last Answer")
                    onClicked: backend.replyRequested(card.currentAgent)
                    contentItem: Glyph { symbol: "chat" }
                }
                ActionButton {
                    visible: !backend.editingMeeting
                    text: qsTr("Dictate")
                    onClicked: backend.dictate()
                }
            }
            RowLayout {
                visible: backend.editing
                anchors.fill: parent
                anchors.margins: 8
                anchors.topMargin: 8 + card.contextHeight
                spacing: 4

                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    radius: theme.radius
                    color: request.activeFocus ? theme.focus : theme.field
                    border.color: request.activeFocus ? theme.focusBorder : "transparent"

                    T.TextField {
                        id: request
                        property bool waitingForReturn: false
                        anchors.left: parent.left
                        anchors.leftMargin: 12
                        anchors.right: send.left
                        anchors.rightMargin: 6
                        anchors.verticalCenter: parent.verticalCenter
                        height: parent.height
                        color: theme.foreground
                        selectionColor: theme.accent
                        selectedTextColor: theme.accentForeground
                        verticalAlignment: TextInput.AlignVCenter
                        clip: true
                        maximumLength: 1024
                        font.pixelSize: theme.textSize
                        Accessible.name: backend.actions.needsAnswer ? qsTr("Type Answer")
                            : backend.editingMeeting ? qsTr("Ask about this meeting") : qsTr("Ask Hexpert")
                        Label {
                            anchors.fill: parent
                            anchors.leftMargin: 2
                            verticalAlignment: Text.AlignVCenter
                            visible: !request.text.length && !request.preeditText.length
                            text: request.Accessible.name
                            font: request.font
                            elide: Text.ElideRight
                            opacity: 0.76
                        }
                        onVisibleChanged: {
                            if (visible)
                                forceActiveFocus()
                            else
                                clear()
                        }
                        onActiveFocusChanged: if (!activeFocus) waitingForReturn = false
                        Keys.onPressed: event => {
                            if (inputMethodComposing || (event.key !== Qt.Key_Return && event.key !== Qt.Key_Enter))
                                return
                            event.accepted = true
                            if (!event.isAutoRepeat)
                                waitingForReturn = send.enabled
                        }
                        Keys.onReleased: event => {
                            if (!waitingForReturn || event.isAutoRepeat || (event.key !== Qt.Key_Return && event.key !== Qt.Key_Enter))
                                return
                            event.accepted = true
                            waitingForReturn = false
                            if (send.enabled)
                                backend.submit(text)
                        }
                        onAccepted: if (send.enabled) backend.submit(text)
                    }

                    IconButton {
                        id: send
                        anchors.right: parent.right
                        anchors.rightMargin: 4
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("Send")
                        enabled: request.text.trim().length > 0 && (!backend.editingMeeting || win.canAskMeeting)
                        onClicked: backend.submit(request.text)
                        background: Rectangle {
                            radius: width / 2
                            color: send.enabled ? theme.accent : Qt.alpha(theme.foreground, 0.23)
                            opacity: send.down ? 0.7 : 1
                        }
                        contentItem: Glyph {
                            symbol: "send"
                            ink: send.enabled ? theme.accentForeground : Qt.alpha(theme.background, 1)
                        }
                    }
                }

                IconButton {
                    text: qsTr("Settings")
                    onClicked: win.showSettings()
                    contentItem: Glyph { symbol: "settings" }
                }
                IconButton {
                    text: qsTr("Quit Hexpert")
                    onClicked: backend.requestQuit()
                    contentItem: Glyph { symbol: "power" }
                }
            }
        }
    }
}
