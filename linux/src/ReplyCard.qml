import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

GlassPanel {
    id: card
    required property var agent
    property bool embedded: false
    property int offset: 0
    property int providerIndex: 0
    property bool revealed: false
    property bool full: false
    property bool autoDismiss: !embedded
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
    readonly property real targetWidth: Screen.width > 0 ? Math.min(490, Math.max(260, Screen.width - 20)) : 490
    readonly property real contentWidth: Math.max(0, (card.width > 0 ? card.width : card.targetWidth) - 28)
    readonly property real maxScrollHeight: Screen.height > 0 ? Math.min(360, Math.max(120, Screen.height * 0.42)) : 360
    readonly property bool isMeeting: agent === backend.meeting.assistant || backend.meeting.active
    readonly property bool userBusy: backend.editing || backend.hearingSpeech || backend.transcribing || backend.routing
        || backend.actions.pending || backend.choices.length > 0 || backend.control.pending || backend.placement.dragging
    readonly property bool localDone: !card.entry.stopped && !card.hasError
        && card.current.provider === qsTr("On Device")
    readonly property bool completed: !card.agent.busy && (Boolean(card.current.done) || Boolean(card.entry.stopped))
        && (Boolean(card.entry.stopped) || !!card.current.answer || !!card.current.error || card.hasLearned)
    readonly property bool shouldAutoDismiss: card.autoDismiss && !card.embedded && card.visible
        && !card.isMeeting && !card.masked && !card.revealed && card.latest && !card.full
        && !card.hovered && card.completed && card.agent.queuedCount === 0 && !card.userBusy
    readonly property bool shortReply: !!bodyHtml && !longAnswer && !hasNote && !hasError && !hasLearned
        && answer.length <= 120 && !bodyHtml.includes("<br>")
    readonly property real controlsWidth: {
        const buttons = [showReplyButton, primaryActionButton, retryButton, copyButton]
        let total = 0
        let count = 0
        for (let i = 0; i < buttons.length; ++i) {
            if (buttons[i].visible) {
                total += buttons[i].implicitWidth
                ++count
            }
        }
        return count > 0 ? total + (count - 1) * 6 : 0
    }
    readonly property bool inlineControls: card.shortReply && card.contentWidth > 0
        && card.controlsWidth > 0
        && (shortProbe.implicitWidth + card.controlsWidth + 12 <= card.contentWidth)

    onAgentChanged: { offset = 0; providerIndex = 0; revealed = false; full = false; resetScroll() }
    onVisibleChanged: if (!visible) revealed = false
    function resetScroll() {
        if (scroll.contentItem instanceof Flickable)
            (scroll.contentItem as Flickable).contentY = 0
    }
    onOffsetChanged: { revealed = false; providerIndex = 0; full = false; resetScroll() }
    onProviderIndexChanged: { full = false; resetScroll() }
    Connections {
        target: card.agent
        function onRequested() {
            card.revealed = false
            card.full = false
            card.offset = 0
            card.providerIndex = 0
            card.resetScroll()
        }
    }
    signal dismiss()
    signal followUp()

    color: embedded ? Qt.alpha(theme.foreground, 0.05) : theme.panelBackground
    border.color: !embedded && backend.placement && backend.placement.willAttach ? theme.accent : theme.border
    implicitWidth: targetWidth
    implicitHeight: body.implicitHeight + 28
    LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true

    HoverHandler {
        id: cardHover
    }

    Timer {
        running: card.shouldAutoDismiss
        interval: card.entry.stopped || card.localDone ? 3000
            : replyText.autoDismissDelayMs(card.current.answer || card.current.error || "", card.hasError)
        onTriggered: if (card.shouldAutoDismiss) card.dismiss()
    }

    Label {
        id: shortProbe
        visible: false
        textFormat: Text.RichText
        text: card.shortReply ? card.bodyHtml : ""
        font.pixelSize: theme.textSize + 1
    }

    ColumnLayout {
        id: body
        anchors.fill: parent
        anchors.margins: 14
        spacing: 9

        RowLayout {
            Layout.fillWidth: true
            ActionButton {
                visible: card.agent.cards.length > 1
                text: "‹"
                Accessible.name: qsTr("Previous Question")
                enabled: card.offset + 1 < card.agent.cards.length
                onClicked: card.offset++
            }
            ActionButton {
                visible: card.agent.cards.length > 1
                text: "›"
                Accessible.name: qsTr("Next Question")
                enabled: card.offset > 0
                onClicked: card.offset--
            }
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                font.pixelSize: theme.textSize
                font.weight: Font.DemiBold
                color: theme.foreground
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignLeft
                text: card.current.provider || ""
                elide: Text.ElideRight
                OverlayDragArea { enabled: !card.embedded }
            }
            Label {
                font.pixelSize: Math.max(12, theme.textSize - 1)
                color: Qt.alpha(theme.foreground, 0.75)
                Layout.minimumWidth: 0
                Layout.maximumWidth: Math.max(60, card.contentWidth * 0.36)
                textFormat: Text.PlainText
                elide: Text.ElideRight
                text: card.entry.stopped ? qsTr("Stopped")
                    : card.latest && !card.current.done && card.agent.busy && card.agent.activity ? card.agent.activity
                    : card.current.firstWords >= 0 ? qsTr("%1 s to first words").arg(card.current.firstWords.toFixed(2))
                    : card.latest && !card.current.done && card.agent.busy ? qsTr("Thinking…") : ""
            }
            Label {
                visible: card.latest && card.agent.queuedCount > 0
                Layout.minimumWidth: 0
                Layout.maximumWidth: Math.max(60, card.contentWidth * 0.28)
                font.pixelSize: theme.textSize
                color: theme.foreground
                textFormat: Text.PlainText
                elide: Text.ElideRight
                text: qsTr("Queued · %1").arg(card.agent.queuedCount)
            }
            ActionButton {
                visible: !card.embedded
                text: qsTr("Dismiss")
                subtle: true
                onClicked: card.dismiss()
            }
        }

        RowLayout {
            visible: card.replies.length > 1
            Layout.fillWidth: true
            Repeater {
                model: card.replies.length > 1 ? card.replies.length : 0
                ActionButton {
                    required property int index
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.preferredWidth: 1
                    text: card.replies[index]?.provider || ""
                    primary: index === card.providerIndex
                    onClicked: card.providerIndex = index
                }
            }
        }

        InlineText {
            visible: !card.masked && !!card.entry.question
            text: card.masked ? "" : card.entry.question || ""
            maximumLineCount: 3
            elide: Text.ElideRight
        }

        GridLayout {
            id: contentAndControls
            Layout.fillWidth: true
            columns: card.inlineControls ? 2 : 1
            columnSpacing: 12
            rowSpacing: 9

            PanelScroll {
                id: scroll
                Layout.fillWidth: true
                Layout.alignment: card.inlineControls ? Qt.AlignVCenter : Qt.AlignTop
                Layout.preferredHeight: card.inlineControls
                    ? Math.max(26, blocksColumn.implicitHeight)
                    : Math.min(Math.max(26, blocksColumn.implicitHeight), card.maxScrollHeight)
                ScrollBar.vertical.policy: card.inlineControls ? ScrollBar.AlwaysOff : ScrollBar.AsNeeded
                visible: !!card.bodyHtml || card.hasNote || card.hasLearned || card.hasError

                ColumnLayout {
                    id: blocksColumn
                    width: Math.max(0, scroll.availableWidth - (card.inlineControls ? 0 : 12))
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

                    InlineText {
                        text: card.masked ? "" : card.current.error || ""
                        visible: !!text
                        maximumLineCount: 5
                        elide: Text.ElideRight
                    }
                }
            }

            ActionButton {
                visible: card.longAnswer
                text: card.full ? qsTr("Show less") : qsTr("Show full reply")
                subtle: true
                onClicked: { card.full = !card.full; card.resetScroll() }
            }

            Flow {
                id: controlsFlow
                Layout.fillWidth: !card.inlineControls
                Layout.preferredWidth: card.inlineControls ? card.controlsWidth : -1
                Layout.alignment: card.inlineControls ? (Qt.AlignVCenter | Qt.AlignRight) : Qt.AlignLeft
                spacing: 6

                ActionButton {
                    id: showReplyButton
                    visible: card.masked
                    width: !card.inlineControls && controlsFlow.width > 0 ? Math.min(implicitWidth, controlsFlow.width) : implicitWidth
                    text: qsTr("Show Reply")
                    primary: true
                    onClicked: card.revealed = true
                }
                ActionButton {
                    id: primaryActionButton
                    visible: card.latest && (!card.masked || card.agent.busy)
                    width: !card.inlineControls && controlsFlow.width > 0 ? Math.min(implicitWidth, controlsFlow.width) : implicitWidth
                    primary: true
                    text: card.agent.busy ? qsTr("Stop") : qsTr("Follow Up")
                    onClicked: card.agent.busy ? card.agent.stop() : card.followUp()
                }
                ActionButton {
                    id: retryButton
                    visible: card.latest && !card.masked && !card.agent.busy
                    width: !card.inlineControls && controlsFlow.width > 0 ? Math.min(implicitWidth, controlsFlow.width) : implicitWidth
                    text: qsTr("Retry")
                    onClicked: card.agent.retry()
                }
                ActionButton {
                    id: copyButton
                    visible: !card.masked && !!card.current.answer
                    width: !card.inlineControls && controlsFlow.width > 0 ? Math.min(implicitWidth, controlsFlow.width) : implicitWidth
                    text: qsTr("Copy to Clipboard")
                    onClicked: backend.copyText(card.current.answer)
                }
            }
        }
    }
}
