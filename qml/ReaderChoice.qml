import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ComboBox {
    required property real unit
    id: choice
    implicitHeight: 48 * choice.unit
    font.pixelSize: 17 * choice.unit
    padding: 10 * choice.unit
    background: Rectangle { color: "white"; border.color: "black"; border.width: choice.activeFocus ? 3 : 1; radius: 3 * choice.unit }
    delegate: ItemDelegate {
        required property var modelData
        required property int index
        width: choice.width; implicitHeight: 48 * choice.unit
        text: modelData; font.pixelSize: 16 * choice.unit
        highlighted: choice.highlightedIndex === index
        Accessible.name: text
    }
}
