import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

RowLayout {
    id: setting
    required property string label
    property string symbol: ""
    property string logo: ""
    property string detail: ""
    property color tint: theme.foreground
    Layout.fillWidth: true
    Layout.leftMargin: 14
    Layout.rightMargin: 14
    Layout.minimumHeight: 51
    spacing: 10
    Glyph {
        visible: !!setting.symbol
        symbol: setting.symbol
        ink: setting.tint
    }
    ProviderLogo {
        visible: !!setting.logo
        provider: setting.logo
    }
    ColumnLayout {
        Layout.fillWidth: true
        Layout.topMargin: 10
        Layout.bottomMargin: 10
        spacing: 3
        Label {
            text: setting.label
            color: theme.foreground
            font.pixelSize: theme.textSize + 1
            Layout.fillWidth: true
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
        }
        Label {
            visible: !!setting.detail
            text: setting.detail
            color: Qt.alpha(theme.foreground, 0.74)
            font.pixelSize: Math.max(12, theme.textSize - 1)
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignLeft
            Layout.fillWidth: true
            wrapMode: Text.Wrap
        }
    }
}
