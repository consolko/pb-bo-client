import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ListView {
    required property var appWindow
    id: syncList
    objectName: "syncList"
    Layout.fillWidth: true; Layout.fillHeight: true
    clip: true
    model: client.syncModel
    ScrollBar.vertical: ScrollBar { }
    delegate: ItemDelegate {
        required property var modelData
        objectName: "syncBook-" + modelData.key
        width: syncList.width; height: syncRow.implicitHeight + 28 * appWindow.u
        enabled: !client.busy
        onClicked: appWindow.openSyncBook(modelData.key)
        Accessible.name: modelData.title + ", " + modelData.label
        background: Rectangle { color: parent.down ? "#dddddd" : "white"; Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: "#aaaaaa" } }
        contentItem: RowLayout {
            id: syncRow
            spacing: 14 * appWindow.u
            Text { text: modelData.state === "synced" ? "✓" : modelData.state === "conflict" ? "?" : "!"; font.pixelSize: 24 * appWindow.u; Layout.preferredWidth: 25 * appWindow.u; Accessible.ignored: true }
            ColumnLayout {
                Layout.fillWidth: true; spacing: 4 * appWindow.u
                Text { text: modelData.title; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.Wrap; maximumLineCount: 2; elide: Text.ElideRight; font.pixelSize: 21 * appWindow.u; font.bold: true }
                Text { text: modelData.author; textFormat: Text.PlainText; visible: text.length > 0; Layout.fillWidth: true; wrapMode: Text.Wrap; maximumLineCount: 1; elide: Text.ElideRight; font.pixelSize: 14 * appWindow.u; color: "#444444" }
                Text { text: modelData.label + " · " + (modelData.files.length > 1 ? qsTranslate("BookOrbit", "Files: ") + modelData.files.length : modelData.files[0].format); Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 16 * appWindow.u }
            }
            Text { text: "›"; font.pixelSize: 22 * appWindow.u; Accessible.ignored: true }
        }
    }
    Text {
        anchors.centerIn: parent; width: parent.width
        visible: syncList.count === 0
        text: appWindow.syncData.total === 0 ? qsTranslate("BookOrbit", "Nothing to sync yet.\nDownload an EPUB or FB2 from the catalog.") : qsTranslate("BookOrbit", "No more books in this group.")
        wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter; font.pixelSize: 19 * appWindow.u
    }
}
