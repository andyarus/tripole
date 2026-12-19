import QtQuick

// Иллюстрация привязана ко времени дискретных событий. Аналоговых данных в кадре нет.
Item {
    id: analog
    property var sample
    readonly property bool available: sample?.transfer === "complete"
    readonly property var span: windowFor(sample)
    readonly property color amperes: "#79B7FF"
    readonly property color travel: "#58E3BF"
    readonly property var inks: ["#58E3BF", "#79B7FF", "#FFBB71"]
    readonly property real leftEdge: 46
    readonly property real rightEdge: width - 52
    readonly property real pointer: hover.containsMouse && hover.mouseX >= leftEdge &&
                                    hover.mouseX <= rightEdge ? hover.mouseX : -1

    function windowFor(rec) {
        if (rec?.transfer !== "complete" || rec.result?.observation !== "complete" ||
                !(rec.window_us > 0)) return null
        let events = []
        for (let i = 0; i < 3; ++i) {
            let t = rec.result.poles?.["ABC"[i]]?.first_us
            if (!Number.isInteger(t) || t < 0 || t > rec.window_us) return null
            events.push({t: t, index: i})
        }
        events.sort((a,b) => a.t - b.t || a.index - b.index)
        let first = events[0].t, last = events[2].t
        let pad = Math.max(1, Math.min(8000, rec.window_us / 40), 0.6 * (last-first))
        let lo = Math.max(0, Math.floor(first-pad))
        let hi = Math.min(rec.window_us, Math.ceil(last+0.65*pad))
        return {lo: lo, hi: hi, events: events, opening: rec.operation === "open"}
    }
    function smooth(x, a, b) {
        let u = Math.max(0, Math.min(1, (x-a)/(b-a)))
        return u*u*(3-2*u)
    }
    function current(u) {
        if (span.opening)
            return 7.2 * (1-Math.exp(-10*u)) * (1-smooth(u, 0.51, 0.89))
        let v = (u-0.44) / 0.085
        return 6.6 * (1-Math.exp(-5.5*u)) * (1-0.15*Math.exp(-v*v))
    }
    function position(u) {
        let v = smooth(u, 0.13, 0.84)
        return 120 * (span.opening ? 1-v : v)
    }
    function ms(us) {
        return (us/1000).toFixed(3).replace(/\.?0+$/, "").replace(".", ",")
    }
    function number(n) { return n.toFixed(2).replace(".", ",") }

    onSpanChanged: plot.requestPaint()
    onPointerChanged: plot.requestPaint()
    onVisibleChanged: if (visible) plot.requestPaint()
    Text {
        anchors.centerIn: parent
        visible: analog.available && !analog.span
        text: "Для модели нужны первые переходы всех трёх полюсов"
        color: "#9BAEC3"
        font.family: "DejaVu Sans"
        font.pixelSize: 14
    }
    Canvas {
        id: plot
        anchors.fill: parent
        visible: analog.span !== null
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            let g = getContext("2d")
            g.reset()
            g.clearRect(0,0,width,height)
            let s = analog.span
            if (!s || width < 470 || height < 115) return
            let l = analog.leftEdge, r = analog.rightEdge
            let t = height < 165 ? 37 : 43, b = height - 27
            let w = r-l, h = b-t
            let blue = String(analog.amperes), green = String(analog.travel)
            function x(time) { return l + (time-s.lo)*w/(s.hi-s.lo) }
            function line(x1,y1,x2,y2,color,thickness) {
                g.beginPath(); g.lineWidth=thickness; g.strokeStyle=color
                g.moveTo(x1,y1); g.lineTo(x2,y2); g.stroke()
            }
            function dot(cx,cy,radius,fill) {
                g.beginPath(); g.fillStyle=fill
                g.arc(cx,cy,radius,0,2*Math.PI); g.fill()
            }
            function text(label,cx,cy,color,align) {
                g.fillStyle=color; g.textAlign=align
                g.fillText(label,cx,cy)
            }
            g.font = "13px 'DejaVu Sans'"
            line(l,12,l+24,12,blue,2.5)
            text("Ток катушки, А",l+33,16,blue,"left")
            line(r-100,12,r-76,12,green,2.5)
            text("Ход, мм",r,16,green,"right")
            if (analog.pointer < 0) {
                let title = s.opening ? "Модель отключения" : "Модель включения"
                text(title,width/2,16,"#A4B7CC","center")
            } else {
                let u=(analog.pointer-l)/w
                let time=analog.ms(Math.round(s.lo + u*(s.hi-s.lo)))
                let label=time+" мс    "+analog.number(analog.current(u))+" А    "+
                          analog.number(analog.position(u))+" мм"
                text(label,width/2,16,"#EDF5FF","center")
            }

            // Общая временная сетка. Подписи обеих осей Y имеют цвет своего ряда.
            g.font="12px 'DejaVu Sans Mono'"
            let rows=h >= 88 ? 4 : 2
            for (let i=0; i<=rows; ++i) {
                let y=b-i*h/rows
                line(l,y,r,y,"#294050",1)
                text(String(i*8/rows),l-11,y+4,blue,"right")
                text(String(i*120/rows),r+11,y+4,green,"left")
            }
            let raw = (s.hi-s.lo)/Math.max(2,Math.floor(w/93))
            let base = Math.pow(10, Math.floor(Math.log10(raw)))
            let step = Math.max(1,Math.ceil([1,2,2.5,5,10].find(a=>a*base>=raw)*base))
            for (let v=Math.ceil(s.lo/step)*step; v<=s.hi; v+=step) {
                let px=x(v)
                line(px,t,px,b,"#223849",1)
                text(analog.ms(v),px,b+19,"#A4B7CC","center")
            }
            text("мс",width-12,b+19,"#A4B7CC","right")

            // Точные линии сохраняют координаты и при совпадении фронтов.
            // Близкие подписи группируются без сдвига самих меток.
            let groups=[]
            for (let e of s.events) {
                let px=x(e.t), prev=groups[groups.length-1]
                if (prev && px-prev.right<23) {
                    prev.items.push(e.index)
                    prev.right=px
                } else groups.push({left:px,right:px,items:[e.index]})
            }
            for (let group of groups) {
                let size=group.items.length
                let origin=(group.left+group.right)/2-(size-1)*7
                for(let j=0;j<size;++j) {
                    let i=group.items[j]
                    text("ABC"[i],origin+j*14,t-6,analog.inks[i],"center")
                }
            }
            g.save()
            g.setLineDash([4,4])
            for(let i=0;i<s.events.length;++i) {
                let e=s.events[i], px=x(e.t)
                let shared=(i>0 && s.events[i-1].t===e.t) ||
                           (i<2 && s.events[i+1].t===e.t)
                if (i>0 && s.events[i-1].t===e.t) continue
                line(px,t,px,b,shared ? "#B5C6D9" : analog.inks[e.index],1.2)
            }
            g.restore()
            function curve(isCurrent) {
                g.beginPath()
                let points = Math.ceil(w)
                for(let i=0;i<=points;++i) {
                    let u=i/points
                    let ratio=isCurrent ? analog.current(u)/8 : analog.position(u)/120
                    let px=l+w*u, py=b-h*ratio
                    if (i===0) g.moveTo(px,py)
                    else g.lineTo(px,py)
                }
                g.strokeStyle=isCurrent ? blue : green
                g.lineWidth=2.5; g.stroke()
            }
            curve(true)
            curve(false)
            if (analog.pointer>=0) {
                let px=analog.pointer, u=(px-l)/w
                line(px,t,px,b,"#D6E5F5",1)
                dot(px,b-h*analog.current(u)/8,3.6,blue)
                dot(px,b-h*analog.position(u)/120,3.6,green)
            }
        }
    }
    MouseArea {
        id: hover
        anchors.fill: parent
        enabled: analog.span !== null
        hoverEnabled: true
        cursorShape: Qt.CrossCursor
        acceptedButtons: Qt.NoButton
    }
}
