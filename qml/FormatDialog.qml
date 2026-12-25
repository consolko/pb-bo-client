import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    required property var appWindow
    id: formatDialog
    objectName: "formatDialog"
    anchors.centerIn: parent
    width: parent.width - 40 * appWindow.u
    modal: true
    closePolicy: Popup.CloseOnEscape
    header: Text { text: qsTranslate("BookOrbit", "Choose a format"); padding: 16 * appWindow.u; font.pixelSize: 22 * appWindow.u; font.bold: true }
    contentItem: ColumnLayout {
        spacing: 12 * appWindow.u
        ListView {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(contentHeight, appWindow.height * 0.5)
            clip: true; spacing: 6 * appWindow.u
            model: appWindow.detailData.files || []
            ScrollBar.vertical: ScrollBar { }
            delegate: ReaderButton {
                unit: appWindow.u
                required property var modelData
                objectName: "file-" + modelData.id
                width: ListView.view.width
                implicitHeight: Math.max(64 * appWindow.u, contentItem.implicitHeight + 20 * appWindow.u)
                text: modelData.format + (modelData.sizeLabel ? " · " + modelData.sizeLabel : "") + (modelData.filename ? "\n" + modelData.filename : "") + "\n" + (modelData.supportsPosition ? qsTranslate("BookOrbit", "Reading and position sync") : modelData.readable ? qsTranslate("BookOrbit", "Reading without position sync") : qsTranslate("BookOrbit", "Download only")) + (modelData.downloadReason ? "\n" + modelData.downloadReason : "")
                Accessible.role: Accessible.RadioButton
                Accessible.name: text
                Accessible.checked: checked
                checked: appWindow.pendingFileId === modelData.id
                enabled: !client.busy
                onClicked: appWindow.pendingFileId = modelData.id
                contentItem: Text {
                    text: (parent.checked ? "●  " : "○  ") + parent.text + (modelData.downloaded ? qsTranslate("BookOrbit", "\nOn device") : "")
                    textFormat: Text.PlainText; font.pixelSize: 16 * appWindow.u; wrapMode: Text.Wrap; verticalAlignment: Text.AlignVCenter
                    color: parent.checked ? "white" : "black"
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            ReaderButton { unit: appWindow.u; objectName: "formatCancel"; text: qsTranslate("BookOrbit", "Cancel"); onClicked: formatDialog.close() }
            ReaderButton {
                unit: appWindow.u
                Layout.fillWidth: true; checked: true
                objectName: "formatConfirm"
                text: !appWindow.formatDownload ? qsTranslate("BookOrbit", "Choose") : appWindow.pendingFormat.downloaded ? qsTranslate("BookOrbit", "Open details") : qsTranslate("BookOrbit", "Download ") + (appWindow.pendingFormat.format || "")
                enabled: !client.busy && appWindow.pendingFileId > 0 && (!appWindow.formatDownload || appWindow.pendingFormat.downloaded || appWindow.pendingFormat.supported)
                onClicked: { client.selectFile(appWindow.pendingFileId); formatDialog.close(); if (appWindow.formatDownload && !appWindow.detailData.downloaded) client.downloadSelected() }
            }
        }
    }
}
