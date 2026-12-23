import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

ColumnLayout {
    id: page
    readonly property var prefs: backend.preferences
    readonly property var flags: prefs.values.macIntegrations || ({})
    readonly property var statuses: backend.actions && backend.actions.integrations
        ? backend.actions.integrations : ({})
    readonly property bool windowActive: Window.active
    property bool saveFailed: false
    readonly property var items: [
        {
            key: "finder",
            name: qsTr("Files"),
            symbol: "knowledge",
            summary: qsTr("Open, organize, zip and trash files")
        },
        {
            key: "spotlight",
            name: qsTr("File Search"),
            symbol: "search",
            summary: qsTr("Find files by name or content")
        },
        {
            key: "contacts",
            name: qsTr("Contacts"),
            symbol: "person",
            summary: qsTr("Find emails and phone numbers")
        },
        {
            key: "mail",
            name: qsTr("Mail"),
            symbol: "presets",
            summary: qsTr("Draft emails in your default mail app")
        },
        {
            key: "messages",
            name: qsTr("Messages"),
            symbol: "chat",
            summary: qsTr("Draft messages in your messaging app")
        },
        {
            key: "shortcuts",
            name: qsTr("Shortcuts"),
            symbol: "bolt",
            summary: qsTr("Run desktop shortcuts with approval")
        }
    ]
    spacing: 10

    function refresh() {
        if (backend.actions && typeof backend.actions.refreshIntegrations === "function")
            backend.actions.refreshIntegrations()
    }

    function setIntegration(key, enabled) {
        const patch = {}
        patch[key] = enabled
        const ok = prefs.setValue("macIntegrations", patch)
        saveFailed = !ok
        return ok
    }

    function testIntegration(key) {
        if (backend.actions && typeof backend.actions.testIntegration === "function")
            backend.actions.testIntegration(key)
    }

    function statusDetail(key, info) {
        if (!info)
            return ""
        const available = Boolean(info.available)
        const code = info.code ? String(info.code) : ""
        if (available) {
            if (code && code !== "ready" && code !== "missing_optional")
                return ""
            if (key === "finder") {
                const parts = []
                if (info.fileManager) {
                    if (info.handler)
                        parts.push(qsTr("File manager: %1").arg(String(info.handler)))
                } else if (info.fileManagerBlocked) {
                    parts.push(qsTr("Reveal unavailable (default file manager is blocked or missing)"))
                } else {
                    parts.push(qsTr("Reveal unavailable (no default file manager)"))
                }
                if (!info.archiver)
                    parts.push(qsTr("Zip unavailable (install bsdtar or zip)"))
                return parts.join(" · ")
            }
            if (key === "contacts") {
                const count = Number(info.count || 0)
                if (count <= 0)
                    return ""
                return count === 1 ? qsTr("1 vCard file") : qsTr("%1 vCard files").arg(count)
            }
            if (key === "mail")
                return info.handler ? qsTr("Default app: %1").arg(String(info.handler)) : ""
            if (key === "messages") {
                const hasSms = Boolean(info.sms)
                const hasXmpp = Boolean(info.xmpp)
                const smsName = info.smsHandler ? String(info.smsHandler) : ""
                const xmppName = info.xmppHandler ? String(info.xmppHandler) : ""
                if (hasSms && hasXmpp && smsName && smsName === xmppName)
                    return qsTr("SMS & XMPP: %1").arg(smsName)
                const parts = []
                if (hasSms)
                    parts.push(smsName ? qsTr("SMS: %1").arg(smsName) : "SMS")
                else if (info.smsBlocked)
                    parts.push(qsTr("SMS handler blocked"))
                else
                    parts.push(qsTr("SMS unavailable"))
                if (hasXmpp)
                    parts.push(xmppName ? qsTr("XMPP: %1").arg(xmppName) : "XMPP")
                else if (info.xmppBlocked)
                    parts.push(qsTr("XMPP handler blocked"))
                else
                    parts.push(qsTr("XMPP unavailable"))
                return parts.join(" · ")
            }
            if (key === "shortcuts") {
                const count = Number(info.count || 0)
                const skipped = Number(info.skipped || 0)
                if (count <= 0)
                    return ""
                const text = count === 1 ? qsTr("1 shortcut") : qsTr("%1 shortcuts").arg(count)
                return skipped > 0 ? text + " · " + qsTr("%1 skipped").arg(skipped) : text
            }
            return ""
        }
        if (code === "ready" || code === "missing_optional")
            return ""
        if (code === "home_unavailable")
            return qsTr("Check that your home folder is readable.")
        if (code === "contacts_dir_missing")
            return qsTr("Add .vcf files to ~/.local/share/hexpert/contacts.")
        if (code === "contacts_dir_unsafe")
            return qsTr("Contacts folder has unsafe ownership or permissions.")
        if (code === "contacts_no_files")
            return qsTr("No readable .vcf files in ~/.local/share/hexpert/contacts.")
        if (code === "contacts_invalid")
            return qsTr("No valid vCard entries found in ~/.local/share/hexpert/contacts.")
        if (code === "mail_no_handler")
            return qsTr("Set a default mailto handler in your desktop settings.")
        if (code === "mail_handler_blocked")
            return qsTr("Default mailto handler is blocked or missing.")
        if (code === "messages_no_handler")
            return qsTr("Set a default sms or xmpp handler in your desktop settings.")
        if (code === "messages_handler_blocked")
            return qsTr("Default messaging handler is blocked or missing.")
        if (code === "shortcuts_dir_missing")
            return qsTr("Add .desktop launchers to ~/.config/hexpert/shortcuts.")
        if (code === "shortcuts_dir_unsafe")
            return qsTr("Shortcuts folder has unsafe ownership or permissions.")
        if (code === "shortcuts_no_files")
            return qsTr("No .desktop files in ~/.config/hexpert/shortcuts.")
        if (code === "shortcuts_none_valid") {
            const skipped = Number(info.skipped || 0)
            return skipped > 0
                ? qsTr("No valid shortcuts in ~/.config/hexpert/shortcuts (%1 skipped).").arg(skipped)
                : qsTr("No valid shortcuts in ~/.config/hexpert/shortcuts.")
        }
        return ""
    }

    Component.onCompleted: if (visible) refresh()
    onVisibleChanged: if (visible) refresh()
    onWindowActiveChanged: if (windowActive && visible) refresh()

    Connections {
        target: page.prefs
        function onChanged() { page.saveFailed = false }
    }

    RowLayout {
        Layout.fillWidth: true
        Heading { text: qsTr("Desktop Integrations") }
        ActionButton {
            text: qsTr("Refresh")
            onClicked: page.refresh()
        }
    }

    SettingsGroup {
        Repeater {
            model: page.items
            ColumnLayout {
                id: entry
                required property var modelData
                required property int index
                readonly property var info: page.statuses[modelData.key] || null
                readonly property bool hasInfo: info !== null && info !== undefined
                readonly property bool active: Boolean(page.flags[modelData.key])
                readonly property bool available: Boolean(info && info.available)
                readonly property bool testing: Boolean(info && info.testing)
                readonly property string code: info && info.code ? String(info.code) : ""
                readonly property bool blocked: !available
                    && (code === "mail_handler_blocked" || code === "messages_handler_blocked")
                readonly property bool limited: available && code === "missing_optional"
                readonly property string detailText: page.statusDetail(modelData.key, info)
                readonly property string resultText: info && info.result ? String(info.result) : ""
                readonly property bool showResult: active && !!resultText && resultText !== detailText
                Layout.fillWidth: true
                spacing: 0

                SettingRule { visible: entry.index > 0 }
                SettingRow {
                    label: entry.modelData.name
                    symbol: entry.modelData.symbol
                    detail: entry.modelData.summary
                    Label {
                        visible: entry.hasInfo
                        text: entry.testing ? qsTr("Testing…")
                            : entry.blocked ? qsTr("Blocked")
                            : !entry.available ? qsTr("Unavailable")
                            : !entry.active ? qsTr("Off")
                            : entry.limited ? qsTr("Limited")
                            : qsTr("Available")
                        textFormat: Text.PlainText
                        font.pixelSize: Math.max(12, theme.textSize - 1)
                        color: !entry.available || !entry.active
                            ? Qt.alpha(theme.foreground, 0.6)
                            : Qt.alpha(theme.foreground, 0.8)
                    }
                    ActionButton {
                        text: qsTr("Test")
                        enabled: entry.active && !entry.testing
                        Accessible.name: qsTr("Test %1").arg(entry.modelData.name)
                        onClicked: page.testIntegration(entry.modelData.key)
                    }
                    SettingSwitch {
                        Accessible.name: entry.modelData.name
                        checked: entry.active
                        onToggled: {
                            if (!page.setIntegration(entry.modelData.key, checked))
                                checked = Qt.binding(() => entry.active)
                        }
                    }
                }
                InlineText {
                    visible: !!entry.detailText
                    Layout.leftMargin: 14
                    Layout.rightMargin: 14
                    Layout.bottomMargin: entry.showResult ? 4 : 10
                    font.pixelSize: Math.max(12, theme.textSize - 1)
                    color: Qt.alpha(theme.foreground, 0.72)
                    text: entry.detailText
                }
                InlineText {
                    visible: entry.showResult
                    Layout.leftMargin: 14
                    Layout.rightMargin: 14
                    Layout.bottomMargin: 10
                    font.pixelSize: Math.max(12, theme.textSize - 1)
                    text: entry.resultText
                }
            }
        }
    }

    InlineText {
        visible: page.saveFailed
        text: qsTr("Could not update integration settings.")
    }

    InlineText {
        text: qsTr("Test checks local availability without sending messages, creating drafts, moving files or running shortcuts. Turning an integration off removes its tools.")
    }
}
