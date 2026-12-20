import QtQuick

// Drives the same controls as the operator. Every transition is gated by a
// response from the real lab service or a visible change in its journal.
Item {
    id: test
    required property var panel
    required property var lab
    required property bool running
    required property bool film
    property int stage: 0
    property int nextImage: 1000
    property int segments: 0
    property real started: 0
    property real entered: 0
    property var before: null
    property bool pausedImage: false
    property int savedCount: 0

    function next(number) {
        stage = number
        entered = Date.now()
    }
    function shot(id) {
        bridge.capture(id)
        if (film) console.info("UART capture",id,"next frame",nextImage)
    }
    function fail(reason) {
        console.error("UART acceptance step",stage,reason)
        bridge.finish(false)
    }
    Timer {
        interval: 250
        running: test.running && test.film && test.stage > 0
        repeat: true
        onTriggered: bridge.capture(test.nextImage++)
    }
    Timer {
        running: test.running
        interval: 120; repeat: true
        onTriggered: test.advance()
    }
    function advance() {
        let now = Date.now()
        if (!started) started = now
        if (now-started > 49000) { fail("timeout"); return }
        if (lab.errorText || panel.link.failed) { fail(lab.errorText || panel.link.message); return }
        if (lab.busy || panel.actionPending) return
        const data = panel.snapshot
        const elapsed = now-entered
        switch (stage) {
        case 0:
            if (!lab.asset || !lab.run || !lab.fullWave) return
            savedCount = lab.total
            lab.switchPage(true)
            next(1)
            break
        case 1:
            if (!panel.live || !panel.canSave || data.latest !== "O02" || !data.rate_hz) return
            if (data.version !== "0.4.0" || data.tasks.length !== 5 || data.queues.length !== 5
                || !data.tick_hz || !data.ram_used || !data.flash_used || data.min_stack < 128) {
                fail("invalid telemetry"); return
            }
            before = data
            next(2)
            break
        case 2:
            if (!panel.live || data.uptime_ms <= before.uptime_ms || data.received <= before.received
                || !data.tasks.every((t,i) => t.runs > before.tasks[i].runs)) return
            if (film && segments < 6) {
                if (elapsed >= (segments+1)*500) shot(10+segments++)
                return
            }
            shot(0)
            before = data
            panel.link.command("c")
            next(3)
            break
        case 3:
            if (!panel.live || data.crc_errors <= before.crc_errors || data.lost <= before.lost) return
            if (!panel.link.events.some(e => e.kind === "error")) return
            if (film && elapsed < 2200) return
            shot(1)
            before = data
            if (film) {
                panel.link.command("b")
                next(4)
            } else next(5)
            break
        case 4:
            if (elapsed < 2000 || !panel.live || data.dropped <= before.dropped) return
            shot(20)
            next(5)
            break
        case 5:
            if (!panel.live || !panel.canSave) return
            before = data
            panel.link.command("h")
            next(6)
            break
        case 6:
            if (!panel.live) return
            if (film && !pausedImage && elapsed > 750) {
                shot(21)
                pausedImage = true
            }
            if (!(data.faults & 2) || data.watchdogs <= before.watchdogs) return
            if (panel.canSave) { fail("stalled reading can be saved"); return }
            shot(2)
            before = data
            next(7)
            break
        case 7:
            if (!panel.live || !(data.faults & 2)) return
            if (film && elapsed < 2100) return
            if (film) shot(22)
            panel.link.command("r")
            next(8)
            break
        case 8:
            if (!panel.live || data.faults || !panel.canSave || data.seq <= before.seq
                || data.tasks[1].runs <= before.tasks[1].runs || data.latest !== "O02") return
            shot(3)
            segments = 0
            next(9)
            break
        case 9:
            if (!panel.canSave) return
            if (film && segments < 3) {
                if (elapsed >= (segments+1)*800) shot(23+segments++)
                return
            }
            panel.saveReading()
            next(10)
            break
        case 10:
            if (panel.visible || !lab.fullWave || !lab.run || elapsed < 250) return
            if (lab.total !== savedCount+1 || lab.run.source !== "firmware"
                || lab.run.scenario !== "O02" || lab.run.report.result.spread_us !== 6400
                || lab.bounce(lab.run) !== 700 || !lab.history.some(h => h.id === lab.run.id)) {
                fail("incorrect saved measurement"); return
            }
            if (film && elapsed < 1800) return
            shot(4)
            lab.preset(1)
            next(11)
            break
        case 11:
            if (!lab.wave || lab.zoomMode !== 1 || elapsed < (film ? 1800 : 250)) return
            shot(5)
            lab.preset(2)
            next(12)
            break
        case 12:
            if (!lab.wave || lab.zoomMode !== 2 || elapsed < (film ? 1800 : 250)) return
            shot(6)
            lab.savePdf()
            if (!lab.pdfFile) { fail("PDF generation failed"); return }
            bridge.finish(true)
            break
        }
    }
}
