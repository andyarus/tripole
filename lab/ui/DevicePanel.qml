import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: panel
    required property var assets
    required property var plans
    signal saved(var row)
    signal connectionChanged(bool available)
    readonly property alias link: channel
    readonly property alias snapshot: channel.report
    readonly property bool actionPending: channel.actionPending
    readonly property bool live: channel.live
    readonly property bool stalled: live && !channel.healthy
    readonly property real scaleY: Math.min(1,Math.max(0,(height-682)/150))
    readonly property int edge: Math.round(14+scaleY*7)
    readonly property int gap: Math.round(10+scaleY*4)
    readonly property bool compact: width < 1250
    readonly property color normal: "#00796d"
    readonly property color alert: "#b74b15"
    readonly property color secondary: "#516d82"
    readonly property color ink: "#172e44"
    readonly property var tasks: live ? (snapshot.tasks || []) : []
    readonly property var queues: live ? (snapshot.queues || []) : []
    readonly property var operations: ["O01","O02","G01","G02"]
    readonly property var scenarioLabels: ["O01 · Отключение", "O02 · Отключение с задержкой",
                                          "G01 · Включение", "G02 · Включение с задержкой"]
    readonly property string scenario: (live && snapshot.scenario) || ""
    readonly property string operation: scenario ? (scenario[0] === "O" ? "open" : "close") : ""
    readonly property var matching: plans.filter(p => p.operation === operation)
    readonly property bool canSave: live && !stalled && !channel.awaitingStatus && !!snapshot.can_save &&
                                    snapshot.latest === scenario && scenarioBox.currentIndex === operations.indexOf(scenario) &&
                                    !!matching[planBox.currentIndex] && !!assets[objectBox.currentIndex]
    readonly property string stateText: {
        if (!channel.queried) return "Подключение…"
        if (channel.unavailable) return "Сервис недоступен"
        if (!snapshot.enabled) return "UART отключён"
        if (!snapshot.connected) return "Ожидание UART"
        return live ? "UART на связи" : "Нет телеметрии"
    }
    property var taskLabels: ["Измерение", "Фильтр", "Кодирование", "Передача", "Диагностика"]
    property var queueLabels: ["На фильтрацию", "На кодирование", "Передача UART", "Команды RX", "Диагностика"]

    function value(v) { return typeof v === "number" ? String(v) : "—" }
    function decimal(v) { return typeof v === "number" ? v.toFixed(1).replace(".",",") : "—" }
    function duration(ms) {
        let seconds = Math.floor(ms/1000)
        const two = n => (n < 10 ? "0" : "") + n
        return [two(Math.floor(seconds/3600)),two(Math.floor(seconds/60)%60),two(seconds%60)].join(":")
    }
    function selectAsset(a) {
        objectBox.currentIndex = a ? assets.findIndex(item => item.id === a.id) : -1
    }
    function saveReading() {
        if (canSave) channel.send("save", {asset_id:assets[objectBox.currentIndex].id,
                                         plan_id:matching[planBox.currentIndex].id})
    }
    function selectScenario(i) {
        // A successful write is not an acknowledgement. Keep the reported scenario
        // until the diagnostic packet from the emulator confirms the change.
        scenarioBox.currentIndex = operations.indexOf(scenario)
        if (i >= 0 && i < operations.length && operations[i] !== scenario)
            channel.command(String(i+1))
    }
    onScenarioChanged: scenarioBox.currentIndex = operations.indexOf(scenario)
    onMatchingChanged: planBox.currentIndex = matching.length ? 0 : -1

    UartStatus {
        id: channel
        onSaved: row => panel.saved(row)
        onConnectionChanged: available => panel.connectionChanged(available)
    }
    component Card: Rectangle {
        color: "white"; border.color: "#dbe4ea"; radius: 11
    }
    component Caption: LabelText {
        font.pixelSize: panel.compact ? 12 : 13; color: panel.secondary
    }
    component Title: LabelText {
        font.pixelSize: panel.compact ? 16 : 17; font.bold: true
    }
    component Dot: Rectangle {
        width: 8; height: 8; radius: 4; color: "#178c7f"
    }
    component Bar: Rectangle {
        id: track
        property real fraction
        property color fill: "#139285"
        height: 6; radius: 3; color: "#e8f0f4"; clip: true
        Rectangle {
            width: track.width * Math.max(0,Math.min(1,track.fraction))
            height: track.height; radius: track.radius
            color: track.fill
        }
    }
    component Indicator: Card {
        id: box
        property string heading
        property string reading
        property string subtext
        property color emphasis: panel.ink
        property bool small: false
        Layout.fillWidth: true; Layout.preferredWidth: 1; Layout.fillHeight: true
        ColumnLayout {
            anchors { fill: parent; margins: panel.compact ? 12 : 15 }
            spacing: 0
            Caption { Layout.fillWidth: true; text: box.heading }
            LabelText {
                text: box.reading; color: box.emphasis; font.bold: true
                font.pixelSize: (box.small ? 18 : 23)+Math.round(panel.scaleY*3)
                Layout.fillHeight: true; Layout.fillWidth: true
            }
            Caption { Layout.fillWidth: true; text: box.subtext }
        }
    }
    component Memory: ColumnLayout {
        id: memory
        property string label
        property real amount
        property real limit
        property color tone
        spacing: 3
        RowLayout {
            LabelText { text: memory.label; font.pixelSize: 13; font.bold: true; Layout.fillWidth: true }
            Caption {
                text: panel.live && memory.limit ? panel.decimal(memory.amount/1024)+" / "+memory.limit/1024+" КиБ" : "—"
            }
        }
        Bar { Layout.fillWidth: true; fraction: memory.limit ? memory.amount/memory.limit : 0; fill: memory.tone }
    }

    ColumnLayout {
        anchors.fill: parent; anchors.margins: panel.edge
        spacing: panel.gap
        RowLayout {
            Layout.fillWidth: true; Layout.preferredHeight: 46 + 6*panel.scaleY
            spacing: 16
            ColumnLayout {
                Layout.fillWidth: true; spacing: 5
                LabelText {
                    text: "Диагностика устройства"
                    font.bold: true; font.pixelSize: 23; Layout.fillWidth: true
                }
                Caption {
                    Layout.fillWidth: true
                    text: panel.live ? "QEMU   /   LM3S6965EVB   /   ARM Cortex-M3   /   Прошивка "+panel.snapshot.version
                         : channel.unavailable ? channel.unavailable
                         : channel.queried && !panel.snapshot.enabled ? "Запустите лабораторию с параметром --firmware и путём к ELF."
                         : "Ожидание пакета состояния от QEMU · ARM Cortex-M3"
                }
            }
            Rectangle {
                width: badge.implicitWidth+30; height: 34; radius: 17
                color: panel.live ? "#d9f2ea" : "#fff0dc"
                Row {
                    id: badge; anchors.centerIn: parent; spacing: 8
                    Dot { anchors.verticalCenter: parent.verticalCenter; color: panel.live ? panel.normal : panel.alert }
                    LabelText {
                        text: panel.stateText; color: panel.live ? panel.normal : panel.alert
                        font.bold: true; font.pixelSize: 13
                    }
                }
            }
            Rectangle { width: 1; height: 36; color: "#d2dee7" }
            ColumnLayout {
                Layout.preferredWidth: 132; spacing: 2
                Caption { text: "Время работы" }
                LabelText {
                    text: panel.live ? panel.duration(panel.snapshot.uptime_ms) : "—"
                    font.bold: true; font.pixelSize: 21
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true; Layout.preferredHeight: 91 + 16*panel.scaleY; Layout.fillHeight: false
            Layout.maximumHeight: 91 + 16*panel.scaleY
            spacing: panel.gap
            Indicator {
                heading: "Приём измерений"
                reading: panel.live ? panel.decimal(panel.snapshot.rate_hz)+" Гц" : "—"
                emphasis: panel.normal
                subtext: "Принято   " + panel.value(panel.snapshot.received) + "    ·    № " + panel.value(panel.snapshot.seq)
                Canvas {
                    id: trend
                    anchors.right: parent.right; anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width * 0.39; height: 32
                    property var points: channel.rates
                    onPointsChanged: requestPaint()
                    onPaint: {
                        const c = getContext("2d")
                        c.reset()
                        c.clearRect(0,0,width,height)
                        if (points.length < 2) return
                        const top = Math.max(5,Math.max.apply(null,points))
                        c.strokeStyle="#168b81"; c.lineWidth=2; c.lineJoin="round"
                        c.beginPath()
                        for (let i=0;i<points.length;i++) {
                            const x=width*i/(points.length-1)
                            const y=height-2-(height-4)*points[i]/top
                            if (i===0) c.moveTo(x,y)
                            else c.lineTo(x,y)
                        }
                        c.stroke()
                        c.lineTo(width,height); c.lineTo(0,height); c.closePath()
                        c.fillStyle="#dff3ef"; c.fill()
                    }
                }
            }
            Indicator {
                heading: "Ошибки CRC"
                reading: panel.value(panel.snapshot.crc_errors)
                emphasis: panel.snapshot.crc_errors ? panel.alert : panel.ink
                subtext: "Пропуски   "+panel.value(panel.snapshot.lost)+"    ·    Дубли   "+panel.value(panel.snapshot.duplicates)
            }
            Card {
                Layout.fillWidth: true; Layout.preferredWidth: 1; Layout.fillHeight: true
                ColumnLayout {
                    anchors.fill: parent; anchors.margins: panel.compact ? 12 : 15
                    spacing: 7
                    Memory {
                        label: "RAM"; tone: "#158d83"
                        amount: panel.snapshot.ram_used || 0
                        limit: panel.snapshot.ram_total || 0
                    }
                    Memory {
                        label: "Flash"; tone: "#5179c1"
                        amount: panel.snapshot.flash_used || 0
                        limit: panel.snapshot.flash_total || 0
                    }
                }
            }
            Indicator {
                heading: "Программный watchdog"
                small: true
                reading: !panel.live ? "Нет данных" : panel.stalled ? "Нет прогресса" : "В норме"
                emphasis: !panel.live ? panel.secondary : panel.stalled ? panel.alert : panel.normal
                color: panel.stalled ? "#fff3e7" : "white"
                border.color: panel.stalled ? "#eab889" : "#dbe4ea"
                subtext: "Срабатывания   "+(panel.live ? panel.snapshot.watchdogs : "—")
            }
        }

        GridLayout {
            Layout.fillWidth: true; Layout.fillHeight: true
            rowSpacing: panel.gap; columnSpacing: panel.gap; columns: 2
            Card {
                Layout.fillWidth: true; Layout.preferredWidth: 59
                Layout.fillHeight: true; Layout.preferredHeight: 58
                ColumnLayout {
                    anchors.fill: parent; anchors.margins: 13; spacing: 4
                    RowLayout {
                        Layout.leftMargin: 4; Layout.rightMargin: 4; Layout.bottomMargin: 3
                        Title { text: "Задачи FreeRTOS"; Layout.fillWidth: true }
                        Caption { text: "Частота тиков   "+(panel.live ? panel.snapshot.tick_hz+" Гц" : "—") }
                    }
                    RowLayout {
                        Layout.leftMargin: 7; Layout.rightMargin: 7; spacing: 8
                        Caption { text: "Задача"; Layout.fillWidth: true }
                        Caption { text: "Приоритет"; Layout.preferredWidth: 75; horizontalAlignment: Text.AlignHCenter }
                        Caption { text: "Циклы"; Layout.preferredWidth: panel.compact ? 68 : 84; horizontalAlignment: Text.AlignRight }
                        Caption { text: "Пауза, мс"; Layout.preferredWidth: panel.compact ? 81 : 100; horizontalAlignment: Text.AlignRight }
                        Caption {
                            text: "Мин. свободно / стек, Б"; Layout.preferredWidth: panel.compact ? 165 : 193
                            horizontalAlignment: Text.AlignRight
                        }
                    }
                    Repeater {
                        model: 5
                        delegate: Rectangle {
                            id: taskRow
                            required property int index
                            property var entry: panel.tasks[index] || null
                            property bool alarm: !!entry && !!(panel.snapshot.faults & (1 << index))
                            Layout.fillWidth: true; Layout.fillHeight: true; Layout.preferredHeight: 1
                            radius: 6
                            color: alarm ? "#ffeedc" : index % 2 === 0 ? "#f4f8fa" : "#ffffff"
                            RowLayout {
                                anchors.fill: parent; anchors.leftMargin: 7; anchors.rightMargin: 7; spacing: 8
                                Dot { color: !taskRow.entry ? "#b3c5d0" : taskRow.alarm ? panel.alert : panel.normal }
                                LabelText {
                                    text: panel.taskLabels[taskRow.index]; font.bold: true
                                    Layout.fillWidth: true; font.pixelSize: panel.compact ? 13 : 14
                                    color: taskRow.alarm ? panel.alert : panel.ink
                                }
                                LabelText {
                                    text: taskRow.entry ? taskRow.entry.priority : "—"
                                    Layout.preferredWidth: 75; horizontalAlignment: Text.AlignHCenter
                                }
                                LabelText {
                                    text: taskRow.entry ? taskRow.entry.runs : "—"
                                    Layout.preferredWidth: panel.compact ? 68 : 84; horizontalAlignment: Text.AlignRight
                                }
                                LabelText {
                                    text: taskRow.entry ? taskRow.entry.age_ms : "—"
                                    Layout.preferredWidth: panel.compact ? 81 : 100; horizontalAlignment: Text.AlignRight
                                    color: taskRow.alarm ? panel.alert : panel.ink; font.bold: taskRow.alarm
                                }
                                RowLayout {
                                    Layout.preferredWidth: panel.compact ? 165 : 193; Layout.fillWidth: false; spacing: 10
                                    Bar {
                                        Layout.fillWidth: true; Layout.leftMargin: 16
                                        fraction: taskRow.entry ? taskRow.entry.free_min_bytes/taskRow.entry.stack_bytes : 0
                                        fill: taskRow.entry && taskRow.entry.free_min_bytes < 128 ? "#d06531" : "#199287"
                                    }
                                    LabelText {
                                        text: taskRow.entry ? taskRow.entry.free_min_bytes+" / "+taskRow.entry.stack_bytes : "—"
                                        Layout.preferredWidth: 98; horizontalAlignment: Text.AlignRight; font.pixelSize: 13
                                    }
                                }
                            }
                        }
                    }
                    Caption {
                        Layout.fillWidth: true; Layout.leftMargin: 4; Layout.topMargin: 3
                        text: "Минимальный запас стека   "+(panel.live ? panel.snapshot.min_stack+" Б" : "—")+
                              "     ·     Отфильтровано помех   "+(panel.live ? panel.snapshot.noise : "—")
                    }
                }
            }

            Card {
                Layout.fillWidth: true; Layout.preferredWidth: 41
                Layout.fillHeight: true; Layout.preferredHeight: 58
                ColumnLayout {
                    anchors.fill: parent; anchors.margins: 15; spacing: 4
                    RowLayout {
                        Layout.bottomMargin: 3
                        Title { text: "Очереди"; Layout.fillWidth: true }
                        Caption { text: "Прерывания RX   "+(panel.live ? panel.snapshot.rx_irqs : "—") }
                    }
                    RowLayout {
                        Caption { text: "Канал"; Layout.fillWidth: true }
                        Caption { text: "Занято / ёмкость"; Layout.preferredWidth: 122; horizontalAlignment: Text.AlignRight }
                        Caption { text: "Пик"; Layout.preferredWidth: 54; horizontalAlignment: Text.AlignRight }
                    }
                    Repeater {
                        model: 5
                        delegate: RowLayout {
                            id: queueRow
                            required property int index
                            property var entry: panel.queues[index] || null
                            Layout.fillWidth: true; Layout.fillHeight: true; Layout.preferredHeight: 1
                            LabelText {
                                text: panel.queueLabels[queueRow.index]
                                Layout.preferredWidth: panel.compact ? 127 : 151
                                font.pixelSize: panel.compact ? 13 : 14
                            }
                            Bar {
                                Layout.fillWidth: true
                                fraction: queueRow.entry ? queueRow.entry.depth / queueRow.entry.capacity : 0
                                fill: fraction >= 1 ? "#d06531" : "#158d83"
                                Rectangle {
                                    anchors.verticalCenter: parent.verticalCenter
                                    visible: !!queueRow.entry && queueRow.entry.peak > 0
                                    x: queueRow.entry ? Math.max(0,parent.width*queueRow.entry.peak/queueRow.entry.capacity-2) : 0
                                    radius: 1; height: 6; width: 2; color: "#345d78"
                                }
                            }
                            LabelText {
                                text: queueRow.entry ? queueRow.entry.depth+" / "+queueRow.entry.capacity : "—"
                                Layout.preferredWidth: 68; horizontalAlignment: Text.AlignRight; font.bold: true
                            }
                            LabelText {
                                text: queueRow.entry ? queueRow.entry.peak : "—"
                                Layout.preferredWidth: 54; horizontalAlignment: Text.AlignRight
                            }
                        }
                    }
                    Caption {
                        Layout.fillWidth: true; Layout.topMargin: 3
                        text: "Сброшено при заполнении   "+(panel.live ? panel.snapshot.dropped : "—")
                        color: panel.live && panel.snapshot.dropped ? panel.alert : panel.secondary
                    }
                }
            }

            Card {
                Layout.fillWidth: true; Layout.preferredWidth: 59
                Layout.fillHeight: true; Layout.preferredHeight: 42
                ColumnLayout {
                    anchors.fill: parent; anchors.margins: 15; spacing: 7
                    RowLayout {
                        Title { text: "События"; Layout.fillWidth: true }
                        Caption {
                            text: "Неверные кадры   "+panel.value(panel.snapshot.invalid)+
                                  "    ·    Переподключения   "+panel.value(panel.snapshot.reconnects)
                        }
                    }
                    ListView {
                        id: log
                        Layout.fillWidth: true; Layout.fillHeight: true
                        readonly property int rows: Math.max(1,Math.floor(height / (25+3*panel.scaleY)))
                        model: channel.events; clip: true
                        ScrollBar.vertical: ScrollBar {}
                        delegate: Item {
                            id: logRow
                            required property var modelData
                            width: log.width - 14
                            height: Math.max(log.height/log.rows,eventMessage.implicitHeight+7)
                            RowLayout {
                                anchors.fill: parent; spacing: 12
                                Caption { text: logRow.modelData.at; Layout.preferredWidth: 70 }
                                Dot { color: logRow.modelData.kind === "error" ? "#d1672f"
                                           : logRow.modelData.kind === "ok" ? "#158d83" : "#5583c8" }
                                LabelText {
                                    id: eventMessage
                                    text: logRow.modelData.message; wrapMode: Text.Wrap
                                    Layout.fillWidth: true; font.pixelSize: panel.compact ? 13 : 14
                                    color: logRow.modelData.kind === "error" ? panel.alert : panel.ink
                                }
                            }
                        }
                        Caption {
                            anchors.centerIn: parent; visible: log.count === 0
                            text: "Событий пока нет"
                        }
                    }
                }
            }

            Card {
                Layout.fillWidth: true; Layout.preferredWidth: 41
                Layout.fillHeight: true; Layout.preferredHeight: 42
                ColumnLayout {
                    anchors.fill: parent; anchors.margins: 15; spacing: 5
                    RowLayout {
                        Title { text: "Проверка отказов"; Layout.fillWidth: true }
                        Caption { text: "Только QEMU" }
                    }
                    GridLayout {
                        Layout.fillWidth: true; Layout.fillHeight: true
                        columns: 3; columnSpacing: 7; rowSpacing: 6
                        Repeater {
                            model: [
                                {key:"c",label:"Ошибка CRC"},
                                {key:"t",label:"Обрыв кадра"},
                                {key:"b",label:"Перегрузка"},
                                {key:"h",label:"Остановить фильтр"},
                                {key:"r",label:"Восстановить"}
                            ]
                            delegate: ActionButton {
                                required property var modelData
                                text: modelData.label
                                Layout.fillWidth: true; Layout.preferredWidth: modelData.key === "h" ? 2 : 1
                                Layout.columnSpan: modelData.key === "h" ? 2 : 1
                                Layout.preferredHeight: 32 + 5*panel.scaleY
                                selected: modelData.key === "r"; primary: selected && panel.stalled
                                enabled: panel.live && !panel.actionPending && (!panel.stalled || modelData.key === "r")
                                onClicked: channel.command(modelData.key)
                            }
                        }
                    }
                    Caption {
                        text: channel.message || (panel.stalled ? "Задача остановлена. Возобновите работу."
                            : "Команды меняют работу прошивки в эмуляторе.")
                        color: (channel.message ? channel.failed : panel.stalled) ? panel.alert : panel.secondary
                        Layout.fillWidth: true
                    }
                }
            }
        }

        Card {
            Layout.fillWidth: true; Layout.preferredHeight: 81+panel.scaleY*8
            RowLayout {
                anchors.fill: parent; anchors.margins: 14; spacing: panel.gap
                ColumnLayout {
                    Layout.fillWidth: true; Layout.preferredWidth: 35; spacing: 4
                    Caption { text: "Сценарий прошивки" }
                    Picker {
                        id: scenarioBox; Layout.fillWidth: true; Layout.preferredHeight: 35
                        model: panel.scenarioLabels
                        enabled: panel.live && !panel.actionPending && !panel.stalled
                        currentIndex: -1
                        displayText: panel.scenario ? currentText : "—"
                        onActivated: i => panel.selectScenario(i)
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true; Layout.preferredWidth: 22; spacing: 4
                    Caption { text: "Оборудование" }
                    Picker {
                        id: objectBox; Layout.fillWidth: true; Layout.preferredHeight: 35
                        model: panel.assets.map(a => a.serial)
                        enabled: !panel.actionPending && count > 0
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true; Layout.preferredWidth: 40; spacing: 4
                    Caption { text: "План испытания" }
                    Picker {
                        id: planBox; Layout.fillWidth: true; Layout.preferredHeight: 35
                        model: panel.matching.map(p => "№ "+p.id+"   "+p.name)
                        enabled: !panel.actionPending && count > 0
                        displayText: panel.live ? (count ? currentText : "Нет подходящего плана") : "—"
                    }
                }
                ActionButton {
                    Layout.alignment: Qt.AlignBottom; Layout.preferredHeight: 37
                    Layout.preferredWidth: panel.compact ? 191 : 225
                    text: channel.pending === "save" ? "Сохранение…" : "Сохранить в журнал"
                    primary: true; enabled: panel.canSave; onClicked: panel.saveReading()
                }
            }
        }
    }
}
