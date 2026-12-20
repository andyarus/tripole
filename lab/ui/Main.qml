import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

ApplicationWindow {
    id: win
    visible: true
    title: "Три полюса  •  Испытательная лаборатория"
    width: 1440; height: 900
    minimumWidth: 1120; minimumHeight: 750
    color: "#f2f5f8"
    font.family: Qt.platform.os === "windows" ? "Segoe UI" : "DejaVu Sans"
    font.pixelSize: 14
    property var assets: []
    property var plans: []
    property var history: []
    property var asset: null
    property var run: null
    property var comparisons: []
    property var prior: null
    property var wave: null
    property var overlay: null
    property var fullWave: null
    property real low: 0
    property real high: 80000
    property int total: 0
    property int zoomMode: 0
    property int seq: 0
    property var callback: null
    readonly property bool busy: callback !== null
    property bool online: false
    property string errorText: ""
    property string notice: ""
    property string pdfFile: ""
    property string editorMode: ""
    property int selectedPlan: 0
    property int demoStep: 0
    property bool diagnostics: false
    function switchPage(showDevice) {
        if (busy || device.actionPending || diagnostics === showDevice) return
        if (showDevice) {
            notice = ""; errorText = ""
            device.selectAsset(asset)
        }
        diagnostics = showDevice
    }
    function ms(us) { return (us/1000).toFixed(us%10 === 0 ? 2 : 3).replace(".",",") }
    function date(r) {
        let d = r.measured_at
        return d.slice(8,10)+"."+d.slice(5,7)+"."+d.slice(0,4)
    }
    function op(r) { return r.plan.operation === "open" ? "Отключение" : "Включение" }
    function bounce(r) {
        let p = r.report.result.poles
        return Math.max(p.A.bounce_us,p.B.bounce_us,p.C.bounce_us)
    }
    function request(path,done,post) {
        if (busy) return
        errorText = ""; notice = ""; callback = done
        seq = (seq % 99999) + 1
        bridge.request(seq,path,post ? JSON.stringify(post) : "")
    }
    Connections {
        target: bridge
        function onReceived(token,status,data) {
            if (token !== win.seq) return
            const done = win.callback
            win.callback = null
            win.online = status > 0
            if (status === 200 || status === 201) done(data)
            else win.errorText = data.error || "Нет ответа от локального сервиса. Проверьте подключение."
        }
    }
    function load() {
        request("plans", p => {
            plans = p.items
            request("assets", a => {
                assets = a.items
                if (assets.length) selectAsset(0)
            })
        })
    }
    function selectAsset(index) {
        if (busy || index < 0 || index >= assets.length) return
        asset = assets[index]; assetBox.currentIndex = index
        history = []; total = 0; run = null
        page(0)
    }
    function older(rows,item) {
        return rows.filter(h => h.plan.operation === item.plan.operation &&
            (h.measured_at < item.measured_at || (h.measured_at === item.measured_at && h.id < item.id)))
    }
    function page(skip,created) {
        request("runs?limit=100&asset_id="+asset.id+"&offset="+skip, data => {
            total = data.total
            if (skip) {
                history = history.concat(data.items)
                comparisons = older(history,run)
                if (prior) previousBox.currentIndex = comparisons.findIndex(h => h.id === prior.id)
                return
            }
            history = data.items
            // The last insert need not be the first timestamp (e.g. an imported future date).
            if (created || history.length) {
                selectRun(created || history[0])
                const idx = history.findIndex(h => h.id === run.id)
                if (idx >= 0) logView.positionViewAtIndex(idx,ListView.Contain)
                else notice = "Сохранён замер № "+run.id+". В журнале есть более поздние даты."
            } else run = null
        })
    }
    function selectRun(item) {
        if (busy) return
        run = item; prior = null; overlay = null; wave = null; fullWave = null
        selectedPlan = plans.findIndex(p => p.id === run.plan.id)
        comparisons = older(history,item)
        preset(0)
    }
    function compare(index) {
        if (busy) return
        if (index < 0) { prior = null; overlay = null; return }
        if (index >= comparisons.length || !wave) return
        const item = comparisons[index]
        request("runs/"+item.id+"/wave?start="+wave.start+"&end="+wave.end+"&bins="+wave.bins, data => {
            prior = item; overlay = data; previousBox.currentIndex = index
        })
    }
    // Change both series and the time axis together. No stale comparisons.
    function range(a,b,mode,t1,t2) {
        if (!run || busy) return
        const unit = run.report.window_us/1000000
        const start = Math.max(0,Math.floor(a/unit)), end = Math.min(1000000,Math.ceil(b/unit))
        if (end <= start) return
        const query = "/wave?start="+start+"&end="+end+"&bins="+Math.min(1000,end-start)
        function show(w,other) {
            low = start*unit; high = end*unit; zoomMode = mode
            wave = w; overlay = other
            if (start === 0 && end === 1000000) fullWave = w
            scope.leftMark = Math.round(t1); scope.rightMark = Math.round(t2)
        }
        request("runs/"+run.id+query, w => {
            if (prior) request("runs/"+prior.id+query, other => show(w,other))
            else show(w,null)
        })
    }
    function preset(mode) {
        const finish = run.report.result.own_us, first = finish-run.report.result.spread_us
        if (mode === 0) range(0,run.report.window_us,0,first,finish)
        if (mode === 1) range(first-2400,finish+3300,1,first,finish)
        if (mode === 2) range(finish-550,finish+1500,2,finish,finish+bounce(run))
    }
    function zoom(center,factor) {
        if (!wave || busy) return
        const span = Math.max(80,Math.min(run.report.window_us,(high-low)*factor))
        if (span === run.report.window_us) { preset(0); return }
        const a = Math.max(0,Math.min(run.report.window_us-span,center-(center-low)*span/(high-low)))
        const inside = scope.leftMark >= a && scope.rightMark <= a+span
        range(a,a+span,-1,inside ? scope.leftMark : a+span*0.25,inside ? scope.rightMark : a+span*0.75)
    }
    function savePdf() {
        pdfFile = bridge.protocol(run,prior || {},fullWave)
        if (pdfFile) notice = "Протокол сохранён     " + pdfFile
        else errorText = "Не удалось записать протокол. Проверьте каталог и данные."
    }
    function edit(mode) {
        errorText = ""; notice = ""; editorMode = mode
        nameField.text = ""; serialField.text = ""; siteField.text = ""
        spreadField.text = "5000"; bounceField.text = "600"; operationBox.currentIndex = 0
        planBox.currentIndex = Math.max(0,selectedPlan)
        scenarioBox.currentIndex = 0
        editor.open()
    }
    function submit() {
        if (editorMode === "asset") {
            request("assets", a => {
                editor.close(); assets = assets.concat([a]); selectAsset(assets.length-1)
            }, {name:nameField.text,serial:serialField.text,site:siteField.text})
        } else if (editorMode === "plan") {
            if (!/^\d+$/.test(spreadField.text) || !/^\d+$/.test(bounceField.text)) {
                errorText = "Укажите целые микросекунды"; return
            }
            request("plans", p => {
                plans = plans.concat([p]); selectedPlan = plans.length-1; edit("capture")
            }, {name:nameField.text,operation:operationBox.currentIndex===0?"open":"close",
                spread_us:Number(spreadField.text),bounce_us:Number(bounceField.text)})
        } else {
            const plan = plans[planBox.currentIndex]
            if (!plan) return
            const code = (plan.operation==="open" ? "O" : "G") + (scenarioBox.currentIndex===0 ? "01" : "02")
            request("runs", r => { editor.close(); page(0,r) },
                    {asset_id:asset.id,plan_id:plan.id,scenario:code})
        }
    }
    Component.onCompleted: load()
    header: Rectangle {
        height: 68; color: "#112c43"
        Row {
            x: 24; anchors.verticalCenter: parent.verticalCenter; spacing: 15
            Canvas {
                width: 43; height: 36
                onPaint: {
                    const c = getContext("2d")
                    c.lineWidth = 3.6; c.lineJoin = "round"; c.lineCap = "round"
                    for(let n=0;n<3;n++) {
                        c.beginPath(); c.moveTo(2+n*12,27); c.lineTo(7+n*12,27)
                        c.lineTo(7+n*12,9); c.lineTo(14+n*12,9)
                        c.strokeStyle = ["#59dcbc","#88caef","#ffb865"][n]; c.stroke()
                    }
                }
            }
            LabelText { height: 36; color: "white"; font.pixelSize: 22; font.bold: true; text: "Три полюса" }
            Rectangle { visible: win.width >= 1290; y: 6; width: 1; height: 24; color: "#41596d" }
            LabelText { visible: win.width >= 1290; height: 36; text: "Испытательная лаборатория"; color: "#c3d5e1"; font.pixelSize: 15 }
        }
        Row {
            anchors.right: parent.right; anchors.rightMargin: 26
            height: parent.height; spacing: 21
            Row {
                height: parent.height
                Repeater {
                    model: ["Измерения", "Диагностика"]
                    delegate: AbstractButton {
                        id: tab
                        required property string modelData
                        required property int index
                        property bool selected: win.diagnostics === (index === 1)
                        width: 150; height: 68
                        enabled: !win.busy && !device.actionPending
                        text: modelData
                        onClicked: win.switchPage(index === 1)
                        contentItem: LabelText {
                            text: tab.text; font.bold: true; horizontalAlignment: Text.AlignHCenter
                            color: tab.selected ? "#d1fff2" : "#c3d5e1"
                        }
                        background: Rectangle {
                            color: tab.selected || tab.hovered || tab.visualFocus ? "#1c4258" : "transparent"
                            Rectangle {
                                visible: tab.selected; color: "#59dcbc"; height: 3; width: parent.width
                                anchors.bottom: parent.bottom
                            }
                        }
                    }
                }
            }
            Row {
                spacing: 9; anchors.verticalCenter: parent.verticalCenter
                Rectangle { y: 12; width: 8; height: 8; radius: 4; color: online ? "#56ddb9" : "#eb996a" }
                LabelText { height: 32; text: online ? "Сервис на связи" : "Нет связи"; color: "#e4f3f6"; font.pixelSize: 13 }
            }
            LabelText { height: 68; text: "v0.4.0"; color: "#acc4d7"; font.pixelSize: 13 }
        }
    }
    DevicePanel {
        id: device
        visible: win.diagnostics
        anchors.fill: parent
        assets: win.assets
        plans: win.plans
        onConnectionChanged: available => win.online = available
        onSaved: row => {
            win.asset = row.asset
            assetBox.currentIndex = win.assets.findIndex(a => a.id === row.asset_id)
            win.history = []; win.total = 0; win.run = null
            win.diagnostics = false
            win.page(0, row)
        }
    }
    DeviceCheck {
        running: firmwareTest
        film: firmwareVideo
        panel: device
        lab: win
    }
    Rectangle {
        id: rail
        visible: !win.diagnostics
        width: win.width < 1250 ? 260 : 297
        anchors.top: parent.top; anchors.bottom: parent.bottom
        color: "white"; enabled: !busy
        Rectangle { anchors.right: parent.right; width: 1; height: parent.height; color: "#d9e3ea" }
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 18; spacing: 12
            RowLayout {
                Layout.fillWidth: true
                LabelText { text: "Оборудование"; font.pixelSize: 17; font.bold: true; Layout.fillWidth: true }
                ActionButton { text: "+"; implicitWidth: 34; implicitHeight: 33; onClicked: edit("asset") }
            }
            Picker {
                id: assetBox; Layout.fillWidth: true; Layout.preferredHeight: 43
                model: assets.map(a => a.serial)
                onActivated: index => selectAsset(index)
            }
            LabelText {
                Layout.fillWidth: true; text: asset ? asset.name : "Нет оборудования"; font.bold: true
            }
            LabelText {
                Layout.fillWidth: true; text: asset ? asset.site : ""; color: "#556e84"
                font.pixelSize: 13; wrapMode: Text.Wrap; maximumLineCount: 2
            }
            Rectangle { Layout.fillWidth: true; Layout.topMargin: 9; height: 1; color: "#e2eaf0" }
            RowLayout {
                Layout.fillWidth: true; Layout.topMargin: 8
                LabelText { text: "Журнал"; font.pixelSize: 17; font.bold: true; Layout.fillWidth: true }
                LabelText { text: total+" зап."; color: "#577185"; font.pixelSize: 13 }
            }
            ListView {
                id: logView
                Layout.fillWidth: true; Layout.fillHeight: true
                spacing: 7; clip: true; model: history
                ScrollBar.vertical: ScrollBar {}
                delegate: Rectangle {
                    id: entry
                    required property var modelData
                    readonly property bool chosen: run !== null && run.id === modelData.id
                    width: logView.width - 3; height: 78; radius: 9
                    color: chosen ? "#e3f5f0" : rowHit.containsMouse ? "#f0f4f8" : "#f7f9fb"
                    border.color: chosen ? "#72baac" : "#eef2f6"
                    LabelText {
                        x: 14; y: 13; text: date(entry.modelData); font.bold: true
                        color: entry.chosen ? "#00695f" : "#1b384e"
                    }
                    LabelText {
                        anchors.right: parent.right; anchors.rightMargin: 15; y: 15
                        text: "№ "+entry.modelData.id; color: "#597286"; font.pixelSize: 12
                    }
                    LabelText { x: 14; y: 43; font.pixelSize: 13; text: op(entry.modelData) }
                    LabelText {
                        anchors.right: parent.right; anchors.rightMargin: 15; y: 43
                        text: ms(entry.modelData.report.result.spread_us)+" мс"
                        color: entry.modelData.exceeded ? "#b54608" : "#007569"
                        font.pixelSize: 13; font.bold: true
                    }
                    MouseArea { id: rowHit; anchors.fill: parent; hoverEnabled: true; onClicked: selectRun(entry.modelData) }
                }
            }
            ActionButton {
                visible: history.length < total; Layout.fillWidth: true
                text: "Показать ещё   ·   "+history.length+" / "+total
                onClicked: page(history.length)
            }
            ActionButton { text: "+  Добавить план"; Layout.fillWidth: true; onClicked: edit("plan") }
        }
    }
    ColumnLayout {
        id: workspace
        visible: !win.diagnostics
        anchors { left: rail.right; top: parent.top; bottom: parent.bottom; right: parent.right; margins: 23 }
        spacing: 16; enabled: !busy
        RowLayout {
            Layout.fillWidth: true; spacing: 11
            ColumnLayout {
                Layout.fillWidth: true; spacing: 6
                LabelText {
                    Layout.fillWidth: true; text: run ? run.plan.name : asset ? "Первый замер" : "Лаборатория"
                    font.bold: true; font.pixelSize: 24
                }
                LabelText {
                    readonly property bool compact: win.width < 1310
                    readonly property string separator: compact ? "  /  " : "     /     "
                    Layout.fillWidth: true; color: "#536d84"; font.pixelSize: compact ? 12 : 13
                    text: run ? (compact ? "№ " : "Замер № ")+run.id+separator+date(run)+
                        (compact ? " " : "    ")+run.measured_at.slice(11,19)+" UTC"+separator+
                        (run.source === "modbus" ? "Modbus TCP" : run.source === "firmware" ? "FreeRTOS · UART" : run.source === "demo" ? "Демоархив" : "Импорт")+
                        "  ·  "+run.scenario : "Для этого объекта в журнале ещё нет записей"
                }
            }
            Rectangle {
                visible: !!run; height: 35; width: badge.implicitWidth+24; radius: 18
                color: run && run.exceeded ? "#fff0dc" : "#d9f2ea"
                LabelText {
                    id: badge; anchors.centerIn: parent; font.bold: true; font.pixelSize: 13
                    color: run && run.exceeded ? "#a9460a" : "#00675f"
                    text: run && run.exceeded ? "Вне допуска" : "В допуске"
                }
            }
            ActionButton { text: "Протокол PDF"; enabled: !!run && !!fullWave; onClicked: savePdf() }
            ActionButton { text: "+  Новый замер"; primary: true; enabled: !!asset && plans.length>0; onClicked: edit("capture") }
        }
        RowLayout {
            visible: !!run; Layout.fillWidth: true; spacing: 15
            Metric {
                Layout.fillWidth: true; Layout.preferredWidth: 1; Layout.preferredHeight: 114
                title: "Разновременность полюсов"; value: run ? ms(run.report.result.spread_us) : ""
                alert: !!run && run.report.result.spread_us > run.plan.spread_us
                sub: run ? "Предел  "+ms(run.plan.spread_us)+" мс" + (prior ?
                    "     Δ  "+(run.report.result.spread_us>prior.report.result.spread_us?"+":"")+ms(run.report.result.spread_us-prior.report.result.spread_us)+" мс":"") : ""
            }
            Metric {
                Layout.fillWidth: true; Layout.preferredWidth: 1; Layout.preferredHeight: 114
                title: "Максимальный дребезг"; value: run ? ms(bounce(run)) : ""
                alert: !!run && bounce(run) > run.plan.bounce_us
                sub: run ? "Предел  "+ms(run.plan.bounce_us)+" мс" + (bounce(run) ?
                      "     Полюс "+["A","B","C"].filter(k => run.report.result.poles[k].bounce_us === bounce(run)).join(", ") : "") : ""
            }
            Metric {
                Layout.fillWidth: true; Layout.preferredWidth: 1; Layout.preferredHeight: 114
                title: "Собственное время"; value: run ? ms(run.report.result.own_us) : ""
                sub: run ? op(run)+"    ·    "+run.asset.serial : ""
            }
        }
        Rectangle {
            Layout.fillHeight: true; Layout.fillWidth: true
            color: "white"; border.color: "#dbe4ea"; radius: 12
            LabelText {
                anchors.centerIn: parent; visible: !run || !wave
                text: busy ? "Загрузка…" : !asset ? "Добавьте оборудование в реестр" : "Запустите замер, чтобы увидеть осциллограмму"
                font.pixelSize: 17; color: "#48637b"
            }
            ColumnLayout {
                anchors.fill: parent; anchors.margins: 17; spacing: 10
                visible: !!run && !!wave
                RowLayout {
                    Layout.fillWidth: true; spacing: 6
                    LabelText { text: "Осциллограмма"; font.bold: true; font.pixelSize: 18; Layout.fillWidth: true }
                    ActionButton { text: "Всё окно"; selected: zoomMode===0; light:true; onClicked: preset(0) }
                    ActionButton { text: "Переходы"; selected: zoomMode===1; light:true; onClicked: preset(1) }
                    ActionButton { text: "Дребезг"; selected: zoomMode===2; light:true; enabled: !!run && bounce(run)>0; onClicked: preset(2) }
                    Rectangle { width: 1; height: 24; color: "#d7e1e9" }
                    ActionButton {
                        text: prior ? "Убрать сравнение" : "Сравнить"
                        selected: !!prior; enabled: comparisons.length>0
                        onClicked: compare(prior ? -1 : 0)
                    }
                }
                RowLayout {
                    Layout.fillWidth: true; Layout.preferredHeight: 34; spacing: 9
                    Rectangle { width: 22; height: 3; color: "#087b96" }
                    LabelText { text: run ? date(run)+"   № "+run.id : ""; font.bold: true; color: "#235169"; font.pixelSize: 13 }
                    LabelText { visible: !!prior; text: "– –"; font.bold: true; color: "#7758af" }
                    Picker {
                        id: previousBox; visible: !!prior
                        implicitWidth: 190; implicitHeight: 34
                        model: comparisons.map(h => date(h)+"   № "+h.id)
                        onActivated: index => compare(index)
                    }
                    Item { Layout.fillWidth: true }
                    LabelText {
                        text: "Контакты A, B, C    /    Ток катушки · модель"
                        color: "#557187"; font.pixelSize: 13
                    }
                }
                Scope {
                    id: scope; Layout.fillWidth: true; Layout.fillHeight: true
                    record: win.run; previous: win.prior; wave: win.wave; overlay: win.overlay
                    low: win.low; high: win.high
                    onZoom: (center, factor) => win.zoom(center,factor)
                }
                Rectangle { color: "#e1e8ee"; Layout.fillWidth: true; height: 1 }
                RowLayout {
                    Layout.fillWidth: true
                    LabelText { text: "Δt   "+ms(scope.rightMark-scope.leftMark)+" мс"; color: "#3a4268"; font.bold: true; font.pixelSize: 15 }
                    Item { Layout.fillWidth: true }
                    LabelText { text: "Перетащите T1 и T2   ·   Колесо меняет масштаб"; color: "#587388"; font.pixelSize: 12 }
                    Item { Layout.fillWidth: true }
                    LabelText { text: "1 000 000 отсчётов"; color: "#0c6f80"; font.pixelSize: 13; font.bold: true }
                }
            }
        }
    }
    Rectangle {
        anchors { bottom: parent.bottom; bottomMargin: 14; horizontalCenter: parent.horizontalCenter }
        visible: !editor.visible && (errorText !== "" || notice !== "")
        radius: 9; color: errorText ? "#9d3a1a" : "#0f504c"
        width: Math.min(win.width-50, toast.implicitWidth+150); height: 58
        LabelText {
            id: toast; x: 17; height: parent.height; width: parent.width - 135; text: errorText || notice
            elide: Text.ElideMiddle; color: "white"
        }
        ActionButton {
            anchors.right: parent.right; anchors.rightMargin: 10; anchors.verticalCenter: parent.verticalCenter
            text: errorText ? "Обновить" : "Готово"
            onClicked: { if (errorText) load(); notice = ""; errorText = "" }
        }
    }
    Popup {
        id: editor
        anchors.centerIn: Overlay.overlay
        modal: true; focus: true; width: 496
        padding: 27
        closePolicy: busy ? Popup.NoAutoClose : Popup.CloseOnEscape
        Overlay.modal: Rectangle { color: "#7a102a41" }
        background: Rectangle { color: "white"; radius: 16 }
        onClosed: errorText = ""
        contentItem: ColumnLayout {
            spacing: 13
            LabelText {
                text: editorMode === "asset" ? "Новый объект" : editorMode === "plan" ? "План испытания" : "Новый замер"
                font.pixelSize: 23; font.bold: true
            }
            LabelText {
                Layout.fillWidth: true
                text: editorMode === "asset" ? "Карточка выключателя" : editorMode === "plan"
                      ? "План сохраняется отдельно от предыдущих испытаний" : (asset ? asset.serial+"   /   "+asset.site : "")
                color: "#526c80"; font.pixelSize: 13
            }
            ColumnLayout {
                visible: editorMode !== "capture"; spacing: 9
                LabelText { text: "Название"; font.bold: true }
                TextField { id: nameField; Layout.fillWidth: true; maximumLength: 100; selectByMouse: true }
            }
            ColumnLayout {
                visible: editorMode === "asset"; spacing: 9
                LabelText { text: "Заводской номер"; font.bold: true }
                TextField { id: serialField; Layout.fillWidth: true; maximumLength: 64; selectByMouse: true }
                LabelText { text: "Место установки"; font.bold: true }
                TextField { id: siteField; Layout.fillWidth: true; maximumLength: 100; selectByMouse: true }
            }
            ColumnLayout {
                visible: editorMode === "plan"; spacing: 9
                LabelText { text: "Операция"; font.bold: true }
                Picker { id: operationBox; Layout.fillWidth: true; model: ["Отключение","Включение"] }
                LabelText { text: "Предел разновременности, мкс"; font.bold: true }
                TextField { id: spreadField; Layout.fillWidth: true; maximumLength: 7; selectByMouse: true }
                LabelText { text: "Предел дребезга, мкс"; font.bold: true }
                TextField { id: bounceField; Layout.fillWidth: true; maximumLength: 7; selectByMouse: true }
            }
            ColumnLayout {
                visible: editorMode === "capture"; spacing: 11
                LabelText { text: "План испытания"; font.bold: true }
                Picker {
                    id: planBox; Layout.fillWidth: true; model: plans.map(p => "№ "+p.id+"   "+p.name)
                }
                LabelText {
                    property var p: plans[planBox.currentIndex] || null
                    text: p ? (p.operation==="open"?"Отключение":"Включение")+"    /    "+ms(p.spread_us)+" мс    /    "+ms(p.bounce_us)+" мс" : ""
                    color: "#536e83"
                }
                LabelText { text: "Сценарий симулятора"; font.bold: true }
                Picker { id: scenarioBox; Layout.fillWidth: true; model: ["Штатная работа","Задержка полюса и дребезг"] }
                LabelText {
                    text: "Чтение регистров по Modbus TCP. Команды на выключатель не передаются."
                    Layout.fillWidth: true; wrapMode: Text.WordWrap; font.pixelSize: 13; color: "#537083"
                }
            }
            LabelText {
                visible: !!errorText; text: errorText; Layout.fillWidth: true
                color: "#b34717"; wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.topMargin: 12; Layout.fillWidth: true
                ActionButton { text: "Отмена"; enabled: !busy; onClicked: editor.close() }
                Item { Layout.fillWidth: true }
                ActionButton {
                    text: busy ? "Выполнение…" : editorMode === "capture" ? "Считать замер" : "Сохранить"
                    primary: true; enabled: !busy; onClicked: submit()
                }
            }
        }
    }
    Timer {
        // GUI acceptance uses the same commands and REST responses as the controls.
        running: automated && !firmwareTest; interval: 225; repeat: true
        onTriggered: {
            if (busy) return
            if (errorText) { console.error(errorText); bridge.finish(false); return }
            function check(value) {
                if (!value) { console.error("Failed at step",demoStep); bridge.finish(false); return false }
                bridge.capture(demoStep++)
                return true
            }
            switch (demoStep) {
            case 0: if (check(run && run.id===8 && run.exceeded && fullWave)) compare(0); break
            case 1: if (check(prior && prior.id===7 && overlay)) preset(1); break
            case 2: if (check(high-low<15000 && scope.rightMark-scope.leftMark===6400)) preset(2); break
            case 3: if (check(scope.rightMark-scope.leftMark===700)) { scope.leftMark += 350 }; break
            case 4: if (check(scope.rightMark-scope.leftMark===350)) { preset(0) }; break
            case 5: if (check(zoomMode===0 && prior)) savePdf(); break
            case 6: if (check(pdfFile.length>0)) { notice=""; selectAsset(1) }; break
            case 7: if (check(asset.id===2 && run.scenario==="G01")) {
                edit("asset"); nameField.text="ВВ-110"; serialField.text="ВВ-110-034"; siteField.text="ПС Восточная · Ячейка 07"
            }; break
            case 8: if (check(editor.visible)) submit(); break
            case 9: if (check(asset.id===4 && !run)) {
                edit("plan"); nameField.text="Контроль после обслуживания"; spreadField.text="3500"; bounceField.text="500"
            }; break
            case 10: if (check(editor.visible)) submit(); break
            case 11: if (check(plans.length===4 && planBox.currentIndex===3)) submit(); break
            case 12: if (check(run && run.source==="modbus" && run.plan_id===4 && !run.exceeded)) {
                edit("capture"); scenarioBox.currentIndex=1
            }; break
            case 13: if (check(editor.visible)) submit(); break
            case 14: if (check(run && run.id===10 && run.exceeded && total===2)) compare(0); break
            case 15: if (check(prior && prior.id===9)) preset(1); break
            case 16: if (check(wave && overlay && zoomMode===1)) page(0,prior); break
            // An imported timestamp can sort ahead of a just-created run.
            case 17: if (check(run.id===9 && !run.exceeded && history[0].id===10)) bridge.finish(true); break
            }
        }
    }
}
