import QtQuick

SettingsPicker {
    id: picker
    readonly property var prefs: backend.preferences
    readonly property var selected: prefs.presets.find(item => item.id === selection)
    Accessible.name: qsTr("Preset")
    selection: prefs.values.preset || ""
    model: [{value: "", label: qsTr("None")}].concat(prefs.presets.map(item => ({
        value: item.id, label: translatedName(item.id, item.name)
    })))
    onActivated: {
        prefs.setValue("preset", currentValue)
        currentIndex = Qt.binding(() => model.findIndex(item => item.value === selection))
    }

    function translatedName(id, fallback) {
        switch (id) {
        case "team-meeting": return qsTr("Team Meeting")
        case "one-on-one": return qsTr("One-on-One")
        case "sales-call": return qsTr("Sales Call")
        case "customer-interview": return qsTr("Customer Interview")
        case "investor-pitch": return qsTr("Investor Pitch")
        case "negotiation": return qsTr("Negotiation")
        case "job-interview": return qsTr("Job Interview")
        case "engineering-interview": return qsTr("Engineering Interview")
        case "hiring-interview": return qsTr("Hiring Interview")
        default: return fallback || ""
        }
    }
}
