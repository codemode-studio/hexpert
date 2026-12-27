import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

SettingsSheet {
    id: sheet
    readonly property var prefs: backend.preferences
    property var automatic: []
    property bool saveFailed: false

    function save() {
        const own = []
        for (let i = 0; i < words.count; ++i) {
            const word = words.get(i)
            const term = word.term.trim()
            if (term)
                own.push({term: term, soundsLike: word.misheard.split(",").map(text => text.trim()).filter(text => text)})
        }
        saveFailed = !prefs.setValue("vocabulary", own)
        if (!saveFailed)
            close()
    }

    function addWord() {
        words.append({term: "", misheard: ""})
        list.positionViewAtEnd()
        list.itemAtIndex(words.count - 1)?.field.forceActiveFocus()
    }

    onOpened: if (!words.count) addWord()
    onAboutToShow: {
        saveFailed = false
        automatic = prefs.automaticVocabulary()
        words.clear()
        for (const word of prefs.values.vocabulary)
            words.append({term: word.term, misheard: (word.soundsLike || []).join(", ")})
    }

    ListModel { id: words }

    contentItem: ColumnLayout {
        spacing: 12
        LayoutMirroring.enabled: Qt.locale(translator.language).textDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        RowLayout {
            Heading { text: qsTr("Vocabulary"); font.pixelSize: theme.textSize + 5 }
            ActionButton { text: qsTr("Cancel"); onClicked: sheet.close() }
            ActionButton { primary: true; text: qsTr("Save"); onClicked: sheet.save() }
        }
        InlineText {
            visible: sheet.saveFailed
            text: qsTr("Could not save vocabulary.")
        }
        RowLayout {
            spacing: 8
            InlineText { Layout.fillWidth: false; Layout.preferredWidth: 160; text: qsTr("Word") }
            InlineText { text: qsTr("Misheard As, Separated by Commas") }
        }
        ListView {
            id: list
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 8
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: words
            ScrollBar.vertical: PanelScrollBar {}
            delegate: RowLayout {
                id: row
                required property int index
                required property string term
                required property string misheard
                width: list.width - 10
                spacing: 8
                readonly property alias field: wordField
                PanelField {
                    id: wordField
                    Layout.preferredWidth: 160
                    Accessible.name: qsTr("Word")
                    text: row.term
                    onTextEdited: words.setProperty(row.index, "term", text)
                    Component.onCompleted: cursorPosition = 0
                }
                PanelField {
                    Layout.fillWidth: true
                    Accessible.name: qsTr("Misheard As, Separated by Commas")
                    text: row.misheard
                    onTextEdited: words.setProperty(row.index, "misheard", text)
                    Component.onCompleted: cursorPosition = 0
                }
                ActionButton {
                    text: qsTr("Remove")
                    Accessible.name: qsTr("Remove %1").arg(row.term)
                    onClicked: words.remove(row.index)
                }
            }
            footer: ColumnLayout {
                width: list.width - 10
                spacing: 10
                ActionButton {
                    Layout.topMargin: words.count ? 8 : 0
                    text: qsTr("Add Word")
                    onClicked: sheet.addWord()
                }
                SettingsGroup {
                    visible: sheet.automatic.length > 0
                    DisclosureRow {
                        id: added
                        label: qsTr("Added Automatically")
                        onClicked: expanded = !expanded
                    }
                    InlineText {
                        visible: added.expanded
                        Layout.margins: 14
                        Layout.topMargin: 0
                        text: sheet.automatic.join(", ")
                    }
                }
            }
        }
    }
}
