import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Templates as T

GlassPanel {
    id: card
    required property var agent
    property bool embedded: false
    property bool followingUp: false
    property bool engaged: false
    property int offset: 0
    property int providerIndex: 0
    property bool revealed: false
    property bool full: false
    readonly property bool hovered: cardHover.hovered
    readonly property string answer: masked ? "" : current.answer || ""
    readonly property var formatted: replyText.format(answer)
    readonly property string bodyHtml: full ? formatted.html : formatted.preview
    readonly property string noteText: formatted.note
    readonly property bool hasNote: !masked && noteText.length > 0
    readonly property bool hasError: !masked && !!(current.error || "")
    readonly property bool hasLearned: !masked && (entry.learned || []).length > 0
    readonly property bool longAnswer: Boolean(formatted.folded)
    readonly property bool masked: backend.preferences.values.privateMode && !revealed
    readonly property var entry: agent.cards[offset] || agent.cards[0] || ({})
    readonly property var replies: entry.responses || []
    readonly property var current: replies[providerIndex] || replies[0] || ({})
    readonly property bool latest: offset === 0
    readonly property bool expanded: embedded || isMeeting || revealed || engaged || followingUp || !latest || Boolean(entry.stopped)
    readonly property int inset: 16
    readonly property real maximumWidth: Screen.width > 0 ? Math.min(420, Math.max(260, Screen.width - 20)) : 420
    readonly property real maxScrollHeight: Screen.height > 0 ? Math.min(360, Math.max(120, Screen.height * 0.42)) : 360
    readonly property bool isMeeting: agent === backend.meeting.assistant || backend.meeting.active
    readonly property bool userBusy: backend.editing || backend.hearingSpeech || backend.transcribing || backend.routing
        || backend.actions.pending || backend.choices.length > 0 || backend.control.pending || backend.placement.dragging
    readonly property bool localDone: !card.entry.stopped && !card.hasError && card.current.id === "local"
    readonly property bool completed: !card.agent.busy && (Boolean(card.current.done) || Boolean(card.entry.stopped))
        && (Boolean(card.entry.stopped) || !!card.current.answer || !!card.current.error || card.hasLearned)
    readonly property bool shouldAutoDismiss: !card.embedded && card.visible
        && !card.isMeeting && !card.masked && !card.revealed && card.latest && !card.full && !card.engaged
        && !card.hovered && card.completed && card.agent.queuedCount === 0 && !card.userBusy

    signal dismiss()
    signal followUp()
    signal submitted(string text)

    function resetScroll() {
        if (scroll.contentItem instanceof Flickable)
            (scroll.contentItem as Flickable).contentY = 0
    }
    function responseTime(seconds) {
        return seconds < 0.001 ? "<1ms" : seconds < 1 ? Math.round(seconds * 1000) + "ms"
            : seconds.toLocaleString(Qt.locale(translator.language), "f", 1) + "s"
    }
    onAgentChanged: { offset = 0; providerIndex = 0; revealed = false; full = false; resetScroll() }
    onVisibleChanged: if (!visible) { revealed = false; engaged = false; offset = 0 }
    onOffsetChanged: { providerIndex = 0; full = false; resetScroll() }
    onProviderIndexChanged: { full = false; resetScroll() }
    Connections {
        target: card.agent
        function onRequested() {
            card.revealed = false
            card.engaged = false
            card.full = false
            card.offset = 0
            card.providerIndex = 0
            card.resetScroll()
        }
    }

    color: embedded ? Qt.alpha(theme.foreground, 0.05) : theme.panelBackground
    border.color: !embedded && backend.placement && backend.placement.willAttach ? theme.accent : theme.border
    implicitWidth: expanded || hasError || hasLearned || hasNote || longAnswer ? maximumWidth
        : Math.min(maximumWidth, Math.ceil(probe.implicitWidth) + 2 * inset + 1)
    implicitHeight: body.implicitHeight
    LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true

    HoverHandler {
        id: cardHover
        onHoveredChanged: if (!hovered && !card.embedded) leaving.restart()
    }
    // Waits a moment, so the controls don't flicker when the pointer brushes past the edge.
    Timer {
        id: leaving
        interval: 350
        onTriggered: if (!card.hovered && !card.followingUp) card.engaged = false
    }
    onFollowingUpChanged: if (!followingUp) leaving.restart()
    Timer {
        running: card.shouldAutoDismiss
        interval: card.entry.stopped || card.localDone ? 3000
            : replyText.autoDismissDelayMs(card.current.answer || card.current.error || "", card.hasError)
        onTriggered: if (card.shouldAutoDismiss) card.dismiss()
    }
    Label {
        id: probe
        visible: false
        textFormat: Text.RichText
        text: card.expanded ? "" : card.bodyHtml
        font.pixelSize: theme.textSize + 1
    }

    component Grab: OverlayDragArea {
        enabled: !card.embedded
        onClicked: if (!dragged) card.engaged = true
        cursorShape: dragged ? Qt.ClosedHandCursor : card.expanded ? Qt.OpenHandCursor : Qt.PointingHandCursor
    }
    Grab {}

    ColumnLayout {
        id: body
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 0

        RowLayout {
            visible: card.expanded
            Layout.fillWidth: true
            Layout.leftMargin: card.inset
            Layout.rightMargin: 8
            Layout.topMargin: 8
            spacing: 7
            Glyph {
                visible: Boolean(backend.preferences.values.privateMode)
                symbol: "lock"
                implicitWidth: 15
                ink: Qt.alpha(theme.foreground, 0.76)
            }
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                Layout.minimumHeight: 26
                verticalAlignment: Text.AlignVCenter
                horizontalAlignment: Text.AlignLeft
                textFormat: Text.PlainText
                text: card.masked ? "" : card.entry.question || ""
                elide: Text.ElideRight
                maximumLineCount: 1
                color: Qt.alpha(theme.foreground, 0.76)
                font.pixelSize: theme.textSize
                font.weight: Font.Medium
            }
            IconButton {
                visible: !card.embedded
                symbol: "close"
                text: qsTr("Dismiss")
                onClicked: card.dismiss()
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.leftMargin: card.inset
            Layout.rightMargin: 4
            Layout.topMargin: card.expanded ? 4 : 12
            Layout.bottomMargin: showFull.visible ? 4 : 12
            visible: !!card.bodyHtml || card.hasNote || card.hasLearned || card.hasError
            implicitHeight: Math.min(blocksColumn.implicitHeight, card.maxScrollHeight)

            PanelScroll {
                id: scroll
                anchors.fill: parent
                ColumnLayout {
                    id: blocksColumn
                    width: Math.max(0, scroll.availableWidth - card.inset + 4)
                    spacing: 8
                    Label {
                        visible: !!text
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        textFormat: Text.RichText
                        text: card.bodyHtml
                        wrapMode: Text.Wrap
                        font.pixelSize: theme.textSize + 1
                        lineHeight: 1.28
                        color: theme.foreground
                    }
                    Rectangle {
                        visible: card.hasNote
                        Layout.fillWidth: true
                        implicitHeight: noteRow.implicitHeight + 14
                        color: Qt.alpha(theme.foreground, 0.05)
                        border.color: Qt.alpha(theme.foreground, 0.1)
                        border.width: 1
                        radius: Math.min(8, theme.radius)

                        RowLayout {
                            id: noteRow
                            anchors.fill: parent
                            anchors.margins: 7
                            spacing: 7
                            Glyph {
                                symbol: "note"
                                ink: Qt.alpha(theme.foreground, 0.72)
                                Layout.alignment: Qt.AlignTop
                                Layout.topMargin: 2
                                implicitWidth: 15
                                implicitHeight: 15
                            }
                            Label {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                textFormat: Text.PlainText
                                text: card.noteText
                                wrapMode: Text.Wrap
                                font.pixelSize: theme.textSize
                                lineHeight: 1.24
                                color: Qt.alpha(theme.foreground, 0.78)
                            }
                        }
                    }

                    Repeater {
                        model: card.masked ? [] : card.entry.learned || []
                        InlineText {
                            required property string modelData
                            text: qsTr("Learned %1").arg(modelData)
                            maximumLineCount: 3
                            elide: Text.ElideRight
                        }
                    }

                    RowLayout {
                        visible: card.hasError
                        spacing: 8
                        Glyph {
                            Layout.alignment: Qt.AlignTop
                            symbol: "warning"
                            ink: theme.warning
                        }
                        InlineText {
                            text: card.masked ? "" : card.current.error || ""
                            color: theme.foreground
                            maximumLineCount: 5
                            elide: Text.ElideRight
                        }
                    }
                }
            }
            Grab { visible: !card.expanded }
        }

        ActionButton {
            id: showFull
            visible: card.longAnswer
            Layout.leftMargin: card.inset - leftPadding
            Layout.bottomMargin: 8
            text: card.full ? qsTr("Show less") : qsTr("Show full reply")
            subtle: true
            onClicked: { card.full = !card.full; card.resetScroll() }
        }

        RowLayout {
            visible: card.expanded
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.bottomMargin: 8
            spacing: 4
            Repeater {
                model: card.masked ? 0 : card.replies.length
                T.Button {
                    id: chip
                    required property int index
                    readonly property var reply: card.replies[index] || ({})
                    readonly property bool selected: index === card.providerIndex
                    leftPadding: 8
                    rightPadding: 8
                    implicitHeight: 26
                    implicitWidth: implicitContentWidth + leftPadding + rightPadding
                    Accessible.name: reply.provider || ""
                    onClicked: card.providerIndex = index
                    background: Rectangle {
                        radius: height / 2
                        color: Qt.alpha(theme.foreground, chip.selected ? 0.12 : chip.hovered ? 0.08 : 0)
                        border.color: chip.visualFocus ? theme.accent : "transparent"
                    }
                    contentItem: Row {
                        spacing: 5
                        ProviderLogo {
                            anchors.verticalCenter: parent.verticalCenter
                            provider: chip.reply.id || ""
                        }
                        Label {
                            anchors.verticalCenter: parent.verticalCenter
                            visible: !!text
                            text: card.entry.stopped ? qsTr("Stopped")
                                : chip.reply.firstWords >= 0 ? card.responseTime(chip.reply.firstWords) : ""
                            textFormat: Text.PlainText
                            color: Qt.alpha(theme.foreground, chip.selected ? 1 : 0.76)
                            font.pixelSize: theme.textSize
                        }
                    }
                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                }
            }
            Item { Layout.fillWidth: true }
            IconButton {
                visible: card.agent.cards.length > 1
                symbol: "back"
                text: qsTr("Previous Question")
                enabled: card.offset + 1 < card.agent.cards.length
                onClicked: card.offset++
            }
            Label {
                visible: card.agent.cards.length > 1
                text: qsTr("%1 of %2").arg(card.agent.cards.length - card.offset).arg(card.agent.cards.length)
                color: Qt.alpha(theme.foreground, 0.76)
                font.pixelSize: theme.textSize
            }
            IconButton {
                visible: card.agent.cards.length > 1
                symbol: "chevron"
                text: qsTr("Next Question")
                enabled: card.offset > 0
                onClicked: card.offset--
            }
        }

        RequestField {
            id: followUpField
            visible: !card.embedded && card.expanded && !card.masked
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.bottomMargin: 8
            prompt: backend.meeting.active ? qsTr("Ask about this meeting") : qsTr("Ask a follow-up")
            editing: card.followingUp
            onEditRequested: card.followUp()
            onSubmitted: text => card.submitted(text)
        }

        Flow {
            visible: card.embedded
            Layout.fillWidth: true
            Layout.leftMargin: card.inset
            Layout.rightMargin: card.inset
            Layout.bottomMargin: 14
            spacing: 6
            ActionButton {
                visible: card.masked
                text: qsTr("Show Reply")
                primary: true
                onClicked: card.revealed = true
            }
            ActionButton {
                visible: card.latest && card.agent.busy
                primary: true
                text: qsTr("Stop")
                onClicked: card.agent.stop()
            }
            ActionButton {
                visible: card.latest && !card.masked && !card.agent.busy
                text: qsTr("Retry")
                onClicked: card.agent.retry()
            }
            ActionButton {
                visible: !card.masked && !!card.current.answer
                text: qsTr("Copy to Clipboard")
                onClicked: backend.copyText(card.current.answer)
            }
        }
    }
}
