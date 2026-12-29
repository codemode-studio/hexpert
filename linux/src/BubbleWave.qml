import QtQuick

Item {
    id: wave
    property bool listening: false
    property bool hearing: false
    property bool transcribing: false
    property bool working: false
    property bool ignoring: false
    readonly property bool reducedMotion: Boolean(Application.styleHints.accessibility?.motionPreference)
    readonly property var tint: {
        const mixed = [["#7de8ff", "#8f7dff", "#2eb5eb", "#6b54f0", glow], ["#9b8cff", "#d07bff", "#7a4dff", "#b02fe6", Math.max(thinking, toil)],
            ["#ffd584", "#ffa550", "#ffa12e", "#e96a10", rest], ["#ff8668", "#ff4a78", "#ff4632", "#d4184c", speaking]]
        return mixed.reduce((colors, state) => colors.map((color, i) => Qt.tint(color, Qt.alpha(state[i], state[4]))),
            ["#cfdcf0", "#d3d2ee", "#93a4c2", "#7d87b0"])
    }
    readonly property real unit: 90 / 88 * 38 / 604
    property real glow: listening ? 1 : 0
    property real speaking: hearing ? 1 : 0
    property real thinking: transcribing ? 1 : 0
    property real toil: working && !hearing && !transcribing ? 1 : 0
    readonly property real sway: reducedMotion ? 0 : toil
    property real swing: 0
    property real rest: ignoring && !hearing && !transcribing ? 1 : 0
    property real breath: 0
    property real angle: 0
    readonly property real speed: {
        const states = [[0.8, glow], [3.6, thinking], [2.6, toil], [0.6, rest], [1.6 + volume * 3, speaking]]
        return states.reduce((speed, state) => speed + (state[0] - speed) * state[1], 0)
    }
    property vector3d voice: Qt.vector3d(0, 0, 0)
    property real sweep: 0
    readonly property real volume: speaking * Math.max(voice.x, voice.y, voice.z)
    Behavior on glow { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
    Behavior on speaking { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
    Behavior on thinking { NumberAnimation { duration: 200; easing.type: Easing.OutCubic } }
    Behavior on toil {
        id: settling
        NumberAnimation { duration: settling.targetValue ? 700 : 300; easing.type: Easing.OutCubic }
    }
    Behavior on rest {
        id: resting
        NumberAnimation { duration: wave.reducedMotion ? 0 : resting.targetValue ? 600 : 300; easing.type: Easing.OutCubic }
    }
    function lean(lag) { return sway * Math.sin(swing - lag * sway) }
    transform: Rotation { origin.x: 45; origin.y: 63.5; angle: 4 * wave.lean(0) }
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
    Timer {
        interval: wave.speaking > 0 || wave.thinking > 0 || wave.toil > 0 ? 33 : 50
        repeat: true
        running: wave.visible && !wave.reducedMotion && wave.speed > 0
        onTriggered: wave.angle += interval / 1000 * wave.speed
    }
    Image {
        anchors.fill: parent
        source: "qrc:/bubble-shadow.png"
        mipmap: true
    }
    BubbleGlass {
        anchors.fill: parent
        unit: wave.unit
        near: wave.tint[0]
        far: wave.tint[1]
        edge: wave.tint[3]
        volume: wave.volume
        angle: wave.angle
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
                return Qt.tint(wave.tint[2], Qt.alpha(wave.tint[3], Math.max(0, Math.min(1, y / 18.4 + 0.5))))
            }
            readonly property real awake: modelData.height * (1 + wave.speaking * (reach - 1))
            readonly property real rise: wave.reducedMotion ? 0.4 : 0.5 - 0.5 * Math.cos(wave.breath - index * 0.75)
            readonly property real asleep: 62 + rise * (index === 1 ? 130 : 70)
            width: 62 * wave.unit
            height: (awake + wave.rest * (asleep - awake)) * wave.unit
            x: wave.width / 2 + ((index - 1) * 116 + wave.lean(0.9 + index * 0.25) * 24) * wave.unit - width / 2
            y: (wave.height - height) / 2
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
