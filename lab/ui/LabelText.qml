import QtQuick
Text {
    color: "#172e44"
    font.pixelSize: 14
    font.family: Qt.platform.os === "windows" ? "Segoe UI" : "DejaVu Sans"
    textFormat: Text.PlainText
    elide: Text.ElideRight
    verticalAlignment: Text.AlignVCenter
}
