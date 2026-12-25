import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ListView {
    required property var appWindow
    id: collectionList
    objectName: "collectionList"
    Layout.fillWidth: true; Layout.fillHeight: true
    clip: true
    model: client.collections
    ScrollBar.vertical: ScrollBar { }
    delegate: ItemDelegate {
        required property var modelData
        objectName: "collection-" + modelData.id
        width: collectionList.width
        height: (modelData.isOwner ? 66 : 84) * appWindow.u
        onClicked: client.openCollection(modelData.id, modelData.name)
        enabled: !client.busy
        background: Rectangle { color: parent.down ? "#dddddd" : "white"; Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: "#aaaaaa" } }
        contentItem: RowLayout {
            ColumnLayout {
                Layout.fillWidth: true
                Text { text: modelData.name; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.Wrap; maximumLineCount: 2; elide: Text.ElideRight; font.pixelSize: 21 * appWindow.u }
                Text { text: qsTranslate("BookOrbit", "Shared collection"); visible: !modelData.isOwner; font.pixelSize: 14 * appWindow.u; color: "#444444" }
            }
            Text { text: modelData.bookCount + "  ›"; font.pixelSize: 18 * appWindow.u }
        }
        Accessible.name: modelData.name + qsTranslate("BookOrbit", ", books: ") + modelData.bookCount
    }
    Text { anchors.centerIn: parent; width: parent.width; visible: collectionList.count === 0 && !client.busy; text: client.authenticated ? (client.canRetry ? qsTranslate("BookOrbit", "Could not load collections.\nTap Retry.") : qsTranslate("BookOrbit", "No collections available yet")) : qsTranslate("BookOrbit", "Sign in to view collections"); wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter; font.pixelSize: 19 * appWindow.u }
}
