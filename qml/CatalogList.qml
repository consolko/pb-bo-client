import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ListView {
    required property var appWindow
    required property string searchText
    id: catalog
    objectName: "catalog"
    Layout.fillWidth: true; Layout.fillHeight: true
    clip: true
    model: appWindow.catalogBooks
    spacing: Math.round(6 * appWindow.u)
    ScrollBar.vertical: ScrollBar { }
    delegate: ItemDelegate {
        id: bookRow
        required property var model
        readonly property var modelData: model
        required property int index
        objectName: "book-" + modelData.bookId
        width: catalog.width
        // Fractional row edges leave hairlines in the firmware's software renderer.
        height: Math.ceil(Math.max(130 * appWindow.u, implicitContentHeight + topPadding + bottomPadding))
        padding: 0; topPadding: Math.round(8 * appWindow.u); bottomPadding: Math.round(10 * appWindow.u)
        enabled: !client.busy
        onClicked: appWindow.showBook(modelData.bookId)
        Accessible.name: qsTranslate("BookOrbit", "About this book: ") + modelData.title + ", " + appWindow.readStatusLabel(modelData)
        background: Rectangle {
            color: bookRow.down ? "#dddddd" : "white"
            Rectangle { anchors.fill: parent; visible: bookRow.visualFocus; color: "transparent"; border.color: "black"; border.width: 2 }
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: "#aaaaaa" }
        }
        contentItem: RowLayout {
            spacing: 14 * appWindow.u
            Rectangle {
                objectName: "cover-" + modelData.bookId
                Layout.alignment: Qt.AlignTop
                Layout.preferredWidth: 70 * appWindow.u; Layout.preferredHeight: 105 * appWindow.u
                color: "#eeeeee"
                Text { anchors.centerIn: parent; visible: cover.status !== Image.Ready; text: qsTranslate("BookOrbit", "Book"); font.pixelSize: 13 * appWindow.u; color: "#555555" }
                BookCover { id: cover; anchors.fill: parent; bookId: modelData.bookId
                    verticalAlignment: Image.AlignTop }
            }
            ColumnLayout {
                Layout.fillWidth: true; Layout.minimumHeight: 105 * appWindow.u; Layout.alignment: Qt.AlignTop; spacing: 4 * appWindow.u
                Text { objectName: "title-" + modelData.bookId; text: modelData.title; Layout.fillWidth: true; textFormat: Text.PlainText; font.pixelSize: 21 * appWindow.u; font.bold: true; maximumLineCount: 2; wrapMode: Text.Wrap; elide: Text.ElideRight }
                Text { objectName: "author-" + modelData.bookId; text: modelData.author; visible: text.trim().length > 0; textFormat: Text.PlainText; Layout.fillWidth: true; font.pixelSize: 15 * appWindow.u; elide: Text.ElideRight }
                Text { objectName: "reading-" + modelData.bookId; text: appWindow.readStatusLabel(modelData); visible: text.length > 0; Layout.fillWidth: true; font.pixelSize: 14 * appWindow.u; elide: Text.ElideRight }
                Text { text: qsTranslate("BookOrbit", "Details saved on this device"); visible: client.offlineOnly; Layout.fillWidth: true; font.pixelSize: 12 * appWindow.u; wrapMode: Text.Wrap }
                Item { Layout.fillHeight: true }
                Text {
                    text: modelData.hasConflict ? qsTranslate("BookOrbit", "Choose a position") : modelData.pendingProgress ? qsTranslate("BookOrbit", "Position waiting to be applied") : modelData.localFormats ? modelData.localFormats + qsTranslate("BookOrbit", " · on device") : modelData.formats || qsTranslate("BookOrbit", "No book files")
                    Layout.fillWidth: true; wrapMode: Text.Wrap; maximumLineCount: 2; elide: Text.ElideRight; font.pixelSize: 13 * appWindow.u
                }
            }
            Item {
                Layout.alignment: Qt.AlignTop
                Layout.preferredWidth: bookAction.implicitWidth
                Layout.preferredHeight: 105 * appWindow.u
                ReaderButton {
                    unit: appWindow.u
                    id: bookAction
                    anchors.bottom: parent.bottom
                    objectName: "bookAction-" + modelData.bookId
                    text: !modelData.downloaded ? (modelData.needsRepair ? qsTranslate("BookOrbit", "Retry") : qsTranslate("BookOrbit", "Download")) : !modelData.readable ? qsTranslate("BookOrbit", "About this book") : modelData.remoteFileChanged ? qsTranslate("BookOrbit", "Local") : modelData.hasConflict ? qsTranslate("BookOrbit", "Choose") : modelData.pendingProgress ? qsTranslate("BookOrbit", "Check") : qsTranslate("BookOrbit", "Read", "Open a book")
                    icon.source: modelData.downloaded ? "" : "qrc:/icons/download.svg"
                    Accessible.name: (modelData.downloaded ? text : modelData.needsRepair ? qsTranslate("BookOrbit", "Download again") : qsTranslate("BookOrbit", "Download")) + ": " + modelData.title
                    enabled: !client.busy && (modelData.downloaded || modelData.supported && client.authenticated)
                    onClicked: appWindow.quickAction(modelData, index)
                }
            }
        }
    }
    Column {
        anchors.centerIn: parent; width: parent.width - 20 * appWindow.u; spacing: 14 * appWindow.u
        visible: catalog.count === 0 && !client.busy
        Text {
            width: parent.width
            text: client.offlineOnly ? (client.localQuery.length ? qsTranslate("BookOrbit", "No results for your search.") : qsTranslate("BookOrbit", "No downloaded books yet.\nChoose a book from the catalog.")) : !client.authenticated ? qsTranslate("BookOrbit", "Sign in to download books.") : client.canRetry ? qsTranslate("BookOrbit", "Could not load books.\nTap Retry.") : client.catalogQuery.length ? qsTranslate("BookOrbit", "No results for your search.") : client.collectionId > 0 ? qsTranslate("BookOrbit", "No books available in this collection yet.") : qsTranslate("BookOrbit", "No books available in the catalog yet.")
            wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter; font.pixelSize: 19 * appWindow.u; color: "#444444"
        }
        ReaderButton { unit: appWindow.u; visible: searchText.length > 0; anchors.horizontalCenter: parent.horizontalCenter; text: qsTranslate("BookOrbit", "Clear search"); enabled: !client.busy; onClicked: appWindow.clearSearch() }
    }
}
