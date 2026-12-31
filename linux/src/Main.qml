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
    property alias inkWindow: ink
    property bool followingUp: false
    readonly property bool editing: backend.editing && !followingUp
    readonly property Item pinned: !win.editing ? null : prompt.visible ? prompt : glance.visible ? glance : null
    readonly property Item panel: approval.visible ? approval : prompt.visible && !pinned ? prompt : card.visible ? card
        : status.visible ? status : glance.visible ? glance : reminder.visible ? reminder : annotating.visible ? annotating : annotation.visible ? annotation : recording.visible ? recording : elsewhere.visible ? elsewhere : null
    width: 90
    height: 86
    readonly property var editorMenu: backend.editingMeeting ? meetingPreset.popup : providerMenu.popup
    readonly property bool canAskMeeting: backend.meeting.sharing && !!backend.meeting.transcript
    property bool showReply: false
    property var replyAgent: backend.assistant
    readonly property bool bottom: !backend.placement.below
    readonly property bool working: showReply && replyAgent.busy
    readonly property bool driving: !!backend.actions.activity
    readonly property var asking: backend.actions.pending ? backend.actions : backend.background
    readonly property bool stopped: showReply && !backend.editing && !replyAgent.busy && Boolean(reply.entry.stopped)
        && reply.latest && !reply.revealed && !reply.isMeeting
    Timer { running: win.stopped; interval: 3000; onTriggered: win.showReply = false }
    readonly property bool locked: showReply && backend.preferences.values.privateMode && !reply.revealed
    readonly property bool annotatingNow: backend.annotator.recording || backend.annotator.writing
    readonly property bool free: !expanded && !approval.visible && !prompt.visible
    property SettingsWindow settings
    property SetupWindow setup
    onVisibleChanged: if (!visible && !backend.placement.away) {
        reply.revealed = false
        if (backend.control.pending) backend.control.respond(false)
        if (backend.actions.pending || win.driving) backend.assistant.stop()
        if (backend.listening || backend.editing) backend.cancel()
    }
    // Replies step aside for a moment, and come back.
    readonly property bool repliesAside: annotatingNow || editorMenu.visible || providerMenu.confirming
        || recording.confirming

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
    function dismissReply() {
        if (replyAgent === backend.assistant && replyAgent.cards.length)
            replyAgent.closeReply(replyAgent.cards[0].id)
        showReply = false
    }
    function syncReplies() {
        const ids = backend.assistant.earlierReplies
        for (let i = kept.count - 1; i >= 0; --i) {
            const id = kept.get(i).replyId
            if (ids.includes(id)) continue
            if (reply.held?.id === id) release()
            backend.placement.removeReply(earlier.objectAt(i), id === backend.assistant.cards[0]?.id)
            kept.remove(i)
        }
        ids.forEach((id, i) => {
            if (kept.get(i)?.replyId === id) return
            if (response.visible && reply.entry.id === id) reply.held = reply.entry
            kept.insert(i, {replyId: id})
            if (reply.held?.id === id) backend.placement.coverReply(earlier.objectAt(i))
        })
    }
    function release() {
        if (!reply.held) return
        reply.held = null
        backend.placement.coverReply(null)
    }
    // The compositor shows a new window a few frames after its first one is drawn.
    Timer { id: settled; interval: 120; onTriggered: win.release() }
    Timer { running: !!reply.held; interval: 500; onTriggered: win.release() }
    function showSettings() {
        if (!settings)
            settings = settingsComponent.createObject(win)
        if (!settings.visible || settings.visibility === Window.Minimized)
            settings.showNormal()
        settings.requestActivate()
    }
    function followUp() {
        if (backend.editing)
            backend.cancel()
        followingUp = true
        backend.edit(replyAgent === backend.assistant)
        if (!backend.editing)
            followingUp = false
    }
    Connections {
        target: backend.actions
        function onChanged() { if (win.followingUp && backend.actions.needsAnswer) backend.cancel() }
    }
    Connections {
        target: backend.background
        function onChanged() { if (win.followingUp && backend.background.needsAnswer) backend.cancel() }
    }
    Connections {
        target: backend
        function onChanged() { if (win.followingUp && !backend.editing) win.followingUp = false }
        function onSettingsRequested() { win.showSettings() }
        function onSetupRequested() { win.showSetup() }
        function onReplyRequested(agent) {
            if (backend.editing) backend.cancel()
            win.replyAgent = agent
            agent.reopenReply()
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
        function onRepliesChanged() { win.syncReplies() }
    }
    Connections {
        target: win.replyAgent
        function onCleared() { if (!win.stopped) win.showReply = false }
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
        anchors.centerIn: parent
        width: 52
        height: 54
        Accessible.role: Accessible.Button
        Accessible.name: backend.annotator.recording ? qsTr("Stop Annotation") : backend.onStandby ? qsTr("Resume Listening") : backend.continuous ? qsTr("Stop Listening") : backend.listening ? qsTr("Finish Speaking")
            : win.busy ? qsTr("Cancel") : backend.editing ? qsTr("Dismiss") : qsTr("Talk to Hexpert")
        Accessible.onPressAction: backend.toggle()

        BubbleWave {
            anchors.centerIn: parent
            listening: backend.listening || backend.annotator.recording
            ignoring: backend.onStandby
            hearing: backend.hearingSpeech
            transcribing: win.busy || backend.annotator.writing
            working: reply.agent.busy && !win.asking.pending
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
                if (held || dragged || backend.control.pending || backend.annotator.writing) return
                if (backend.annotator.recording) {
                    backend.toggleAnnotation()
                    return
                }
                if (mouse.button === Qt.RightButton) {
                    if (win.expanded || backend.editing)
                        backend.cancel()
                    else
                        backend.edit()
                } else if (reply.agent.busy && !backend.listening && !win.asking.needsAnswer) {
                    reply.agent.stopAndClear()
                } else {
                    if (backend.continuous && !backend.onStandby)
                        reply.agent.stopAndClear()
                    backend.toggle()
                }
            }
        }
    }

    readonly property bool busy: backend.transcribing || backend.routing
    readonly property bool expanded: win.editing || busy || backend.message.length > 0 ||
        backend.hearingSpeech || (backend.continuous && backend.dictating)

    AnnotationInk { id: ink }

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

    Instantiator {
        id: earlier
        model: ListModel { id: kept }
        delegate: EarlierReply {
            shown: win.visible && !win.repliesAside && !backend.meeting.active
            onDismiss: backend.assistant.closeReply(replyId)
            onDrawn: if (reply.held?.id === replyId && !settled.running) settled.start()
        }
    }

    Window {
        id: response
        title: "Hexpert"
        transientParent: null
        color: "transparent"
        flags: Qt.FramelessWindowHint | Qt.Window
        onActiveChanged: if (!active && win.followingUp) backend.cancel()
        visible: win.visible && win.showReply && !win.stopped && !win.locked && !win.repliesAside && (!!reply.held || !!reply.agent.question &&
            reply.agent.latestShown && (!reply.agent.busy || !!reply.agent.answer))
        width: Math.max(1, reply.implicitWidth) + reply.x
        height: Math.max(1, reply.implicitHeight) + reply.y
        Material.theme: theme.light ? Material.Light : Material.Dark
        Material.accent: theme.accent
        Material.foreground: theme.foreground
        Material.background: theme.panelBackground
        ReplyCard {
            id: reply
            x: 8
            y: 8
            agent: win.replyAgent
            followingUp: win.followingUp
            onDismiss: {
                if (win.followingUp)
                    backend.cancel()
                win.dismissReply()
            }
            onFollowUp: {
                if (agent === backend.assistant || backend.meeting.active)
                    win.followUp()
                else
                    backend.meetingRequested()
            }
            onSubmitted: text => backend.submit(text)
        }
        HoverHandler { id: overReply }
        CloseCorner { shown: overReply.hovered && !reply.expanded; onClicked: win.dismissReply() }
        Shortcut { sequence: "Escape"; onActivated: backend.cancel() }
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
            if (!active && win.editing)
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
                else if (win.asking.pending && !backend.editing)
                    win.asking.decline()
                else if (response.visible && !backend.editing)
                    win.dismissReply()
                else
                    backend.cancel()
            }
        }
        Shortcut { sequence: "Ctrl+L"; onActivated: backend.edit() }
        Shortcut { sequence: "Ctrl+,"; onActivated: win.showSettings() }

        ActionPrompt {
            id: prompt
            visible: win.asking.pending && !(win.editing && win.asking.needsAnswer) && !approval.visible
            anchors.horizontalCenter: parent.horizontalCenter
            y: win.bottom && win.pinned ? panels.menuSpace + card.height + 8 : 0
        }

        StatusPill {
            id: glance
            anchors.horizontalCenter: parent.horizontalCenter
            y: win.bottom && win.pinned ? panels.menuSpace + card.height + 8 : 0
            visible: (win.free || (win.editing && !prompt.visible)) && (win.driving || win.working || win.stopped || (win.locked && !!win.replyAgent.question))
            width: Math.min(implicitWidth, widest)
            readonly property bool waiting: backend.actions.waiting && !settling.running
            readonly property bool hidden: backend.preferences.values.privateMode
            driving: win.driving
            moving: !win.driving && win.working
            clickable: !win.driving && !win.working && !win.stopped
            symbol: win.driving ? (waiting ? "pause" : "pointer") : win.working ? "" : win.stopped ? "stop" : "lock"
            provider: moving ? win.replyAgent.cards[0]?.responses[0]?.id || "" : ""
            queued: moving && win.replyAgent.queuedCount ? qsTr("Queued · %1").arg(win.replyAgent.queuedCount) : ""
            text: waiting ? qsTr("Waiting for you to pause") + (hidden || !win.driving ? "" : " · " + backend.actions.activity)
                : win.driving ? (hidden ? qsTr("Controlling an app") : qsTr("Controlling %1").arg(backend.actions.activity))
                : win.working ? (win.replyAgent.activity || (win.replyAgent.answer ? qsTr("Responding…") : qsTr("Thinking…")))
                : win.stopped ? qsTr("Stopped") : qsTr("Answer ready")
            onStop: backend.assistant.stopAndClear()
            onClicked: reply.revealed = true
            Timer { id: settling; interval: 600; running: backend.actions.waiting }
        }

        MeetingReminder {
            id: reminder
            visible: win.free && !glance.visible && backend.calendar.active
        }

        PromptLayout {
            id: approval
            property bool reviewed: false
            readonly property bool choosing: backend.choices.length > 0
            readonly property bool masked: backend.preferences.values.privateMode && !reviewed
            readonly property string request: choosing ? backend.message : backend.control.title
            onVisibleChanged: reviewed = false
            onRequestChanged: reviewed = false
            visible: choosing || (backend.control.pending && !win.expanded)
            width: implicitWidth
            height: implicitHeight
            symbol: masked ? "lock" : choosing ? "question" : ""
            text: masked ? qsTr("Private request") : choosing ? backend.message : backend.control.stopping
                ? qsTr("Stop this recording?") : qsTr("Record microphone and system audio?")
            detail: masked || choosing ? "" : backend.control.title
            buttons: [{text: choosing ? qsTr("Skip") : qsTr("Decline"), run: () => choosing ? backend.cancel() : backend.control.respond(false)}]
                .concat(masked ? [{text: qsTr("Review"), primary: true, run: () => approval.reviewed = true}]
                    : choosing ? backend.choices.map((choice, index) => ({
                        text: backend.choices.length > 1 ? (index + 1) + ". " + choice : choice, run: () => backend.selectAction(index)}))
                    : [{text: backend.control.stopping ? qsTr("Stop Recording") : qsTr("Record Meeting"), primary: true,
                        records: !backend.control.stopping, run: () => backend.control.respond(true)}])
            onChosen: index => buttons[index].run()
        }

        AnnotationBar {
            id: annotating
            visible: win.annotatingNow && !approval.visible && !prompt.visible && !win.expanded
        }

        AnnotationCard {
            id: annotation
            visible: backend.annotator.ready && !backend.preferences.values.privateMode && win.free && !glance.visible && !reminder.visible
        }

        MeetingBar {
            id: recording
            visible: backend.meeting.active && win.free && !annotating.visible && !annotation.visible && !glance.visible && !reminder.visible
        }

        StatusPill {
            id: elsewhere
            anchors.horizontalCenter: parent.horizontalCenter
            visible: win.free && backend.background.busy && !glance.visible && !reminder.visible && !recording.visible && !response.visible
            width: Math.min(implicitWidth, widest)
            moving: true
            stoppable: true
            text: qsTr("In the background: %1").arg(backend.background.task)
            onStop: backend.background.stop()
        }

        StatusPill {
            id: status
            anchors.horizontalCenter: parent.horizontalCenter
            visible: win.expanded && !win.editing && !approval.visible && !prompt.visible
            width: Math.min(implicitWidth, widest)
            lines: moving ? 1 : 4
            readonly property bool answering: backend.continuous && !backend.dictating && !backend.hearingSpeech
                && !backend.routing && backend.message.length > 0
            moving: !answering && !backend.dictating && (backend.listening || backend.transcribing || backend.routing)
            text: answering ? backend.message : backend.listening && backend.dictating
                ? (backend.continuous
                    ? (!backend.preferences.values.privateMode && backend.dictatingInto
                        ? qsTr("Dictating into %1. Say “Done” to finish.").arg(backend.dictatingInto)
                        : qsTr("Dictating. Say “Done” to finish."))
                    : qsTr("Dictating…"))
                : backend.onCall ? qsTr("Listening for clear requests")
                : backend.listening ? qsTr("Listening…") : backend.transcribing ? qsTr("Transcribing…")
                : backend.routing ? qsTr("Opening…") : backend.message
        }

        IslandPanel {
            id: card
            opacity: providerMenu.confirming ? 0 : 1
            anchors.horizontalCenter: parent.horizontalCenter
            y: win.bottom ? panels.menuSpace : panels.pinnedSpace
            visible: win.editing && !approval.visible && !prompt.visible
            width: widest
            height: 50 + contextHeight
            readonly property var monitors: backend.editing && !backend.editingMeeting && !win.asking.needsAnswer ? backend.actions.monitors.items : []
            readonly property real contextHeight: (monitors.length ? watching.height + 6 : 0) + (contextRow.visible ? contextRow.implicitHeight + 8
                : answerContext.visible ? answerContext.height + 8 : 0)
            readonly property var currentAgent: backend.editingMeeting ? backend.meeting.assistant : backend.assistant
            LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
            LayoutMirroring.childrenInherit: true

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
                visible: backend.editing && win.asking.needsAnswer
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.margins: 10
                height: Math.min(answerLabel.implicitHeight, win.screen.height * 0.3)
                Label {
                    id: answerLabel
                    width: answerContext.availableWidth - 8
                    text: win.asking.question
                    textFormat: Text.PlainText
                    color: theme.foreground
                    font.pixelSize: theme.textSize
                    wrapMode: Text.Wrap
                }
            }
            RowLayout {
                id: contextRow
                visible: backend.editing && !win.asking.needsAnswer
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.margins: 8
                spacing: 4
                ProviderPicker {
                    id: providerMenu
                    plain: true
                    visible: !backend.editingMeeting && !!choices.length
                    placement: win.bottom ? "above" : "below"
                    popupGap: win.bottom ? 12 : card.height - 8 - height + 4
                    implicitHeight: 26
                    onConfirmingChanged: if (!confirming && backend.editing) request.focusInput()
                    Connections {
                        target: win.editorMenu
                        function onClosed() { if (backend.editing && !providerMenu.confirming) request.focusInput() }
                    }
                }
                IslandButton {
                    compact: true
                    visible: backend.editingMeeting
                    text: qsTr("Follow-ups")
                    enabled: win.canAskMeeting
                    onClicked: if (backend.meeting.ask("followUps")) backend.cancel()
                }
                IslandButton {
                    compact: true
                    visible: backend.editingMeeting
                    text: qsTr("Recap")
                    enabled: win.canAskMeeting
                    onClicked: if (backend.meeting.ask("recap")) backend.cancel()
                }
                Item { Layout.fillWidth: true }
                PresetPicker {
                    id: meetingPreset
                    plain: true
                    visible: backend.editingMeeting
                    placement: win.bottom ? "above" : "below"
                    popupGap: win.bottom ? 12 : card.height - 8 - height + 4
                    implicitHeight: 26
                    Layout.minimumWidth: 80
                }
                IslandButton {
                    compact: true
                    visible: !backend.editingMeeting && backend.preferences.values.annotations && !backend.preferences.values.privateMode
                    text: qsTr("Annotate")
                    symbol: "annotate"
                    onClicked: backend.toggleAnnotation()
                }
                IslandButton {
                    compact: true
                    visible: !backend.editingMeeting
                    text: qsTr("Dictate")
                    symbol: "keyboard"
                    onClicked: backend.dictate()
                }
            }
            RowLayout {
                visible: backend.editing
                anchors.fill: parent
                anchors.margins: 8
                anchors.topMargin: 8 + card.contextHeight
                spacing: 4

                RequestField {
                    id: request
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    prompt: win.asking.needsAnswer ? qsTr("Type Answer")
                        : backend.editingMeeting ? qsTr("Ask about this meeting") : qsTr("Ask Hexpert")
                    canSend: !backend.editingMeeting || win.canAskMeeting
                    onSubmitted: text => backend.submit(text)
                }

                IconButton {
                    visible: !!card.currentAgent.question
                    symbol: "chat"
                    text: qsTr("Show Last Answer")
                    onClicked: backend.replyRequested(card.currentAgent)
                }
                IconButton {
                    symbol: "settings"
                    text: qsTr("Settings")
                    onClicked: win.showSettings()
                }
                IconButton {
                    symbol: "power"
                    text: qsTr("Quit Hexpert")
                    onClicked: backend.requestQuit()
                }
            }
        }
    }
}
