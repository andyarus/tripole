import QtQuick

// A single outstanding poll. A command supersedes an older GET, never another command.
Item {
    id: channel
    property var report: ({})
    property var events: []
    property var rates: []
    property string eventSignature: ""
    property string pending: ""
    property int token: 100000
    property string message: ""
    property string unavailable: ""
    property bool failed: false
    property bool service: false
    property bool queried: false
    property bool awaitingStatus: false
    readonly property bool live: service && !!report.live && !!report.connected
    readonly property bool actionPending: pending === "save" || pending === "command"
    readonly property bool healthy: live && report.faults === 0
    signal saved(var row)
    signal connectionChanged(bool available)

    function fetch() {
        if (visible && !pending) {
            pending = "status"
            bridge.request(++token,"firmware","")
        }
    }
    function send(endpoint,body) {
        if (actionPending || !visible || !live) return
        feedback.stop()
        pending = endpoint
        awaitingStatus = true
        failed = false
        message = ""
        bridge.request(++token,"firmware/"+endpoint,JSON.stringify(body))
    }
    function command(key) { send("command",{command:key}) }

    function update(data) {
        report = data
        const next = JSON.stringify(data.events || [])
        if (next !== eventSignature) {
            eventSignature = next
            events = data.events || []
        }
        if (live && typeof data.rate_hz === "number")
            rates = rates.slice(-47).concat([data.rate_hz])
        else rates = []
    }
    function response(id,status,data) {
        if (token !== id || !pending) return
        const completed = pending
        pending = ""
        service = status !== 0
        connectionChanged(service)
        queried = true
        if (completed === "status") {
            if (status === 200) {
                unavailable = ""
                update(data)
                awaitingStatus = false
                expiry.restart()
            } else {
                unavailable = data.error || "Сервис не отвечает"
                report = {}
                rates = []
            }
            return
        }
        if (status === 201 && completed === "save") {
            saved(data)
            return
        }
        failed = status !== 201
        message = failed ? (data.error || "Нет ответа от сервиса") : "Команда отправлена по UART"
        feedback.restart()
        fetch()
    }

    Connections {
        target: bridge
        function onReceived(token,status,data) { channel.response(token,status,data) }
    }
    Timer { interval: 250; repeat: true; running: channel.visible; onTriggered: channel.fetch() }
    Timer { id: feedback; interval: 2500; onTriggered: channel.message = "" }
    Timer {
        id: expiry; interval: 1900
        onTriggered: {
            // The service itself can stop while the last valid response is still on screen.
            channel.report = {}
            channel.rates = []
            channel.service = false
            channel.unavailable = "Нет свежего ответа сервиса"
            channel.connectionChanged(false)
        }
    }
    onVisibleChanged: {
        if (visible) fetch()
        else {
            expiry.stop()
            feedback.stop()
            token++
            pending = ""; queried = false
            failed = false; awaitingStatus = false
            report = {}; rates = []
            unavailable = ""; message = ""
        }
    }
}
