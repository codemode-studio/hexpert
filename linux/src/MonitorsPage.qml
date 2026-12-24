import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Templates as T

ColumnLayout {
    id: page
    readonly property var monitors: backend.actions.monitors
    readonly property bool masked: backend.preferences.values.privateMode
    property string expanded: ""
    property date now: new Date()
    spacing: 10

    function span(minutes) {
        if (minutes % 1440 === 0)
            return qsTr("%1 d").arg((minutes / 1440).toLocaleString(Qt.locale(), "f", 0))
        if (minutes % 60 === 0)
            return qsTr("%1 h").arg((minutes / 60).toLocaleString(Qt.locale(), "f", 0))
        return qsTr("%1 min").arg(minutes.toLocaleString(Qt.locale(), "f", 0))
    }

    function rhythm(entry) {
        if (entry.kind === "once")
            return entry.at.toLocaleString(Qt.locale(), Locale.ShortFormat)
        if (entry.kind !== "daily")
            return qsTr("Every %1").arg(span(entry.minutes))
        const time = new Date(2000, 0, 1, entry.hour, entry.minute).toLocaleTimeString(Qt.locale(), Locale.ShortFormat)
        const days = entry.weekdays.slice().sort()
        if (!days.length || days.length === 7)
            return qsTr("Every day at %1").arg(time)
        if (days.join() === "2,3,4,5,6")
            return qsTr("Weekdays at %1").arg(time)
        return qsTr("%1 at %2").arg(days.map(day => Qt.locale().dayName(day - 1, Locale.ShortFormat)).join(", ")).arg(time)
    }

    function overdue(entry) {
        return entry.paused && entry.kind === "once" && entry.at <= now
    }

    function next(entry) {
        if (entry.due)
            return qsTr("Due now")
        if (entry.paused)
            return overdue(entry) ? qsTr("Time passed") : qsTr("Paused")
        const minutes = Math.max(1, Math.ceil((entry.nextCheck - now) / 60000))
        const unit = minutes < 120 ? 1 : minutes < 2880 ? 60 : 1440
        const left = span(Math.round(minutes / unit) * unit)
        return (entry.kind === "window" ? qsTr("Next check in %1") : qsTr("Next run in %1")).arg(left)
    }

    function about(entry) {
        if (entry.kind !== "window")
            return entry.task
        const sign = (entry.disappears ? qsTr("When “%1” is no longer shown in %2") : qsTr("When “%1” is shown in %2")).arg(entry.sign).arg(entry.app)
        return entry.task ? sign + ": " + entry.task : sign
    }

    Timer {
        interval: 10000
        repeat: true
        running: page.visible && page.monitors.entries.length > 0
        triggeredOnStart: true
        onTriggered: page.now = new Date()
    }
    Connections {
        target: page.monitors
        function onEntriesChanged() { page.now = new Date() }
    }

    Heading { visible: !page.monitors.entries.length; text: qsTr("Nothing is being watched or scheduled") }
    InlineText {
        visible: !page.monitors.entries.length
        text: qsTr("Ask Hexpert, like “Tell me when this build finishes” or “Every weekday at 9, summarize my inbox”.")
    }
    SettingsGroup {
        visible: page.monitors.entries.length > 0
        Repeater {
            model: page.monitors.entries
            ColumnLayout {
                id: item
                required property var modelData
                required property int index
                readonly property string title: page.masked
                    ? (modelData.kind === "window" ? qsTr("Watched window") : qsTr("Scheduled task")) : modelData.title
                Layout.fillWidth: true
                spacing: 0
                SettingRule { visible: item.index > 0 }
                RowLayout {
                    Layout.fillWidth: true
                    Layout.margins: 14
                    spacing: 10
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        Label {
                            Layout.fillWidth: true
                            text: item.title
                            color: theme.foreground
                            font.pixelSize: theme.textSize + 1
                            textFormat: Text.PlainText
                            horizontalAlignment: Text.AlignLeft
                            wrapMode: Text.Wrap
                        }
                        InlineText {
                            id: about
                            visible: !page.masked
                            text: page.about(item.modelData)
                            color: Qt.alpha(theme.foreground, 0.74)
                            maximumLineCount: page.expanded === item.modelData.id ? 1000 : 2
                            elide: Text.ElideRight
                        }
                        Flow {
                            Layout.fillWidth: true
                            Layout.topMargin: 2
                            spacing: 8
                            Label {
                                text: page.rhythm(item.modelData) + " · " + page.next(item.modelData)
                                color: Qt.alpha(theme.foreground, 0.74)
                                font.pixelSize: Math.max(12, theme.textSize - 1)
                                textFormat: Text.PlainText
                            }
                            Label {
                                visible: !!text
                                text: ({succeeded: qsTr("Succeeded"), failed: qsTr("Failed"), stopped: qsTr("Stopped")})[item.modelData.result] || ""
                                color: item.modelData.result === "failed" ? theme.warning : Qt.alpha(theme.foreground, 0.74)
                                font.pixelSize: Math.max(12, theme.textSize - 1)
                                leftPadding: 6
                                rightPadding: 6
                                background: Rectangle {
                                    radius: Math.min(4, theme.radius)
                                    color: item.modelData.result === "failed" ? Qt.alpha(theme.warning, 0.14) : Qt.alpha(theme.foreground, 0.08)
                                }
                            }
                        }
                    }
                    SettingSwitch {
                        Accessible.name: item.title
                        enabled: !item.modelData.due && !page.overdue(item.modelData)
                        checked: !item.modelData.paused
                        onToggled: page.monitors.setPaused(item.modelData.id, !checked)
                    }
                    ActionButton {
                        id: more
                        subtle: true
                        leftPadding: 6
                        Accessible.name: qsTr("Actions for %1").arg(item.title)
                        contentItem: Glyph { symbol: "more" }
                        onClicked: {
                            actions.entry = item.modelData
                            actions.canExpand = about.visible && (about.truncated || page.expanded === item.modelData.id)
                            const corner = more.mapToItem(page, mirrored ? 0 : width - actions.width, height + 4)
                            actions.popup(page, corner.x, corner.y)
                        }
                    }
                }
            }
        }
    }
    InlineText { visible: page.monitors.entries.length > 0; text: qsTr("Ask Hexpert to add or change one.") }

    component Choice: T.MenuItem {
        id: choice
        implicitWidth: implicitContentWidth + leftPadding + rightPadding
        implicitHeight: visible ? Math.max(34, implicitContentHeight + 14) : 0
        leftPadding: 10
        rightPadding: 10
        hoverEnabled: true
        opacity: enabled ? 1 : 0.5
        contentItem: Label {
            text: choice.text
            color: theme.foreground
            textFormat: Text.PlainText
            font.pixelSize: theme.textSize
            verticalAlignment: Text.AlignVCenter
            horizontalAlignment: Text.AlignLeft
        }
        background: Rectangle {
            radius: Math.min(theme.radius, 6)
            color: choice.highlighted ? Qt.alpha(theme.accent, 0.18) : "transparent"
        }
    }
    T.Menu {
        id: actions
        property var entry: ({})
        property bool canExpand: false
        width: 190
        implicitHeight: contentItem.implicitHeight + 2 * padding
        margins: 10
        padding: 5
        background: PopupBackground { radius: Math.min(12, theme.radius) }
        contentItem: ListView {
            LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
            LayoutMirroring.childrenInherit: true
            implicitHeight: contentHeight
            model: actions.contentModel
            interactive: false
            currentIndex: actions.currentIndex
        }
        Choice {
            text: actions.entry.kind === "window" ? qsTr("Check Now") : qsTr("Run Now")
            enabled: !actions.entry.due && !(actions.entry.paused && actions.entry.kind === "window")
            onTriggered: page.monitors.runNow(actions.entry.id)
        }
        Choice {
            visible: actions.canExpand
            text: page.expanded === actions.entry.id ? qsTr("Show Less") : qsTr("Show Full Task")
            onTriggered: page.expanded = page.expanded === actions.entry.id ? "" : actions.entry.id
        }
        Choice {
            text: qsTr("Delete")
            onTriggered: page.monitors.stop(actions.entry.id)
        }
    }
}
