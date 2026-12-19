import QtQuick

Item {
    id: scope
    property var sample
    property var reference
    property var inks: ["#58E3BF", "#79B7FF", "#FFBB71"]
    property real lo: 0
    property real hi: 1
    property int c1: 0
    property int c2: 0
    readonly property real duration: Math.max(1, sample?.window_us || 1, reference?.window_us || 1)
    readonly property bool available: sample?.transfer === "complete"
    readonly property real plotLeft: 62
    readonly property real plotRight: width - 28
    readonly property real topPad: 32
    readonly property real plotBottom: height-33
    readonly property real spacing: (plotBottom-topPad)/3
    function ms(x) { return (x/1000).toFixed(3).replace(/0$/, "").replace(".", ",") }
    function px(us) { return plotLeft+(us-lo)*(plotRight-plotLeft)/(hi-lo) }
    function us(x) { return Math.round(lo+(x-plotLeft)*(hi-lo)/(plotRight-plotLeft)) }
    function bound(x,a,b) { return Math.min(b,Math.max(a,x)) }
    function range(a,b,pad) {
        lo = Math.max(0, a-pad)
        hi = Math.min(duration, b+pad)
        if (hi <= lo) { lo=0; hi=duration }
    }
    function scale(factor, center) {
        let span=bound(Math.round((hi-lo)*factor), Math.min(12,duration),duration)
        let origin=bound(Math.round(center-span*((center-lo)/(hi-lo))),0,duration-span)
        lo=origin
        hi=origin+span
    }
    function whole() { lo=0; hi=duration }
    function focusEdges() {
        let edges=(sample?.edges || []).concat(reference?.edges || [])
        if (!edges.length) { whole(); c1=0; c2=0; return }
        let a=duration,b=0
        for (let e of edges) {a=Math.min(a,e[0]); b=Math.max(b,e[0])}
        let pad=Math.max(100, Math.round((b-a)*0.2))
        range(a,b,pad)
        let r = sample.result
        if (r?.own_us !== null && r?.own_us !== undefined) {
            c1=r.own_us-r.spread_us
            c2=r.own_us
            if (reference && reference.result?.poles) {
                let delta = -1
                for (let p of "ABC") {
                    let v1=reference.result.poles[p].first_us, v2=r.poles[p].first_us
                    if (v1 !== null && Math.abs(v1-v2)>delta) {
                        c1=v1; c2=v2; delta=Math.abs(v1-v2)
                    }
                }
            }
        } else { c1=a; c2=b }
    }
    function selectBounce(pole) {
        let p=sample?.result?.poles?.[pole]
        if (!p || p.first_us===null) return
        c1=p.first_us
        c2=p.first_us+p.bounce_us
        range(c1,c2,Math.max(250,Math.round(p.bounce_us*0.6)))
    }
    onLoChanged: plot.requestPaint()
    onHiChanged: plot.requestPaint()
    onSampleChanged: plot.requestPaint()
    onReferenceChanged: plot.requestPaint()
    Canvas {
        id:plot
        anchors.fill:parent
        visible:scope.available
        onPaint: {
            let g=getContext("2d"), l=scope.plotLeft, r=scope.plotRight, b=scope.plotBottom
            let t=scope.topPad, step=scope.spacing
            g.reset()
            if (!scope.available || width<200 || height<80 || scope.hi<=scope.lo) return
            function segment(x,y,u,v,ink,w) {
                g.beginPath(); g.strokeStyle=ink; g.lineWidth=w
                g.moveTo(x,y); g.lineTo(u,v); g.stroke()
            }
            g.font="12px 'DejaVu Sans Mono'"
            g.textAlign="center"; g.fillStyle="#A4B7CC"
            let raw=(scope.hi-scope.lo) / Math.max(2,Math.floor((r-l)/112))
            let base=Math.pow(10,Math.floor(Math.log10(raw)))
            let tick=Math.max(1,[1,2,2.5,5,10].find(x=>x*base>=raw)*base)
            for(let i=Math.ceil(scope.lo/tick); i*tick<=scope.hi; i++){
                let v=i*tick, x=scope.px(v)
                segment(x,t,x,b,"#294050",1)
                g.fillText(scope.ms(Math.round(v)),x,b+22)
            }
            g.fillText("мс",l/2,b+22)
            for (let i=0;i<=3;i++) segment(l,t+step*i,r,t+step*i,"#233747",1)
            function drawRow(row,rec,ghost) {
                if (!rec?.edges) return
                let color=ghost ? "#8497B1" : scope.inks[row], y=t+row*step
                let down=y+step*0.76, up=y+step*0.28
                let current=rec.operation==="open"?up:down, end=scope.px(rec.window_us)
                if (end<l) return
                let dots=[]
                g.save()
                g.beginPath(); g.rect(l-1,t-1,r-l+2,b-t+2); g.clip()
                g.beginPath(); g.lineWidth=ghost?1.6:2.6;g.strokeStyle=color
                if(ghost) g.setLineDash([6,5])
                g.moveTo(l,current)
                for(let e of rec.edges) {
                    if (e[1]!=="ABC"[row]) continue
                    let x=scope.px(e[0])
                    if (x>r) break
                    if (x>=l) g.lineTo(x,current)
                    current=e[2] ? up : down
                    if (x>=l) { g.lineTo(x,current); dots.push([x,current]) }
                    else g.moveTo(l,current)
                }
                g.lineTo(Math.min(end,r),current);g.stroke()
                if (!ghost) {
                    g.fillStyle=color
                    for(let d of dots){ g.beginPath();g.arc(d[0],d[1],3.4,0,2*Math.PI);g.fill() }
                }
                g.restore()
            }
            for(let j=0;j<3;j++){
                if(scope.reference)drawRow(j,scope.reference,true)
                drawRow(j,scope.sample,false)
            }
        }
    }
    Repeater {
        model:scope.available?3:0
        delegate: Text {
            required property int index
            x:23; y:scope.topPad+scope.spacing*(index+0.5)-height/2
            color:scope.inks[index]; text:"ABC"[index]; font.pixelSize:18; font.bold:true
        }
    }
    Rectangle {
        visible:scope.available
        y:scope.topPad
        x:Math.max(scope.plotLeft,scope.px(Math.min(scope.c1,scope.c2)))
        width:Math.max(0,Math.min(scope.plotRight,scope.px(Math.max(scope.c1,scope.c2)))-x)
        height:scope.plotBottom-y; color:"#0D8BD0F3"
    }
    Repeater {
        model:scope.available ? 2:0
        delegate: Item {
            required property int index
            property int value:index===0 ? scope.c1:scope.c2
            x:scope.px(value)
            visible:x>=scope.plotLeft && x<=scope.plotRight
            Rectangle { y:scope.topPad; width:1; height:scope.plotBottom-y; color:"#91A8BB" }
            Rectangle {
                width:66; height:22; radius:4; color:"#33495D"
                x:Math.min(-33,scope.width-parent.x-67)
                y:6
                visible:parent.index===0 || Math.abs(scope.px(scope.c2)-scope.px(scope.c1))>68
                Text {anchors.centerIn:parent; text:scope.ms(parent.parent.value); font.family:"DejaVu Sans Mono"; font.pixelSize:12; color:"#E1F1FF"}
            }
        }
    }
    MouseArea {
        anchors.fill:parent
        enabled:scope.available
        cursorShape: Qt.CrossCursor
        property int active: 0
        function applyPoint(x) {
            let v=scope.us(scope.bound(x,scope.plotLeft,scope.plotRight))
            let distance=9
            for(let rec of [scope.sample,scope.reference]){
                if(!rec)continue
                for(let e of rec.edges) {
                    let d=Math.abs(scope.px(e[0])-x)
                    if(d<distance && e[0]>=scope.lo && e[0]<=scope.hi){distance=d; v=e[0]}
                }
            }
            if(active===0)scope.c1=v
            else scope.c2=v
        }
        onPressed: mouse => {
            active=Math.abs(scope.px(scope.c1)-mouse.x)<Math.abs(scope.px(scope.c2)-mouse.x)?0:1
            applyPoint(mouse.x)
        }
        onPositionChanged: mouse => { if (pressed) applyPoint(mouse.x) }
        onDoubleClicked: scope.focusEdges()
        onWheel: wheel=>scope.scale(wheel.angleDelta.y>0?0.70:1.4,
                                     scope.us(scope.bound(wheel.x,scope.plotLeft,scope.plotRight)))
    }
}
