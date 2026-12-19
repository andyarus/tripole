import QtQuick
import QtQuick.Window

Window {
    id:win
    objectName:"viewer"
    visible:true
    width:1440; height:810
    minimumWidth:1080; minimumHeight:690
    color:"#0D1620"
    title:"Три полюса · Измерения"
    readonly property color surface:"#14212F"
    readonly property color borderColor:"#293C50"
    readonly property color muted:"#9BAEC3"
    readonly property color ink:"#EDF5FF"
    readonly property color mint:"#58E3BF"
    readonly property color warn:"#FFC482"
    readonly property color fail:"#FF9394"
    readonly property int rail:width < 1260 ? 232 : 264
    property var records:[]
    property var current:null
    property var reference:null
    property bool follow:true
    readonly property var result:current?.result || null
    readonly property bool valid:current?.transfer==="complete"
    readonly property bool hasAll:result?.observation==="complete"
    readonly property real selectedId:current?.session_id || 0
    readonly property real cursorDelta:Math.abs(scope.c1-scope.c2)
    readonly property string caption:stateTitle(current)
    function format(v) { return v===null || v===undefined ? "—" : scope.ms(v) }
    function idText(rec) { return rec?.session_id ? "№ " + String(rec.session_id).padStart(3,"0") : "Без номера" }
    function stateTitle(rec) {
        if (!rec) return "Нет записей"
        if (rec.transfer==="interrupted") return rec.error.code==="TIMEOUT" ? "Тайм-аут" : "Обрыв передачи"
        if (rec.transfer==="rejected") return "Кадр отклонён"
        if (rec.result.observation==="not_observed") return "Нет замыкания"
        if (rec.result.observation==="unstable") return "Повторное размыкание"
        return "Замер завершён"
    }
    function statusInk(rec) {
        if (!rec) return muted
        return rec.transfer!=="complete" ? fail : rec.result.observation==="complete" ? mint : warn
    }
    function compact(rec) {
        if (!rec) return "Ожидание записи"
        if (rec.result?.spread_us != null) return "Δt   "+format(rec.result.spread_us)+" мс"
        return stateTitle(rec)
    }
    function choose(rec) {
        current=rec
        reference=null
        scope.focusEdges()
    }
    function readable(r) {
        if (!r || r.schema_version!==1 || r.algorithm_version!==1 || typeof r.key!=="string") return false
        if (r.transfer==="interrupted" || r.transfer==="rejected")
            return !!r.error?.code && r.edges===null && !r.result?.poles && r.result?.spread_us==null
        if (r.transfer!=="complete" || r.error!==null || !r.result?.poles || !(r.window_us>0)
            || !Array.isArray(r.edges) || r.edges.length>16384) return false
        function timeOK(t) { return Number.isInteger(t) && t>=0 && t<=r.window_us }
        let status="complete"
        for (let k of "ABC") {
            let p=r.result.poles[k]
            if (!p || !["closed","unstable","not_observed"].includes(p.status)) return false
            if (p.status==="closed") {
                if(!timeOK(p.first_us) || !timeOK(p.bounce_us) || !timeOK(p.first_us+p.bounce_us))return false
            } else {
                if(p.first_us!==null || p.bounce_us!==null) return false
                if(status!=="unstable") status=p.status
            }
        }
        if (r.result.observation!==status) return false
        if (status==="complete") {
            if (!timeOK(r.result.spread_us) || !timeOK(r.result.own_us) ||
                !["AB","BC","AC"].every(k=>timeOK(r.result.pairs_us?.[k]))) return false
        } else if (r.result.spread_us!==null || r.result.own_us!==null || r.result.pairs_us!==null) return false
        return r.edges.every(e=>Array.isArray(e) && e.length===3 && typeof e[0]==="number"
                             && e[0]>=0 && e[0]<=r.window_us && ["A","B","C"].includes(e[1])
                             && (e[2]===0 || e[2]===1))
    }
    function updateArchive(items) {
        records=items.filter(readable)
        if (follow) {
            let latest=records.length ? records[records.length-1] : null
            if (latest!==current) choose(latest)
            logList.positionViewAtBeginning()
        }
    }
    function selectIndex(n) {
        if (n<0 || n>=records.length) return
        follow=false
        choose(records[n])
    }
    function live() { follow=true; logList.positionViewAtBeginning(); choose(records.length ? records[records.length-1] : null) }
    function prior() {
        let k=records.findIndex(r=>r.key===current?.key)
        for(let i=k-1;i>=0;i--) if(records[i].result?.observation==="complete")return records[i]
        return null
    }
    function compare() {
        if (!hasAll) return
        follow=false
        reference=reference ? null : prior()
        scope.focusEdges()
    }
    function zoomBounce(pole) { scope.selectBounce(pole) }
    function resetScale() { scope.focusEdges() }
    function zoomFull() { scope.whole() }
    function maxBounce() {
        if(current?.result?.observation!=="complete") return null
        return Math.max(...["A","B","C"].map(k=>current.result.poles[k].bounce_us))
    }
    function issue() {
        if(!current) return "Запустите симулятор или выберите каталог с результатами."
        let e=current.error
        if(e) {
            if (e.code==="TIMEOUT") return "Превышено время ожидания. Числовой отчёт недоступен."
            if (e.code==="TRUNCATED") return "Получено "+e.received_bytes+" из "+e.expected_bytes+" байт. Измерение не завершено."
            const labels={BAD_CRC:"Контрольная сумма не совпала",LIMIT:"Превышен лимит событий",
                          BAD_TRANSITION:"Нарушена последовательность переходов",VERSION:"Неизвестная версия формата"}
            return (labels[e.code] || "Ошибка при приёме данных")+"  ·  "+e.code
        }
        let missing=["A","B","C"].filter(k=>current.result.poles[k].status!=="closed").join(", ")
        if(current.result.observation==="not_observed")return "В пределах окна нет замыкания на "+missing+". Общий результат недоступен."
        if(current.result.observation==="unstable")return "В конце окна "+missing+" разомкнут. Общий результат недоступен."
        return ""
    }
    component Label: Text {
        color:win.ink
        font.family:"DejaVu Sans"
        font.pixelSize:14
        textFormat:Text.PlainText
        verticalAlignment:Text.AlignVCenter
        elide:Text.ElideRight
    }
    component Action: Rectangle {
        id:btn
        property string label
        property bool accent:false
        signal tapped()
        color:accent ? "#174038" : (hover.containsMouse ? "#2D4157" : "#1B2C3D")
        radius:6; border.color:accent ? "#317561" : "#324559"
        width:titleText.implicitWidth+24; height:32
        opacity:enabled ? 1:0.48
        Accessible.role:Accessible.Button; Accessible.name:label
        activeFocusOnTab:true
        Keys.onSpacePressed:btn.tapped()
        Label { id:titleText; anchors.centerIn:parent; text:btn.label; font.pixelSize:13; color:btn.accent ? win.mint:win.ink }
        MouseArea { id:hover; anchors.fill:parent; cursorShape:Qt.PointingHandCursor; hoverEnabled:true; onClicked:btn.tapped() }
    }
    Rectangle {
        anchors.fill:parent; color:win.color
        Rectangle {
            x:0; y:0; height:parent.height; width:win.rail; color:"#111D2A"
            Rectangle { height:parent.height; width:1; anchors.right:parent.right; color:win.borderColor }
            Row {
                x:24; y:22; spacing:12
                Item {
                    width:33; height:32
                    Repeater { model:3
                        Rectangle {
                            required property int index
                            x:index*11; y:4+Math.abs(index-1)*8
                            height:28-y; width:7; radius:2; color:scope.inks[index]
                        }
                    }
                }
                Label {text:"Три полюса"; font.pixelSize:22; font.bold:true; height:32}
            }
            Label { x:24; y:66; text:"АНАЛИЗ КОНТАКТОВ"; font.pixelSize:11; font.letterSpacing:1.8; color:win.muted }
            Rectangle { x:20; width:parent.width-40; y:103; height:1; color:win.borderColor }
            Label { x:24; y:123; text:"Журнал"; font.pixelSize:17; font.bold:true }
            Label { anchors.right:parent.right; anchors.rightMargin:24; y:125; color:win.muted; text:records.length }
            Action {
                objectName:"followButton"
                x:18; y:160; width:parent.width-36; height:36; accent:follow
                label:follow?"●   Последняя запись":"К последней записи"
                onTapped:win.live()
            }
            ListView {
                id:logList
                x:12; y:210; width:parent.width-24; height:parent.height-y-74; clip:true; spacing:4
                model:win.records.length
                delegate: Rectangle {
                    id:logEntry
                    required property int index
                    property var rec:win.records[win.records.length-1-index] || null
                    property bool chosen:rec!==null && win.current?.key===rec.key
                    width:logList.width; height:64; radius:7
                    color:chosen ? "#20394A" : hoverRow.containsMouse ? "#192B3E":"transparent"
                    Rectangle { x:0; y:10; height:44; width:3; color:win.statusInk(logEntry.rec); visible:logEntry.chosen }
                    Label { x:15; y:10; text:win.idText(logEntry.rec); font.bold:true; font.pixelSize:15 }
                    Label {
                        anchors.right:parent.right; anchors.rightMargin:15; y:11
                        text:logEntry.rec?.transfer==="complete" ? win.format(logEntry.rec.window_us)+" мс" : (logEntry.rec?.error?.code || "")
                        color:win.muted; font.pixelSize:12
                    }
                    Label { x:15; y:35; width:parent.width-25; text:win.compact(logEntry.rec); color:win.statusInk(logEntry.rec); font.pixelSize:13 }
                    MouseArea { id:hoverRow; anchors.fill:parent; cursorShape:Qt.PointingHandCursor; hoverEnabled:true
                        onClicked:win.selectIndex(win.records.length-1-logEntry.index)
                    }
                }
            }
            Label { x:24; y:parent.height-51; text:"TRP1   /   СИМУЛЯТОР"; font.pixelSize:11; font.letterSpacing:1.2; color:win.muted }
        }
        Item {
            id:body
            x:win.rail+26; y:0; width:parent.width-x-26; height:parent.height
            Label {
                x:0; y:22; height:35; font.pixelSize:25; font.bold:true
                text:current ? "Включение   /   "+idText(current) : "Измерения"
            }
            Label { x:0; y:61; color:win.muted; font.pixelSize:13
                text:current ? (follow?"Последняя запись":"Выбрано в журнале")+"    ·    "+(current.window_us ? "Окно "+format(current.window_us)+" мс" : "Нет данных об окне") : "Каталог пока пуст"
            }
            Rectangle {
                anchors.right:parent.right; y:31; radius:16; height:32; width:status.implicitWidth+32
                color:Qt.alpha(status.color,0.09)
                Label {id:status; anchors.centerIn:parent; text:"●   "+win.caption; color:win.statusInk(current); font.pixelSize:13}
            }
            Row {
                id:summary
                y:96; width:parent.width; height:win.height<740 ? 88:102; spacing:14
                Repeater {
                    model:["Разновременность","Собственное время","Макс. дребезг"]
                    Rectangle {
                        required property string modelData
                        required property int index
                        width:(summary.width-28)/3; height:summary.height; radius:10
                        color:win.surface; border.color:win.borderColor
                        Label { x:18; y:13; text:parent.modelData; color:win.muted; font.pixelSize:14 }
                        Row {
                            x:18; y:37; spacing:9
                            Label {
                                font.pixelSize:win.height<740?29:34; font.bold:true
                                text:win.format([win.result?.spread_us,win.result?.own_us,win.maxBounce()][parent.parent.index])
                                color:parent.parent.index===0 && win.hasAll ? win.mint : win.ink
                            }
                            Label { text:"мс"; color:win.muted; y:win.height<740?13:18; visible:win.hasAll }
                        }
                    }
                }
            }
            Rectangle {
                id:chart
                color:"#101D2A"; radius:10; border.color:win.borderColor
                y:summary.y+summary.height+16; width:parent.width; height:body.height-y-224
                Label { x:19; y:16; text:"Состояние контактов"; font.bold:true; font.pixelSize:16 }
                Row {
                    anchors.right:parent.right; anchors.rightMargin:16; y:11; spacing:7
                    Action { label:reference ? "Сравнение с "+idText(reference):"Сравнить"; enabled:win.hasAll && (reference!==null || win.prior()!==null); accent:reference!==null; onTapped:win.compare() }
                    Action { label:"Всё окно"; enabled:win.valid; onTapped:scope.whole() }
                    Action { label:"Фронты"; enabled:win.valid; onTapped:scope.focusEdges() }
                    Action { label:"−"; enabled:win.valid; onTapped:scope.scale(1.7,(scope.c1+scope.c2)/2) }
                    Action { label:"+"; enabled:win.valid; onTapped:scope.scale(0.6,(scope.c1+scope.c2)/2) }
                }
                Scope {
                    id:scope; objectName:"scope"
                    x:6; y:48; width:parent.width-12; height:parent.height-94
                    sample:win.current; reference:win.reference
                }
                Label { anchors.centerIn:parent; visible:!win.valid; text:win.issue(); color:current ? win.fail:win.muted; font.pixelSize:17 }
                Rectangle { x:18; y:parent.height-44; width:parent.width-36; height:1; color:win.borderColor }
                Label {
                    x:20; y:parent.height-33; text:!win.valid ? "Нет достоверной осциллограммы" :
                        (win.hasAll ? (reference ? "Пунктир  ·  "+win.idText(reference)+"       Сплошная  ·  "+win.idText(current) :
                        "Перетащите курсоры   ·   Колесо меняет масштаб") : win.issue())
                    width:parent.width-215
                    color:win.valid && !win.hasAll ? win.warn:win.muted; font.pixelSize:13
                }
                Label { anchors.right:parent.right; anchors.rightMargin:19; y:parent.height-33
                    text:win.valid ? "Δ курсоров   "+win.format(win.cursorDelta)+" мс":""
                    color:win.ink; font.pixelSize:14; font.bold:true }
            }
            Rectangle {
                y:chart.y+chart.height+15; height:163; width:parent.width; color:win.surface; radius:10; border.color:win.borderColor
                Repeater {
                    model:["ПОЛЮС","ЗАМЫКАНИЕ","ДРЕБЕЗГ","КОНЕЦ ОКНА"]
                    Label { required property int index; required property string modelData
                        x:20+[0,0.185,0.436,0.685][index]*parent.width; y:13; text:modelData
                        font.pixelSize:11; font.letterSpacing:1.25; color:win.muted }
                }
                Repeater {
                    model:["A","B","C"]
                    Item {
                        id:row
                        required property string modelData
                        required property int index
                        readonly property var pole:win.result?.poles?.[modelData]
                        readonly property bool closed:pole?.status==="closed"
                        y:37+40*index; height:40; width:parent.width
                        Rectangle { x:16; width:parent.width-32; height:1; color:win.borderColor }
                        Rectangle { x:20; y:16; width:9; height:9; radius:4; color:scope.inks[parent.index] }
                        Label { x:40; height:40; text:row.modelData; font.bold:true }
                        Label { x:20+0.185*row.width; height:40; text:row.closed?win.format(row.pole.first_us)+" мс":"—" }
                        Label { x:20+0.436*row.width; height:40; text:row.closed?win.format(row.pole.bounce_us)+" мс"+(row.pole.bounce_us>0?"    ↗":""):"—";color:row.pole?.bounce_us>0?win.warn:win.ink }
                        Label { x:20+0.685*row.width; height:40; text:!row.pole ? "—" : row.closed?"Замкнут":row.pole.status==="unstable"?"Снова разомкнут":"Не замыкался";color:row.closed?win.mint:row.pole?win.warn:win.muted }
                        MouseArea { anchors.fill:parent; enabled:row.closed; cursorShape:Qt.PointingHandCursor; onClicked:scope.selectBounce(row.modelData) }
                    }
                }
            }
            Label { y:parent.height-32; text:"Время от начала измерения   ·   Для увеличения выберите полюс в таблице"; color:win.muted; font.pixelSize:12 }
            Label { y:parent.height-32; anchors.right:parent.right; text:"Учебный стенд    /    v0.1"; color:win.muted; font.pixelSize:12 }
        }
    }
}
