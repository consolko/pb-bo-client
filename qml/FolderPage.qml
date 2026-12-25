import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: folderPage
    required property real unit
    required property string path
    signal pathRequested(string next)
    signal finished()
    Layout.fillWidth: true
    Layout.fillHeight: true
    spacing: 12 * folderPage.unit
    Text { text: qsTranslate("BookOrbit", "Internal storage"); font.pixelSize: 18 * folderPage.unit; font.bold: true }
    Text { objectName: "folderPathLabel"; text: folderPage.path; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WrapAnywhere; font.pixelSize: 15 * folderPage.unit; Accessible.name: qsTranslate("BookOrbit", "Current folder: ") + text }
    ReaderButton {
        unit: folderPage.unit
        objectName: "parentFolder"
        text: qsTranslate("BookOrbit", "↑ Parent folder"); Layout.fillWidth: true
        enabled: folderPage.path !== client.storageRoot
        onClicked: folderPage.pathRequested(folderPage.path.slice(0, folderPage.path.lastIndexOf("/")))
    }
    ListView {
        id: folders
        objectName: "folderList"
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true
        spacing: 8 * folderPage.unit
        model: client.directories(folderPage.path)
        ScrollBar.vertical: ScrollBar { }
        delegate: ReaderButton {
            unit: folderPage.unit
            required property var modelData
            objectName: "folder-" + modelData.name
            width: folders.width
            text: modelData.name + "  ›"
            Accessible.name: qsTranslate("BookOrbit", "Open folder ") + modelData.name
            onClicked: folderPage.pathRequested(modelData.path)
            contentItem: Text {
                text: parent.text; textFormat: Text.PlainText; font: parent.font; color: parent.down ? "white" : "black"
                elide: Text.ElideMiddle; verticalAlignment: Text.AlignVCenter
            }
        }
        Text { anchors.centerIn: parent; width: parent.width; visible: folders.count === 0; text: qsTranslate("BookOrbit", "No accessible subfolders"); wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter; font.pixelSize: 17 * folderPage.unit }
    }
    ReaderButton {
        unit: folderPage.unit
        objectName: "confirmFolder"
        text: qsTranslate("BookOrbit", "Download to this folder"); Layout.fillWidth: true
        onClicked: { if (client.setDownloadDirectory(folderPage.path)) folderPage.finished() }
    }
    ReaderButton { unit: folderPage.unit; objectName: "cancelFolder"; text: qsTranslate("BookOrbit", "Cancel"); Layout.fillWidth: true; onClicked: folderPage.finished() }
}
