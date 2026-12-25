import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

GridView {
    required property var appWindow
    id: coverCatalog
    objectName: "coverCatalog"
    Layout.fillWidth: true; Layout.fillHeight: true
    clip: true
    model: appWindow.catalogBooks
    cellWidth: Math.floor(width / 3)
    cellHeight: Math.round(270 * appWindow.u)
    ScrollBar.vertical: ScrollBar { }
    delegate: ItemDelegate {
        id: coverTile
        required property var model
        readonly property var modelData: model
        objectName: "gridBook-" + modelData.bookId
        width: coverCatalog.cellWidth; height: coverCatalog.cellHeight
        padding: 8 * appWindow.u
        enabled: !client.busy
        onClicked: appWindow.showBook(modelData.bookId)
        Accessible.name: qsTranslate("BookOrbit", "About this book: ") + modelData.title + ", " + modelData.author + ", " + appWindow.readStatusLabel(modelData) + (modelData.downloaded ? qsTranslate("BookOrbit", ", downloaded") : "")
        background: Rectangle {
            color: coverTile.down ? "#dddddd" : "white"
            border.width: coverTile.visualFocus ? 2 : 0; border.color: "black"
        }
        contentItem: Column {
            spacing: 8 * appWindow.u
            Rectangle {
                anchors.horizontalCenter: parent.horizontalCenter
                width: Math.min(parent.width, 140 * appWindow.u); height: 210 * appWindow.u
                color: "#eeeeee"; border.color: "#aaaaaa"
                Text {
                    objectName: "gridPlaceholder-" + modelData.bookId
                    anchors.centerIn: parent; width: parent.width - 16 * appWindow.u
                    visible: gridCover.status !== Image.Ready
                    text: qsTranslate("BookOrbit", "No cover"); wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter
                    font.pixelSize: 15 * appWindow.u; color: "#444444"
                }
                BookCover {
                    id: gridCover
                    objectName: "gridCover-" + modelData.bookId
                    anchors.fill: parent; anchors.margins: 1
                    bookId: modelData.bookId
                    Accessible.ignored: true
                }
                Rectangle {
                    anchors.bottom: parent.bottom; width: parent.width; height: 24 * appWindow.u
                    visible: modelData.downloaded
                    color: "white"; border.color: "black"
                    Text { anchors.centerIn: parent; text: qsTranslate("BookOrbit", "Downloaded"); font.pixelSize: 12 * appWindow.u; font.bold: true }
                }
            }
            Text {
                width: parent.width; height: 36 * appWindow.u
                text: modelData.title; textFormat: Text.PlainText; font.pixelSize: 15 * appWindow.u
                horizontalAlignment: Text.AlignHCenter; wrapMode: Text.Wrap
                maximumLineCount: 2; elide: Text.ElideRight
            }
        }
    }
}
