import QtQuick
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

    function problem(key, info) {
        if (!info)
            return ""
        const code = String(info.code || "")
        if (info.available) {
            if (key === "finder")
                return [
                    info.fileManager ? "" : info.fileManagerBlocked
                        ? qsTr("Reveal unavailable (default file manager is blocked or missing)")
                        : qsTr("Reveal unavailable (no default file manager)"),
                    info.archiver ? "" : qsTr("Zip unavailable (install bsdtar or zip)")
                ].filter(Boolean).join(" · ")
            if (key === "shortcuts" && Number(info.skipped || 0) > 0)
                return qsTr("Skipped %1 invalid launchers in ~/.config/hexpert/shortcuts.").arg(info.skipped)
            return ""
        }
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

    Heading { text: qsTr("Built-in Apps") }
    SettingsGroup {
        Repeater {
            model: page.items
            ColumnLayout {
                id: entry
                required property var modelData
                required property int index
                readonly property var info: page.statuses[modelData.key] || null
                readonly property bool active: Boolean(page.flags[modelData.key])
                readonly property string problem: active ? page.problem(modelData.key, info) : ""
                Layout.fillWidth: true
                spacing: 0

                SettingRule { visible: entry.index > 0 }
                SettingRow {
                    label: entry.modelData.name
                    symbol: entry.modelData.symbol
                    detail: entry.problem || entry.modelData.summary
                    SettingSwitch {
                        Accessible.name: entry.modelData.name
                        checked: entry.active
                        onToggled: {
                            if (!page.setIntegration(entry.modelData.key, checked))
                                checked = Qt.binding(() => entry.active)
                        }
                    }
                }
            }
        }
    }

    InlineText {
        visible: page.saveFailed
        text: qsTr("Could not save this change.")
    }
}
