import QtQuick
import QtQuick.Controls

Label {
    text: qsTr("Answers first")
    color: theme.accent
    font.pixelSize: Math.max(11, theme.textSize - 2)
    font.weight: Font.DemiBold
    leftPadding: 9
    rightPadding: leftPadding
    topPadding: 3
    bottomPadding: topPadding
    background: Rectangle {
        radius: theme.radius > 0 ? height / 2 : 0
        color: Qt.alpha(theme.accent, 0.14)
    }
}
