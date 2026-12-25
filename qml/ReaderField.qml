import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

TextField {
    required property real unit
    id: field
    signal revealRequested(var field)
    Layout.fillWidth: true
    implicitHeight: 48 * field.unit
    font.pixelSize: 18 * field.unit
    selectByMouse: true
    onAccepted: Qt.inputMethod.hide()
    onActiveFocusChanged: if (activeFocus) Qt.callLater(field.revealRequested, field)
    color: "black"
    background: Rectangle { color: "white"; border.color: "black"; border.width: parent.activeFocus ? 3 : 1 }
}
