import QtQuick
import QtQuick.Controls
Button {
    id: control
    property bool primary: false
    property bool selected: false
    property bool light: false
    implicitWidth: label.implicitWidth + 28
    implicitHeight: 38
    opacity: enabled ? 1 : 0.45
    contentItem: LabelText {
        id: label
        text: control.text
        horizontalAlignment: Text.AlignHCenter
        font.pixelSize: 13
        font.bold: true
        color: control.primary ? "white" : control.selected ? "#00746c" : "#29435a"
    }
    background: Rectangle {
        radius: 8
        color: control.primary ? (control.down ? "#005951" : control.hovered ? "#00776d" : "#008478")
             : control.selected ? "#dbf3ee" : control.hovered || control.down ? "#eaf0f5" : "white"
        border.color: control.visualFocus ? "#3074af" : control.light || control.primary || control.selected
            ? "transparent" : "#d4dfe7"
    }
}
