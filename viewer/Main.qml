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
    property bool analogView:false
    property int filterChoice:0
    property int spreadLimit:5000
    property int bounceLimit:1000
    property bool settingsOpen:false
    property bool pdfBusy:false
    property string notice:""
    readonly property bool opening:current?.operation==="open"
    readonly property bool exceeded:hasAll && (result.spread_us>spreadLimit || maxBounce()>bounceLimit)
    function direction(rec) {
        if (rec?.operation==="open") return "Отключение"
        return rec?.session_id ? "Включение" : "Приём"
    }
    readonly property var shown: {
        let term=searchBox.text.toLowerCase().trim(), mode=filterChoice
        let matches=[]
        for (let i=records.length-1;i>=0;i--) {
            let rec=records[i], label=direction(rec)
            if (mode===1 && label!=="Включение" || mode===2 && label!=="Отключение" ||
                mode===3 && rec.result?.observation==="complete") continue
            let text=idText(rec)+" "+label+" "+stateTitle(rec)+" "+compact(rec)+" "+(rec.error?.code || "")
            if (text.toLowerCase().includes(term)) matches.push(i)
        }
        return matches
    }
    function savePdf() {
        if (!hasAll || pdfBusy) return
        pdfBusy=true
        notice="Создаём протокол…"
        noticeTimer.stop()
        protocolExporter.save(JSON.stringify(current), spreadLimit, bounceLimit)
    }
    Connections {
        target: protocolExporter
        function onFinished(message) { win.pdfBusy=false; win.notice=message; noticeTimer.restart() }
    }
    Timer { id:noticeTimer; interval:5000; onTriggered:win.notice="" }
    function showLimits() {
        spreadEdit.text=String(spreadLimit/1000).replace(".",",")
        bounceEdit.text=String(bounceLimit/1000).replace(".",",")
        settingsOpen=true
        spreadEdit.forceActiveFocus()
    }
    function limitsValid(input) {
        let txt=input.trim().replace(",",".")
        return /^[0-9]{1,5}(\.[0-9]{1,3})?$/.test(txt) && Number(txt)<=10000
    }
    function applyLimits() {
        if(!limitsValid(spreadEdit.text)||!limitsValid(bounceEdit.text))return
        spreadLimit=Math.round(Number(spreadEdit.text.trim().replace(",","."))*1000)
        bounceLimit=Math.round(Number(bounceEdit.text.trim().replace(",","."))*1000)
        settingsOpen=false
        win.notice=""
    }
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
        if (rec.result.observation==="not_observed") return rec.operation==="open" ? "Нет размыкания":"Нет замыкания"
        if (rec.result.observation==="unstable") return rec.operation==="open" ? "Повторное замыкание":"Повторное размыкание"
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
        analogView=false
        current=rec
        reference=null
        scope.focusEdges()
    }
    function readable(r) {
        if (!r || (r.operation!==undefined && r.operation!=="open") || r.schema_version!==1 || r.algorithm_version!==1 || typeof r.key!=="string") return false
        let header=Number.isInteger(r.session_id) && r.session_id>=1 && r.session_id<=0xffffffff &&
                   Number.isInteger(r.window_us) && r.window_us>=1 && r.window_us<=10000000
        let res=r.result
        if (r.transfer==="interrupted" || r.transfer==="rejected") {
            if (!header && (r.session_id!==null || r.window_us!==null)) return false
            if (!r.error?.code || r.edges!==null) return false
            if (r.transfer==="rejected") return res===null
            return res?.observation==="unavailable" && res.poles===null && res.pairs_us===null &&
                   res.spread_us===null && res.own_us===null
        }
        if (!header || r.transfer!=="complete" || r.error!==null || !res?.poles ||
            Object.keys(res.poles).length!==3 || !Array.isArray(r.edges) || r.edges.length>16384) return false

        // Check the recorded transitions before using any derived value for alerts.
        let opening=r.operation==="open", target=opening?0:1, previous=-1
        let first={}, last={}, state={A:1-target,B:1-target,C:1-target}
        for (let e of r.edges) {
            if (!Array.isArray(e) || e.length!==3) return false
            let t=e[0], k=e[1], level=e[2]
            if (!Number.isInteger(t) || t<0 || t>r.window_us || t<previous ||
                !["A","B","C"].includes(k) || (level!==0 && level!==1) ||
                level===state[k] || (last[k]!==undefined && t<=last[k])) return false
            if (first[k]===undefined) first[k]=t
            previous=t
            last[k]=t
            state[k]=level
        }
        let status="complete"
        for (let k of "ABC") {
            let p=res.poles[k]
            if (!p) return false
            if (state[k]===target) {
                if (p.status!==(opening?"open":"closed") || p.first_us!==first[k] ||
                    p.bounce_us!==last[k]-first[k]) return false
            } else {
                let expected=first[k]===undefined?"not_observed":"unstable"
                if (p.status!==expected || p.first_us!==null || p.bounce_us!==null) return false
                if (status!=="unstable") status=expected
            }
        }
        if (res.observation!==status) return false
        if (status!=="complete")
            return res.spread_us===null && res.own_us===null && res.pairs_us===null
        let latest=Math.max(first.A,first.B,first.C)
        return res.own_us===latest && res.spread_us===latest-Math.min(first.A,first.B,first.C) &&
               ["AB","BC","AC"].every(k=>res.pairs_us?.[k]===Math.abs(first[k[0]]-first[k[1]]))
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
        for(let i=k-1;i>=0;i--) if(records[i].result?.observation==="complete" && records[i].operation===current.operation)return records[i]
        return null
    }
    function compare() {
        if (!hasAll) return
        follow=false
        reference=reference ? null : prior()
        scope.focusEdges()
    }
    function zoomBounce(pole) { analogView=false; scope.selectBounce(pole) }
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
        let missing=["A","B","C"].filter(k=>current.result.poles[k].status!==(opening?"open":"closed")).join(", ")
        if(current.result.observation==="not_observed")return "В пределах окна нет "+(opening?"размыкания":"замыкания")+" на "+missing+". Общий результат недоступен."
        if(current.result.observation==="unstable")return "В конце окна "+missing+(opening?" замкнут.":" разомкнут.")+" Общий результат недоступен."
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
    component Entry: TextInput {
        color:win.ink; font.family:"DejaVu Sans"; font.pixelSize:14; clip:true
        verticalAlignment:TextInput.AlignVCenter; leftPadding:10; rightPadding:10
        selectByMouse:true; selectionColor:"#276777"; selectedTextColor:"white"
        Rectangle {
            anchors.fill:parent; z:-1; radius:6; color:"#0D1723"
            border.color:parent.activeFocus ? win.mint : "#344658"
        }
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
            Label { anchors.right:parent.right; anchors.rightMargin:24; y:125; color:win.muted; text:shown.length+" / "+records.length }
            Action {
                objectName:"followButton"
                x:18; y:243; width:parent.width-36; height:32; accent:follow
                label:follow?"●   Последняя запись":"К последней записи"
                onTapped:win.live()
            }
            Entry {
                id:searchBox; objectName:"searchBox"
                x:18; y:155; width:parent.width-36; height:32; rightPadding:30
                Accessible.name:"Поиск в журнале"
                Label {x:10; anchors.verticalCenter:parent.verticalCenter; visible:!parent.text&&!parent.activeFocus
                    text:"Номер или событие"; font.pixelSize:13; color:win.muted}
                Keys.onEscapePressed:clear()
            }
            Label {
                text:"×"; x:parent.width-49; y:155; width:30; height:32; color:win.muted
                visible:searchBox.text.length>0; font.pixelSize:19; horizontalAlignment:Text.AlignHCenter
                MouseArea { anchors.fill:parent; onClicked:searchBox.clear(); cursorShape:Qt.PointingHandCursor }
            }
            Row {
                x:18; y:198; spacing:4; width:parent.width-36
                Repeater {
                    model:["Все","Вкл","Откл","Сбой"]
                    Action {
                        required property int index
                        required property string modelData
                        label:modelData; accent:win.filterChoice===index; height:32
                        width:(parent.width-12)/4
                        onTapped:win.filterChoice=index
                    }
                }
            }
            Label { x:22; y:303; visible:win.shown.length===0; text:win.records.length?"Ничего не найдено":"Журнал пуст"; color:win.muted }
            ListView {
                id:logList
                x:12; y:286; width:parent.width-24; height:parent.height-y-56; clip:true; spacing:4
                model:win.shown.length
                delegate: Rectangle {
                    id:logEntry
                    required property int index
                    property var rec:win.records[win.shown[index]] || null
                    property bool chosen:rec!==null && win.current?.key===rec.key
                    width:logList.width; height:64; radius:7
                    color:chosen ? "#20394A" : hoverRow.containsMouse ? "#192B3E":"transparent"
                    Rectangle { x:0; y:10; height:44; width:3; color:win.statusInk(logEntry.rec); visible:logEntry.chosen }
                    Label {
                        x:15; y:10; width:Math.max(48, operationName.x-x-9); height:19
                        text:win.idText(logEntry.rec); font.bold:true; font.pixelSize:15
                        fontSizeMode:Text.HorizontalFit; minimumPixelSize:10
                    }
                    Label {
                        id:operationName; anchors.right:parent.right; anchors.rightMargin:15; y:11
                        text:logEntry.rec?.transfer==="complete" ? (logEntry.rec.operation==="open"?"Отключение":"Включение") : (logEntry.rec?.error?.code || "")
                        color:win.muted; font.pixelSize:12
                    }
                    Label { x:15; y:35; width:parent.width-25; text:win.compact(logEntry.rec); color:win.statusInk(logEntry.rec); font.pixelSize:13 }
                    MouseArea { id:hoverRow; anchors.fill:parent; cursorShape:Qt.PointingHandCursor; hoverEnabled:true
                        onClicked:win.selectIndex(win.shown[logEntry.index])
                    }
                }
            }
            Label { x:24; y:parent.height-51; text:"TRP1  ·  TRO1  /  ДЕМО"; font.pixelSize:11; font.letterSpacing:1.2; color:win.muted }
        }
        Item {
            id:body
            x:win.rail+26; y:0; width:parent.width-x-26; height:parent.height
            Label {
                x:0; y:22; height:35; width:headerActions.x-16; font.pixelSize:25; font.bold:true
                fontSizeMode:Text.HorizontalFit; minimumPixelSize:16
                text:current ? direction(current)+"   /   "+idText(current) : "Измерения"
            }
            Label { x:0; y:61; color:win.muted; font.pixelSize:13
                text:current ? (follow?"Последняя запись":"Выбрано в журнале")+"    ·    "+(current.window_us ? "Окно "+format(current.window_us)+" мс" : "Нет данных об окне") : "Каталог пока пуст"
            }
            Row {
                id:headerActions; anchors.right:parent.right; y:30; height:32; spacing:10
                Rectangle {
                    radius:16; height:32; width:status.implicitWidth+28
                    color:Qt.alpha(status.color,0.09)
                    Label {
                        id:status; anchors.centerIn:parent
                        text:"●   "+(win.hasAll ? (win.exceeded ? "Выше порога":"В пределах порогов") : win.caption)
                        color:win.exceeded ? win.warn:win.statusInk(current); font.pixelSize:13
                    }
                }
                Action {label:"Пороги"; onTapped:win.showLimits()}
                Action {label:"Протокол PDF"; enabled:win.hasAll && !win.pdfBusy; accent:enabled; onTapped:win.savePdf()}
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
                                color:!win.hasAll ? win.ink : parent.parent.index===0 ?
                                      (win.result.spread_us>win.spreadLimit?win.warn:win.mint) :
                                      parent.parent.index===2 && win.maxBounce()>win.bounceLimit ? win.warn:win.ink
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
                Row {
                    x:15; y:11; spacing:5
                    Action { label:"Контакты"; accent:!win.analogView; onTapped:win.analogView=false }
                    Action { label:"Ток и ход"; accent:win.analogView; enabled:win.hasAll; onTapped:win.analogView=true }
                }
                Label { visible:win.analogView; anchors.right:parent.right; anchors.rightMargin:22; y:19; text:"Модель катушки и привода"; font.pixelSize:13; color:win.muted }
                Row {
                    visible:!win.analogView; anchors.right:parent.right; anchors.rightMargin:16; y:11; spacing:7
                    Action { label:reference ? "Сравнение с "+idText(reference):"Сравнить"; enabled:win.hasAll && (reference!==null || win.prior()!==null); accent:reference!==null; onTapped:win.compare() }
                    Action { label:"Всё окно"; enabled:win.valid; onTapped:scope.whole() }
                    Action { label:"Фронты"; enabled:win.valid; onTapped:scope.focusEdges() }
                    Action { label:"−"; enabled:win.valid; onTapped:scope.scale(1.7,(scope.c1+scope.c2)/2) }
                    Action { label:"+"; enabled:win.valid; onTapped:scope.scale(0.6,(scope.c1+scope.c2)/2) }
                }
                Scope {
                    id:scope; objectName:"scope"; visible:!win.analogView
                    x:6; y:48; width:parent.width-12; height:parent.height-94
                    sample:win.current; reference:win.reference
                }
                Analog {
                    x:6; y:48; width:parent.width-12; height:parent.height-94
                    visible:win.analogView; sample:win.current
                }
                Label { anchors.centerIn:parent; visible:!win.valid; text:win.issue(); color:current ? win.fail:win.muted; font.pixelSize:17 }
                Rectangle { x:18; y:parent.height-44; width:parent.width-36; height:1; color:win.borderColor }
                Label {
                    x:20; y:parent.height-33; text:win.analogView ? "Синтетические кривые   ·   Вертикальные метки показывают первые переходы A, B и C" : !win.valid ? "Нет достоверной осциллограммы" :
                        (win.hasAll ? (reference ? "Пунктир  ·  "+win.idText(reference)+"       Сплошная  ·  "+win.idText(current) :
                        "Перетащите курсоры   ·   Колесо меняет масштаб") : win.issue())
                    width:parent.width-(win.analogView?40:215)
                    color:win.valid && !win.hasAll ? win.warn:win.muted; font.pixelSize:13
                }
                Label { anchors.right:parent.right; anchors.rightMargin:19; y:parent.height-33
                    text:win.valid && !win.analogView ? "Δ курсоров   "+win.format(win.cursorDelta)+" мс":""
                    color:win.ink; font.pixelSize:14; font.bold:true }
            }
            Rectangle {
                y:chart.y+chart.height+15; height:163; width:parent.width; color:win.surface; radius:10; border.color:win.borderColor
                Repeater {
                    model:["ПОЛЮС",win.opening?"РАЗМЫКАНИЕ":win.current?.session_id?"ЗАМЫКАНИЕ":"ПЕРЕХОД","ДРЕБЕЗГ","КОНЕЦ ОКНА"]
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
                        readonly property bool reached:pole?.status===(win.opening?"open":"closed")
                        y:37+40*index; height:40; width:parent.width
                        Rectangle { x:16; width:parent.width-32; height:1; color:win.borderColor }
                        Rectangle { x:20; y:16; width:9; height:9; radius:4; color:scope.inks[parent.index] }
                        Label { x:40; height:40; text:row.modelData; font.bold:true }
                        Label { x:20+0.185*row.width; height:40; text:row.reached?win.format(row.pole.first_us)+" мс":"—" }
                        Label { x:20+0.436*row.width; height:40; text:row.reached?win.format(row.pole.bounce_us)+" мс"+(row.pole.bounce_us>0?"    ↗":""):"—";color:row.pole?.bounce_us>0?win.warn:win.ink }
                        Label { x:20+0.685*row.width; height:40; text:!row.pole ? "—" : row.reached ? (win.opening?"Разомкнут":"Замкнут") : row.pole.status==="unstable" ? (win.opening?"Снова замкнут":"Снова разомкнут") : (win.opening?"Не размыкался":"Не замыкался");color:row.reached?win.mint:row.pole?win.warn:win.muted }
                        MouseArea { anchors.fill:parent; enabled:row.reached; cursorShape:Qt.PointingHandCursor; onClicked:win.zoomBounce(row.modelData) }
                    }
                }
            }
            Label { y:parent.height-32; text:win.notice || ("Пороги   ·   Разновременность "+win.format(win.spreadLimit)+" мс    /    Дребезг "+win.format(win.bounceLimit)+" мс"); color:win.notice?win.mint:win.muted; width:parent.width-185; font.pixelSize:12 }
            Label { y:parent.height-32; anchors.right:parent.right; text:"Учебный стенд    /    v0.2"; color:win.muted; font.pixelSize:12 }
        }
    }
    Rectangle {
        visible:win.settingsOpen; anchors.fill:parent; color:"#AA050E19"
        MouseArea { anchors.fill:parent; onClicked:win.settingsOpen=false }
        Rectangle {
            anchors.centerIn:parent; width:478; height:306; radius:14
            color:win.surface; border.color:"#384D62"
            MouseArea {anchors.fill:parent}
            Label { x:28; y:24; text:"Учебные пороги"; font.bold:true; font.pixelSize:21 }
            Label { x:28; y:62; text:"Подсветка превышений действует до закрытия окна."; font.pixelSize:14; color:win.muted }
            Label { x:28; y:103; height:36; text:"Разновременность, мс" }
            Entry { id:spreadEdit; objectName:"spreadEdit"; x:298; y:103; width:150; height:36; maximumLength:9; Accessible.name:"Разновременность"; Keys.onEscapePressed:win.settingsOpen=false; onAccepted:win.applyLimits() }
            Label { x:28; y:152; height:36; text:"Дребезг, мс" }
            Entry { id:bounceEdit; objectName:"bounceEdit"; x:298; y:152; width:150; height:36; maximumLength:9; Accessible.name:"Дребезг"; Keys.onEscapePressed:win.settingsOpen=false; onAccepted:win.applyLimits() }
            Label { x:28; y:201; color:commitLimits.enabled ? win.muted:win.warn; font.pixelSize:13
                text:commitLimits.enabled ? "Пример для стенда. Значения не являются нормативами." : "Введите от 0 до 10 000 мс, до трёх знаков после запятой." }
            Row {
                y:246; anchors.right:parent.right; anchors.rightMargin:30; spacing:12
                Action {label:"Отмена"; onTapped:win.settingsOpen=false}
                Action {id:commitLimits; label:"Применить"; accent:true; enabled:win.limitsValid(spreadEdit.text)&&win.limitsValid(bounceEdit.text); onTapped:win.applyLimits()}
            }
        }
    }
}
