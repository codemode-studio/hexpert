import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T

// Connected providers in the order they answer. Drag a handle, or focus it and use the arrow keys.
SettingsGroup {
    id: list
    required property var providers
    required property bool editable
    readonly property int rowHeight: Math.max(62, Math.round(theme.textSize * 4.2))
    property int from: -1
    property int target: -1
    property real offset: 0
    property string moved: ""
    signal opened(string id)
    signal reordered(var ids)

    function move(index, to) {
        if (to < 0 || to >= providers.length || to === index)
            return
        const ids = providers.map(item => item.id)
        moved = ids[index]
        ids.splice(to, 0, ids.splice(index, 1)[0])
        reordered(ids)
    }

    Repeater {
        model: list.providers
        Item {
            id: row
            required property var modelData
            required property int index
            readonly property bool dragging: list.from === index
            readonly property int place: dragging ? list.target
                : list.from < 0 ? index
                : index > list.from && index <= list.target ? index - 1
                : index < list.from && index >= list.target ? index + 1 : index
            Layout.fillWidth: true
            implicitHeight: list.rowHeight
            z: dragging ? 1 : 0
            transform: Translate {
                y: row.dragging ? list.offset : (row.place - row.index) * list.rowHeight
                Behavior on y {
                    enabled: list.from >= 0 && !row.dragging
                    NumberAnimation { duration: 180; easing.type: Easing.OutQuint }
                }
            }
            Rectangle {
                anchors.fill: parent
                radius: Math.max(0, theme.radius - 2)
                color: row.dragging ? Qt.tint(theme.panelBackground, Qt.alpha(theme.foreground, 0.12))
                    : Qt.alpha(theme.foreground, open.hovered || open.visualFocus ? 0.05 : 0)
                border.color: open.visualFocus ? theme.accent : row.dragging ? Qt.alpha(theme.foreground, 0.18) : "transparent"
            }
            Rectangle {
                visible: row.index > 0 && list.from < 0
                anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: 82 }
                height: 1
                color: Qt.alpha(theme.foreground, 0.1)
            }
            RowLayout {
                anchors.fill: parent
                spacing: 0
                Item {
                    id: handle
                    visible: list.providers.length > 1
                    Layout.preferredWidth: 36
                    Layout.fillHeight: true
                    activeFocusOnTab: list.editable
                    opacity: !list.editable ? 0.25 : grip.containsMouse || row.dragging || activeFocus ? 1 : 0.5
                    Accessible.role: Accessible.Button
                    Accessible.name: qsTr("Move %1").arg(row.modelData.name)
                    Accessible.focusable: true
                    Keys.onUpPressed: if (list.editable) list.move(row.index, row.index - 1)
                    Keys.onDownPressed: if (list.editable) list.move(row.index, row.index + 1)
                    Component.onCompleted: if (list.moved === row.modelData.id) {
                        list.moved = ""
                        forceActiveFocus(Qt.TabFocusReason)
                    }
                    Rectangle {
                        anchors { fill: parent; margins: 8 }
                        radius: Math.min(6, theme.radius)
                        color: "transparent"
                        border.color: handle.activeFocus ? theme.accent : "transparent"
                    }
                    Grid {
                        anchors.centerIn: parent
                        columns: 2
                        spacing: 4
                        Repeater {
                            model: 6
                            Rectangle { width: 3; height: 3; radius: theme.radius > 0 ? 1.5 : 0; color: theme.foreground }
                        }
                    }
                    MouseArea {
                        id: grip
                        property real start: 0
                        anchors.fill: parent
                        enabled: list.editable
                        hoverEnabled: true
                        preventStealing: true
                        cursorShape: row.dragging ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                        onPressed: event => {
                            start = mapToItem(list, event.x, event.y).y
                            list.offset = 0
                            list.target = row.index
                            list.from = row.index
                        }
                        onPositionChanged: event => {
                            if (!row.dragging)
                                return
                            const moved = mapToItem(list, event.x, event.y).y - start
                            list.offset = Math.max(-row.index * list.rowHeight,
                                Math.min((list.providers.length - 1 - row.index) * list.rowHeight, moved))
                            list.target = row.index + Math.round(list.offset / list.rowHeight)
                        }
                        onReleased: {
                            const to = list.target
                            list.from = -1
                            list.move(row.index, to)
                            list.moved = ""
                        }
                        onCanceled: list.from = -1
                    }
                }
                T.AbstractButton {
                    id: open
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    leftPadding: handle.visible ? 0 : 14
                    rightPadding: 14
                    hoverEnabled: true
                    Accessible.name: row.modelData.name
                    Accessible.description: entry.status.summary
                    onClicked: list.opened(row.modelData.id)
                    contentItem: RowLayout {
                        spacing: 12
                        ProviderEntry { id: entry; Layout.fillWidth: true; spec: row.modelData }
                        AnswersFirst { visible: row.place === 0 && list.providers.length > 1 }
                        Glyph { symbol: "chevron"; implicitWidth: 15; rotation: open.mirrored ? 180 : 0; opacity: 0.6 }
                    }
                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                }
            }
        }
    }
}
