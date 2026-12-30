import QtQuick
import QtQuick.Controls

Button {
    id: root
    property int buttonSize: 52
    property color fill: "#f7f7f7"
    property color pressedFill: "#eeeeee"
    property color stroke: "#ffffff"
    property color foreground: "#151515"

    width: buttonSize
    height: buttonSize
    padding: 0
    required property string iconName
    Accessible.name: text
    ToolTip.visible: hovered
    ToolTip.delay: 600
    ToolTip.text: text

    contentItem: Item {
        Canvas {
            anchors.centerIn: parent
            width: 28
            height: 28
            readonly property string symbol: root.iconName
            onSymbolChanged: requestPaint()
            onPaint: {
                const ctx = getContext("2d")
                ctx.reset()
                ctx.strokeStyle = root.foreground
                ctx.lineWidth = 2
                ctx.lineCap = "round"
                ctx.lineJoin = "round"
                ctx.beginPath()
                if (symbol === "send") {
                    ctx.moveTo(14, 20)
                    ctx.lineTo(14, 8)
                    ctx.moveTo(9, 13)
                    ctx.lineTo(14, 8)
                    ctx.lineTo(19, 13)
                } else if (symbol === "save") {
                    ctx.lineWidth = 2.6
                    ctx.moveTo(4, 14)
                    ctx.lineTo(11, 21)
                    ctx.lineTo(24, 7)
                } else if (symbol === "stop") {
                    ctx.fillStyle = root.foreground
                    ctx.roundedRect(6, 6, 16, 16, 3, 3)
                    ctx.fill()
                    return
                } else if (symbol === "menu") {
                    for (let y = 8; y <= 20; y += 6) {
                        ctx.moveTo(4, y)
                        ctx.lineTo(24, y)
                    }
                } else if (symbol === "dashedChat") {
                    // Leave the lower-left sector open for the bubble tail.
                    const step = Math.PI / 6
                    for (let i = 0; i < 10; ++i) {
                        const start = (i + 5.5) * step
                        ctx.beginPath()
                        ctx.arc(14, 14, 10.5, start, start + step / 2)
                        ctx.stroke()
                    }
                    ctx.beginPath()
                    ctx.moveTo(5, 19.25)
                    ctx.lineTo(3.75, 24.25)
                    ctx.lineTo(8.75, 23)
                } else if (symbol === "compose") {
                    ctx.moveTo(14, 5)
                    ctx.lineTo(8, 5)
                    ctx.quadraticCurveTo(4, 5, 4, 9)
                    ctx.lineTo(4, 20)
                    ctx.quadraticCurveTo(4, 24, 8, 24)
                    ctx.lineTo(19, 24)
                    ctx.quadraticCurveTo(23, 24, 23, 20)
                    ctx.lineTo(23, 14)
                    ctx.moveTo(10, 18)
                    ctx.lineTo(11, 14)
                    ctx.lineTo(21, 4)
                    ctx.bezierCurveTo(23, 2, 26, 5, 24, 7)
                    ctx.lineTo(14, 17)
                    ctx.closePath()
                } else if (symbol === "settings") {
                    ctx.translate(14, 14)
                    for (let i = 0; i < 8; ++i) {
                        ctx.lineTo(-2.6, -8)
                        ctx.lineTo(-1.8, -11)
                        ctx.lineTo(1.8, -11)
                        ctx.lineTo(2.6, -8)
                        ctx.rotate(Math.PI / 4)
                    }
                    ctx.closePath()
                    ctx.moveTo(3.5, 0)
                    ctx.arc(0, 0, 3.5, 0, Math.PI * 2)
                }
                ctx.stroke()
            }
        }
    }
    background: Rectangle {
        radius: root.buttonSize / 2
        color: root.down ? root.pressedFill : root.fill
        border.color: root.stroke
        border.width: 1
    }
}
