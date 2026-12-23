import QtQuick

SettingRow {
    id: row
    required property string action
    property bool invalid: false
    readonly property bool registered: Boolean(backend.preferences.values.shortcutsEnabled)
    detail: invalid ? qsTr("Use a unique shortcut with Ctrl, Alt or Super, a function key, or a right-side modifier.") : ""
    ActionButton {
        visible: !row.registered
        text: qsTr("Turn On Shortcuts")
        onClicked: backend.preferences.setValue("shortcutsEnabled", true)
    }
    ActionButton {
        id: binding
        visible: row.registered
        property bool capturing: false
        property int heldKey: 0
        property int heldScan: 0
        property int heldCount: 0
        property bool tainted: false
        function isModifier(key) {
            return [Qt.Key_Control, Qt.Key_Alt, Qt.Key_AltGr, Qt.Key_Meta, Qt.Key_Super_L, Qt.Key_Super_R, Qt.Key_Shift].includes(key)
        }
        function clearHeld() { heldKey = 0; heldScan = 0; heldCount = 0; tainted = false }
        Accessible.name: row.label
        text: capturing ? qsTr("Press keys…") : backend.desktop.labels[row.action] || ""
        primary: capturing
        onClicked: { forceActiveFocus(); capturing = !capturing; clearHeld(); row.invalid = false }
        onActiveFocusChanged: if (!activeFocus) { capturing = false; clearHeld() }
        Keys.onShortcutOverride: event => event.accepted = capturing
        Keys.onPressed: event => {
            if (!capturing) return
            event.accepted = true
            if (event.isAutoRepeat) return
            if (isModifier(event.key)) {
                heldCount += 1
                if (heldCount === 1 && !tainted) { heldKey = event.key; heldScan = event.nativeScanCode }
                else { heldKey = 0; heldScan = 0; tainted = true }
                return
            }
            capturing = false
            clearHeld()
            row.invalid = event.key !== Qt.Key_Escape && !backend.desktop.assign(row.action, event.key, event.modifiers, event.nativeScanCode)
        }
        Keys.onReleased: event => {
            if (!capturing) return
            event.accepted = true
            if (event.isAutoRepeat || !isModifier(event.key)) return
            heldCount = Math.max(0, heldCount - 1)
            const matched = heldKey !== 0 && (heldKey === event.key || (heldScan !== 0 && heldScan === event.nativeScanCode))
            if (matched && !tainted && heldCount === 0) {
                const key = heldKey, scan = heldScan
                capturing = false
                clearHeld()
                row.invalid = !backend.desktop.assign(row.action, key, 0, scan)
            } else if (heldCount === 0) clearHeld()
        }
    }
}
