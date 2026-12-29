import QtQuick

Canvas {
    id: glass
    required property real unit
    required property color near
    required property color far
    required property color edge
    property real volume: 0
    property real angle: 0
    readonly property string hexagon: "M512 196C524 196 536 199 546 205L768 333C789 345 802 367 802 392L802 632C802 657 789 679 768 691L546 819C525 831 499 831 478 819L256 691C235 679 222 657 222 632L222 392C222 367 235 345 256 333L478 205C488 199 500 196 512 196Z"
    onNearChanged: requestPaint()
    onFarChanged: requestPaint()
    onVolumeChanged: requestPaint()
    onAngleChanged: requestPaint()
    onPaint: {
        const ctx = getContext("2d")
        ctx.reset()
        ctx.translate(width / 2, height / 2)
        ctx.scale(unit, unit)
        ctx.translate(-512, -513)
        ctx.path = hexagon
        ctx.save()
        ctx.clip()
        const base = ctx.createLinearGradient(400, 196, 624, 831)
        base.addColorStop(0, "white")
        base.addColorStop(1, Qt.tint("white", Qt.alpha(far, 0.22)))
        ctx.fillStyle = base
        ctx.fillRect(210, 184, 604, 652)
        const light = (color, start, radius, opacity) => {
            const cx = 512 + Math.cos(angle + start) * 275, cy = 513 + Math.sin(angle + start) * 275
            const glow = ctx.createRadialGradient(cx, cy, 0, cx, cy, radius)
            glow.addColorStop(0, Qt.alpha(color, opacity))
            glow.addColorStop(0.45, Qt.alpha(color, opacity * 0.6))
            glow.addColorStop(1, Qt.alpha(color, 0))
            ctx.fillStyle = glow
            ctx.fillRect(210, 184, 604, 652)
        }
        light(far, 0.86, 430 + volume * 160, 0.92 + volume * 0.08)
        light(near, 3.95 + 0.5 * Math.sin(angle * 0.6), 360 + volume * 150, 0.85 + volume * 0.15)
        ctx.strokeStyle = Qt.rgba(1, 1, 1, 0.29)
        for (const line of [70, 46, 26, 12]) {
            ctx.lineWidth = line
            ctx.path = hexagon
            ctx.stroke()
        }
        ctx.strokeStyle = Qt.rgba(1, 1, 1, 0.95)
        ctx.lineWidth = 22
        ctx.lineCap = "round"
        ctx.path = "M276 436L276 404C276 382 286 368 304 358L470 262"
        ctx.stroke()
        ctx.restore()
        ctx.strokeStyle = Qt.alpha(edge, 0.45)
        ctx.lineWidth = 10
        ctx.path = hexagon
        ctx.stroke()
    }
}
