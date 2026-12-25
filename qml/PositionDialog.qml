import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    required property var appWindow
    id: progressDialog
    objectName: "progressDialog"
    property string choice: "none"
    readonly property int revision: client.conflictRevision
    readonly property var positions: client.conflictPositions
    function sourceOf(position) { return position.local ? "reader" : "bookorbit" }
    onPositionsChanged: {
        if (choice !== "none" && !positions.some(function(position) {
            return position.canUse && sourceOf(position) === choice
        })) choice = "none"
    }
    onRevisionChanged: choice = "none"
    onOpened: choice = "none"
    anchors.centerIn: parent
    width: parent.width - 40 * appWindow.u
    height: parent.height - 40 * appWindow.u
    modal: true
    header: RowLayout {
        Text { text: qsTranslate("BookOrbit", "Choose reading position"); Layout.fillWidth: true; Layout.margins: 16 * appWindow.u; font.pixelSize: 22 * appWindow.u; font.bold: true }
        ReaderButton { unit: appWindow.u; objectName: "conflictLoginButton"; text: qsTranslate("BookOrbit", "Sign in"); visible: appWindow.loginRequired; Layout.rightMargin: 16 * appWindow.u; enabled: !client.busy; onClicked: appWindow.connectionForm(false) }
    }
    visible: client.progressConflict && !appWindow.addingConnection
    focus: true
    closePolicy: client.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
    onRejected: client.dismissConflict()
    Shortcut {
        sequence: "Back"
        enabled: progressDialog.visible && !client.busy
        onActivated: progressDialog.reject()
    }
    background: Rectangle { color: "white"; border.color: "black"; radius: 3 * appWindow.u }
    contentItem: ScrollView {
        id: conflictScroll
        clip: true; contentWidth: availableWidth
        ColumnLayout {
            width: conflictScroll.availableWidth
            spacing: 14 * appWindow.u
            Text { text: client.conflictDescription; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 22 * appWindow.u; font.bold: true }
            Text { text: qsTranslate("BookOrbit", "The reader and BookOrbit have different saved positions. Where would you like to continue?"); Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 18 * appWindow.u }
            Text { text: qsTranslate("BookOrbit", "Chapter and excerpt are from the book on this device."); Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u; color: "#444444" }
            Repeater {
                model: progressDialog.positions
                RadioButton {
                    required property var modelData
                    readonly property string positionSource: progressDialog.sourceOf(modelData)
                    objectName: modelData.local ? "conflictLocal" : "conflictRemote"
                    Layout.fillWidth: true
                    implicitHeight: positionContent.implicitHeight + 24 * appWindow.u
                    checked: progressDialog.choice === positionSource
                    enabled: !client.busy && modelData.canUse
                    onClicked: if (enabled) progressDialog.choice = positionSource
                    Accessible.name: modelData.source + ", " + (modelData.chapter || "") + ", " + modelData.percentage
                    indicator: Rectangle {
                        x: 10 * appWindow.u; y: 16 * appWindow.u
                        width: 22 * appWindow.u; height: width; radius: width / 2
                        color: "white"; border.color: "black"
                        Rectangle { anchors.centerIn: parent; width: 12 * appWindow.u; height: width; radius: width / 2; color: "black"; visible: progressDialog.choice === positionSource }
                    }
                    background: Rectangle { color: parent.checked ? "#eeeeee" : "white"; border.color: "black"; border.width: parent.checked ? 3 : 1; radius: 3 * appWindow.u }
                    contentItem: ColumnLayout {
                        id: positionContent
                        spacing: 6 * appWindow.u
                        Text { text: modelData.source; Layout.fillWidth: true; Layout.leftMargin: 40 * appWindow.u; Layout.rightMargin: 10 * appWindow.u; font.pixelSize: 20 * appWindow.u; font.bold: true }
                        Text { text: modelData.chapter || ""; textFormat: Text.PlainText; visible: text.length > 0; Layout.fillWidth: true; Layout.leftMargin: 40 * appWindow.u; Layout.rightMargin: 10 * appWindow.u; wrapMode: Text.Wrap; maximumLineCount: 2; elide: Text.ElideRight; font.pixelSize: 18 * appWindow.u }
                        Text { text: modelData.excerpt ? "«" + modelData.excerpt + "»" : modelData.chapter ? "" : qsTranslate("BookOrbit", "Chapter and excerpt unavailable"); textFormat: Text.PlainText; visible: text.length > 0; Layout.fillWidth: true; Layout.leftMargin: 40 * appWindow.u; Layout.rightMargin: 10 * appWindow.u; wrapMode: Text.Wrap; maximumLineCount: 3; elide: Text.ElideRight; font.pixelSize: 17 * appWindow.u }
                        Text { text: modelData.percentage; Layout.fillWidth: true; Layout.leftMargin: 40 * appWindow.u; Layout.rightMargin: 10 * appWindow.u; wrapMode: Text.Wrap; font.pixelSize: 15 * appWindow.u; color: "#444444" }
                        Text { text: modelData.notice || ""; visible: text.length > 0; Layout.fillWidth: true; Layout.leftMargin: 40 * appWindow.u; Layout.rightMargin: 10 * appWindow.u; wrapMode: Text.Wrap; font.pixelSize: 15 * appWindow.u }
                    }
                }
            }
            Text { text: progressDialog.choice === "reader" ? qsTranslate("BookOrbit", "The reader position will replace the position in BookOrbit.") : progressDialog.choice === "bookorbit" ? qsTranslate("BookOrbit", "The BookOrbit position will replace the reader position. All books in the built-in reader must be closed.") : qsTranslate("BookOrbit", "Both positions are saved. Choose one or decide later."); Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 16 * appWindow.u }
            Text { text: client.status; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 16 * appWindow.u }
        }
    }
    footer: ColumnLayout {
        spacing: 10 * appWindow.u
        ReaderButton { unit: appWindow.u; objectName: "applyConflict"; text: client.busy ? qsTranslate("BookOrbit", "Checking positions…") : progressDialog.choice === "reader" ? qsTranslate("BookOrbit", "Use reader position") : progressDialog.choice === "bookorbit" ? qsTranslate("BookOrbit", "Use BookOrbit position") : qsTranslate("BookOrbit", "Choose a position"); Layout.fillWidth: true; checked: true; enabled: !client.busy && client.authenticated && progressDialog.choice !== "none"; onClicked: client.resolveProgress(progressDialog.choice === "reader") }
        ReaderButton { unit: appWindow.u; objectName: "deferConflict"; text: qsTranslate("BookOrbit", "Decide later"); Layout.fillWidth: true; enabled: !client.busy; onClicked: client.dismissConflict() }
    }
}
