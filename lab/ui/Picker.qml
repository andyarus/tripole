import QtQuick
import QtQuick.Controls
ComboBox {
    id: picker
    implicitHeight: 40
    leftPadding: 12
    rightPadding: 33
    contentItem: LabelText { text: picker.displayText; color: "#20425b" }
    background: Rectangle {
        radius: 7; color: picker.hovered ? "#ecf6f6" : "#f6f9fc"
        border.color: picker.activeFocus ? "#18887b" : "#cedce6"
    }
    indicator: Canvas {
        x: parent.width - width - 13; y: (parent.height-height)/2; width: 12; height: 8
        onPaint: {
            let c = getContext("2d")
            c.strokeStyle = "#48647b"; c.lineWidth = 1.7
            c.beginPath(); c.moveTo(1,1); c.lineTo(6,6); c.lineTo(11,1); c.stroke()
        }
    }
    delegate: ItemDelegate {
        required property var modelData
        required property int index
        width: picker.width; height: 40
        highlighted: picker.highlightedIndex === index
        contentItem: LabelText { text: modelData }
    }
}
