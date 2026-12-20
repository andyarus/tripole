import QtQuick
Rectangle {
    id: tile
    property string title
    property string value
    property string sub
    property bool alert
    color: "white"
    border.color: "#dbe4ea"
    radius: 12
    LabelText { x: 19; y: 14; width: parent.width - 35; text: tile.title; color: "#52687b"; font.pixelSize: 14 }
    Row {
        x: 18; y: 36; spacing: 7
        LabelText {
            text: tile.value; font.pixelSize: 30; font.bold: true
            color: tile.alert ? "#bd480f" : "#16324b"
        }
        LabelText { y: 13; text: "мс"; font.pixelSize: 16; color: "#60788b" }
    }
    LabelText {
        x: 19; y: 81; width: parent.width - 31; text: tile.sub
        font.pixelSize: 13; color: tile.alert ? "#b6460c" : "#597187"
    }
}
