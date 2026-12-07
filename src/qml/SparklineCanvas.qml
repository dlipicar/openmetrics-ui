import QtQuick
import Logos.Theme

Canvas {
    id: root

    property var points: []   // Array of { timestamp_ms, value_text }
    property color strokeColor: Theme.palette.primary
    property color fillColor: Qt.rgba(strokeColor.r, strokeColor.g, strokeColor.b, 0.16)

    implicitWidth: 220
    implicitHeight: 56

    onPointsChanged: requestPaint()
    onWidthChanged: requestPaint()
    onHeightChanged: requestPaint()

    onPaint: {
        const ctx = getContext("2d")
        ctx.clearRect(0, 0, width, height)
        if (!points || points.length < 2 || width <= 4 || height <= 4)
            return

        const vals = []
        for (let i = 0; i < points.length; ++i) {
            const v = Number(points[i].value_text !== undefined ? points[i].value_text : points[i].valueText)
            if (isFinite(v))
                vals.push(v)
        }
        if (vals.length < 2)
            return

        let minV = vals[0]
        let maxV = vals[0]
        for (let i = 1; i < vals.length; ++i) {
            if (vals[i] < minV) minV = vals[i]
            if (vals[i] > maxV) maxV = vals[i]
        }
        const span = (maxV - minV) > 0 ? (maxV - minV) : 1
        const pad = 4
        const drawW = width - 2 * pad
        const drawH = height - 2 * pad

        ctx.beginPath()
        for (let i = 0; i < vals.length; ++i) {
            const x = pad + (i / (vals.length - 1)) * drawW
            const y = pad + drawH - ((vals[i] - minV) / span) * drawH
            if (i === 0)
                ctx.moveTo(x, y)
            else
                ctx.lineTo(x, y)
        }
        ctx.strokeStyle = root.strokeColor
        ctx.lineWidth = 2
        ctx.stroke()

        ctx.lineTo(pad + drawW, pad + drawH)
        ctx.lineTo(pad, pad + drawH)
        ctx.closePath()
        ctx.fillStyle = root.fillColor
        ctx.fill()
    }
}
