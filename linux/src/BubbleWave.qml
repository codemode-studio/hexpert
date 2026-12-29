import QtQuick

Item {
    id: wave
    property bool listening: false
    property bool hearing: false
    property bool transcribing: false
    property bool working: false
    property bool ignoring: false
    readonly property bool reducedMotion: Boolean(Application.styleHints.accessibility?.motionPreference)
    readonly property color red: Qt.rgba(1, 0.41, 0.38, 1)
    readonly property real unit: 90 / 88 * 38 / 604
    property real glow: listening ? 1 : 0
    property real speaking: hearing ? 1 : 0
    property real thinking: transcribing ? 1 : 0
    property real sway: working && !hearing && !transcribing && !reducedMotion ? 1 : 0
    property real swing: 0
    property real rest: ignoring && !hearing && !transcribing ? 1 : 0
    property real breath: 0
    property vector3d voice: Qt.vector3d(0, 0, 0)
    property real sweep: 0
    readonly property real volume: speaking * Math.max(voice.x, voice.y, voice.z)
    Behavior on glow { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
    Behavior on speaking { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
    Behavior on thinking { NumberAnimation { duration: 200; easing.type: Easing.OutCubic } }
    Behavior on sway {
        id: settling
        NumberAnimation { duration: settling.targetValue ? 700 : 300; easing.type: Easing.OutCubic }
    }
    Behavior on rest {
        id: resting
        NumberAnimation { duration: wave.reducedMotion ? 0 : resting.targetValue ? 600 : 300; easing.type: Easing.OutCubic }
    }
    function lean(lag) { return sway * Math.sin(swing - lag * sway) }
    transform: Rotation { origin.x: 45; origin.y: 63; angle: 4 * wave.lean(0) }
    implicitWidth: 90
    implicitHeight: 86

    Timer {
        interval: 33
        repeat: true
        running: wave.visible && (wave.hearing || wave.speaking > 0)
        onTriggered: wave.voice = backend.voice()
    }
    NumberAnimation on sweep {
        running: wave.visible && wave.thinking > 0
        from: -0.32
        to: 1.48
        duration: 860
        loops: Animation.Infinite
    }
    Timer {
        interval: 33
        repeat: true
        running: wave.visible && wave.sway > 0
        onRunningChanged: if (running) wave.swing = 0
        onTriggered: wave.swing += interval / 2400 * 2 * Math.PI
    }
    Timer {
        interval: 33
        repeat: true
        running: wave.visible && wave.rest > 0 && !wave.reducedMotion
        onRunningChanged: if (running) wave.breath = 0
        onTriggered: wave.breath += interval / 4200 * 2 * Math.PI
    }
    Image {
        anchors.fill: parent
        source: "qrc:/bubble-glow.png"
        mipmap: true
        opacity: Math.max(0.7 * wave.glow, wave.speaking * (0.7 + wave.volume * 0.3)) * (1 - wave.rest)
        scale: 1 + wave.volume * 0.05
        visible: opacity > 0
    }
    Image {
        anchors.fill: parent
        source: "qrc:/bubble-glow-ignoring.png"
        mipmap: true
        opacity: 0.7 * wave.glow * wave.rest
        visible: opacity > 0
    }
    Image {
        anchors.fill: parent
        source: "qrc:/bubble-glass.png"
        mipmap: true
    }
    Repeater {
        model: [{height: 180, band: "y"}, {height: 304, band: "x"}, {height: 180, band: "z"}]
        Rectangle {
            id: bar
            required property var modelData
            required property int index
            readonly property real loudness: Math.pow(wave.voice[modelData.band], 2)
            readonly property real reach: 0.5 + loudness * (index === 1 ? 0.75 : 1.1)
            readonly property real light: Math.max(0, 1 - Math.abs(wave.sweep - index / 2) / 0.45)
            function shade(y) {
                const at = Math.max(0, Math.min(1, y / 18.4 + 0.5))
                const blue = Qt.rgba(0.18 + 0.24 * at, 0.71 - 0.38 * at, 0.92 + 0.02 * at, 1)
                return Qt.tint(blue, Qt.alpha(wave.red, wave.speaking))
            }
            readonly property real awake: modelData.height * (1 + wave.speaking * (reach - 1))
            readonly property real rise: wave.reducedMotion ? 0.4 : 0.5 - 0.5 * Math.cos(wave.breath - index * 0.75)
            readonly property real asleep: 62 + rise * (index === 1 ? 130 : 70)
            width: 62 * wave.unit
            height: (awake + wave.rest * (asleep - awake)) * wave.unit
            x: wave.width / 2 + ((index - 1) * 116 + wave.lean(0.9 + index * 0.25) * 24) * wave.unit - width / 2
            y: wave.height / 2 - 0.9 - height / 2
            radius: width / 2
            antialiasing: true
            opacity: 1 - wave.thinking * 0.65 * (1 - light)
            gradient: Gradient {
                GradientStop { position: 0; color: bar.shade(-bar.height / 2) }
                GradientStop { position: 1; color: bar.shade(bar.height / 2) }
            }
        }
    }
}
