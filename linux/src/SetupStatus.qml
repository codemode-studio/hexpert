import QtQuick

QtObject {
    readonly property var prefs: backend.preferences
    readonly property var store: prefs.modelStore

    function missing(page) {
        return backend.setup.missing.filter(need => pageOf(need) === page)
    }

    function pageOf(need) {
        switch (need) {
        case "provider": return "assistant"
        case "stopKey":
        case "accessibility": return "control"
        case "calendar": return "meetings"
        default: return "voice"
        }
    }

    function symbol(need) {
        switch (need) {
        case "hex":
        case "speechModel": return "wave"
        case "microphone": return "speech"
        case "provider": return "providers"
        case "stopKey": return "keyboard"
        case "accessibility": return "visible"
        default: return "history"
        }
    }

    function title(need) {
        switch (need) {
        case "hex": return "Hex"
        case "speechModel": return qsTr("Speech Model")
        case "microphone": return qsTr("Microphone")
        case "provider": return qsTr("No Provider On")
        case "stopKey": return qsTr("Stop Shortcut")
        case "accessibility": return qsTr("Accessibility")
        default: return qsTr("Calendar")
        }
    }

    function reason(need) {
        switch (need) {
        case "hex": return qsTr("Hears you and writes what you say. Install the hex command, or set hexPath in config.json.")
        case "speechModel":
            return store.problem ? store.problem
                : prefs.modelStatus === "error" ? qsTr("Could not list speech models.")
                : qsTr("Turns your voice into text on this computer.")
        case "microphone": return qsTr("Connect one so Hexpert can hear you.")
        case "provider": return qsTr("Turn one on below, or download the local model for simple commands.")
        case "stopKey": return qsTr("Hexpert can’t use your apps until Hyprland accepts Esc twice as the way to stop it.")
        case "accessibility": return qsTr("Lets Hexpert read your apps. Install at-spi2-core, then log in again.")
        default: return backend.calendar.problem || qsTr("Lets Hexpert find your next video call in an .ics file or a folder of them.")
        }
    }

    function line(page) {
        const needs = missing(page)
        if (needs.length > 1)
            return qsTr("%1 things to set up").arg(needs.length)
        switch (needs[0]) {
        case undefined: return ""
        case "hex": return qsTr("Install Hex")
        case "speechModel":
            return store.installing ? qsTr("Downloading speech model")
                : store.problem ? qsTr("Speech model didn’t download")
                : prefs.models.length ? qsTr("Choose a speech model")
                : qsTr("Download speech model")
        case "microphone": return qsTr("Connect a microphone")
        case "provider": return qsTr("Turn on a provider")
        case "stopKey": return qsTr("Fix the stop shortcut")
        case "accessibility": return qsTr("Install accessibility support")
        default: return qsTr("Choose a calendar")
        }
    }
}
