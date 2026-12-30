import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A provider's logo and name, with how it's doing underneath.
RowLayout {
    id: entry
    required property var spec
    property int tile: 34
    property int nameSize: theme.textSize + 1
    property int summaryLines: 1
    readonly property ProviderStatus status: ProviderStatus { spec: entry.spec }
    spacing: 12
    ProviderTile {
        provider: entry.spec.id
        Layout.preferredWidth: entry.tile
        Layout.preferredHeight: entry.tile
    }
    ColumnLayout {
        Layout.fillWidth: true
        spacing: 1
        Label {
            Layout.fillWidth: true
            text: entry.spec.name
            color: theme.foreground
            font.pixelSize: entry.nameSize
            font.weight: Font.DemiBold
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignLeft
            elide: Text.ElideRight
        }
        Label {
            Layout.fillWidth: true
            visible: !!text
            text: entry.status.summary
            color: entry.status.problem ? theme.warning : Qt.alpha(theme.foreground, 0.7)
            font.pixelSize: Math.max(12, theme.textSize - 1)
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            maximumLineCount: entry.summaryLines
            elide: Text.ElideRight
        }
    }
}
