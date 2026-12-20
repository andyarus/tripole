import QtQuick

Item {
    id: plot
    required property var record
    required property var previous
    required property var wave
    required property var overlay
    required property real low
    required property real high
    property real leftMark
    property real rightMark
    property real span: high - low
    property real margin: 70
    property real chart: width - margin - 24
    signal zoom(real center, real factor)
    function xFor(us) { return margin + (us - low) * chart / span }
    function timeAt(x) { return Math.min(high, Math.max(low, low + (x - margin) / chart * span)) }
    function ms(us, digits) { return (us / 1000).toFixed(digits).replace(".", ",") }
    onWaveChanged: scope.requestPaint()
    onOverlayChanged: scope.requestPaint()
    onRecordChanged: scope.requestPaint()
    onPreviousChanged: scope.requestPaint()
    onLowChanged: scope.requestPaint()
    onHighChanged: scope.requestPaint()
    Canvas {
        id: scope
        anchors.fill: parent
        onPaint: {
            const c = getContext("2d")
            c.reset()
            c.clearRect(0, 0, width, height)
            if (!plot.record || !plot.wave || !plot.chart) return
            const dec = plot.span <= 400 ? 3 : plot.span < 15000 ? 2 : 1
            const left = plot.margin, right = left + plot.chart, bottom = height - 31
            const band = (bottom - 38) * 0.175
            const zero = bottom - 6
            const topAmps = 38 + band * 3 + 10
            const colors = ["#008579", "#3369cb", "#bd6818"]
            function line(x1,y1,x2,y2,color,weight) {
                c.beginPath(); c.moveTo(x1,y1); c.lineTo(x2,y2)
                c.lineWidth = weight; c.strokeStyle = color; c.stroke()
            }
            function label(txt,x,y,col,bold,align) {
                c.fillStyle = col
                c.font = (bold ? "bold 13px " : "12px ") + "sans-serif"
                c.textAlign = align || "center"
                c.fillText(txt,x,y)
            }
            for (let i = 0; i <= 8; i++) {
                let x = left + plot.chart * i / 8
                line(x,30,x,bottom,"#e1e9ef",1)
                label(plot.ms(plot.low + plot.span*i/8,dec),x,bottom+20,"#526b80",false,i===8?"right":"center")
            }
            label("мс",28,bottom+20,"#577086",true)
            for (let i = 0; i < 3; i++) {
                const y = 38 + band * (i+0.5)
                c.fillStyle = ["#def3ee","#e7eefd","#fff0de"][i]
                c.fillRect(15,y-13,28,26)
                label("ABC"[i],29,y+5,colors[i],true)
                line(left,y+band*0.5,right,y+band*0.5,"#e8edf1",1)
            }
            const yAt = amps => zero - (zero - topAmps) * amps / 15
            for (let amps = 0; amps <= 15; amps += 5) {
                const y = yAt(amps)
                line(left,y,right,y,"#e6edf2",1)
                label(amps===15?"15 А":String(amps),43,y+4,"#456078",false,"right")
            }
            c.save()
            c.beginPath(); c.rect(left,29,plot.chart,bottom-28); c.clip()
            function contacts(r,prior) {
                for (let i=0; i<3; i++) {
                    const yOn = 38 + band * (i + 0.2)
                    const yOff = 38 + band * (i + 0.8)
                    let y = r.plan.operation === "open" ? yOn : yOff
                    c.beginPath(); c.moveTo(plot.xFor(0), y)
                    for (const e of r.report.edges) {
                        if (e[1] !== "ABC"[i]) continue
                        const x = plot.xFor(e[0])
                        c.lineTo(x,y)
                        y = e[2] ? yOn : yOff
                        c.lineTo(x,y)
                    }
                    c.lineTo(right,y)
                    c.strokeStyle = prior ? "#8f83b9" : colors[i]
                    c.lineWidth = prior ? 2 : 2.7; c.stroke()
                }
            }
            function current(data, prior) {
                const n = data.bins
                const dx = plot.chart / n
                const col = j => left + dx * (j+0.5)
                // Both extrema per bin, including a spike shorter than one pixel.
                c.beginPath()
                c.moveTo(left,yAt(data.min[0]))
                for (let j=0; j<n; j++) {
                    c.lineTo(col(j),yAt(data.min[j]))
                    c.lineTo(col(j),yAt(data.max[j]))
                }
                c.lineTo(right,yAt(data.max[n-1]))
                c.strokeStyle = prior ? "#8262be" : "#087b96"
                c.lineWidth = prior ? 2.2 : 1.9
                c.stroke()
                if (!prior) {
                    c.lineTo(right,zero); c.lineTo(left,zero); c.closePath()
                    let grad = c.createLinearGradient(0,topAmps,0,zero)
                    grad.addColorStop(0,"#8ad7dd"); grad.addColorStop(1,"#edf8fb")
                    c.globalAlpha = 0.6; c.fillStyle = grad; c.fill(); c.globalAlpha = 1
                }
            }
            if (plot.previous && plot.overlay) {
                c.setLineDash([6,5]); contacts(plot.previous,true); current(plot.overlay,true); c.setLineDash([])
            }
            contacts(plot.record,false)
            current(plot.wave,false)
            c.restore()
        }
    }
    Repeater {
        model: 2
        delegate: Item {
            required property int index
            property real value: index === 0 ? plot.leftMark : plot.rightMark
            property color ink: index === 0 ? "#253f5b" : "#694ab0"
            x: plot.xFor(value); y: 1; height: plot.height-31
            visible: value >= plot.low && value <= plot.high
            Rectangle { width: 1.5; height: parent.height - 23; y: 23; color: parent.ink; opacity: 0.78 }
            Rectangle {
                x: {
                    let a = plot.xFor(plot.leftMark), b = plot.xFor(plot.rightMark)
                    let end = Math.max(2*width+6, Math.min(plot.width, b+width-3))
                    let start = Math.max(0, Math.min(end-2*width-6, a-width+3))
                    return parent.index === 0 ? start - a : end - width - b
                }
                width: valueLabel.implicitWidth + 15; height: 24; radius: 5
                color: parent.ink
                LabelText {
                    id: valueLabel; anchors.centerIn: parent; color: "white"; font.bold: true
                    text: (index === 0 ? "T1   " : "T2   ") + plot.ms(value,3)
                    font.pixelSize: 12
                }
            }
        }
    }
    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.SizeHorCursor
        property bool first: false
        onPressed: mouse => {
            first = mouse.x <= (plot.xFor(plot.leftMark) + plot.xFor(plot.rightMark))/2
            moveMark(mouse.x)
        }
        onPositionChanged: mouse => { if (pressed) moveMark(mouse.x) }
        function moveMark(x) {
            const t = Math.round(plot.timeAt(x))
            if (first) plot.leftMark = Math.min(plot.rightMark, t)
            else plot.rightMark = Math.max(plot.leftMark, t)
        }
        onWheel: event => plot.zoom(plot.timeAt(event.x), event.angleDelta.y > 0 ? 0.65 : 1.55)
    }
}
