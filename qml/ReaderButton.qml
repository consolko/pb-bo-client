import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Button {
    required property real unit
    id: action
    implicitHeight: action.icon.source.toString().length ? 48 * action.unit : Math.max(48 * action.unit, contentItem.implicitHeight + padding * 2)
    font.pixelSize: 17 * action.unit
    padding: 10 * action.unit
    Accessible.name: text
    ToolTip.text: text
    ToolTip.visible: hovered && icon.source.toString().length > 0
    ToolTip.delay: 600
    background: Rectangle {
        color: action.down || action.checked ? (action.icon.source.toString().length ? "#dddddd" : "black") : "white"
        border.color: action.enabled ? "black" : "#999999"
        border.width: action.activeFocus ? 3 : 1
        radius: 3 * action.unit
    }
    contentItem: Item {
        implicitWidth: action.icon.source.toString().length ? 28 * action.unit : buttonText.implicitWidth
        implicitHeight: action.icon.source.toString().length ? 28 * action.unit : Math.max(buttonText.implicitHeight, 28 * action.unit)
        Text {
            id: buttonText
            objectName: action.objectName + "Label"
            anchors.fill: parent
            visible: !action.icon.source.toString().length
            text: action.text
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            font: action.font
            color: !action.enabled ? "#777777" : (action.down || action.checked ? "white" : "black")
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        Image {
            objectName: action.objectName + "Icon"
            anchors.centerIn: parent
            width: 28 * action.unit; height: width
            source: action.icon.source
            visible: source.toString().length > 0
            sourceSize.width: width; sourceSize.height: height
            opacity: action.enabled ? 1 : 0.4
            Accessible.ignored: true
        }
    }
}
