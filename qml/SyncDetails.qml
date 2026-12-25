import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ScrollView {
    required property var appWindow
    property alias filePopup: syncFileSelector.popup
    readonly property var syncFormatCounts: {
        const counts = {}
        for (const file of appWindow.syncFiles) counts[file.format] = (counts[file.format] || 0) + 1
        return counts
    }
    function syncFileLabel(file, includeStatus) {
        const parts = [file.format]
        if (includeStatus) parts.push(file.label)
        if (syncFormatCounts[file.format] > 1) {
            if (file.filename) parts.push(file.filename)
            if (file.sizeLabel) parts.push(file.sizeLabel)
        }
        return parts.join(" · ")
    }
    id: syncDetails
    objectName: "syncDetails"
    Layout.fillWidth: true; Layout.fillHeight: true
    clip: true; contentWidth: availableWidth
    ColumnLayout {
        width: syncDetails.availableWidth; spacing: 16 * appWindow.u
        Text { text: appWindow.selectedSyncBook.title || qsTranslate("BookOrbit", "Book unavailable"); textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 24 * appWindow.u; font.bold: true }
        ReaderChoice {
            unit: appWindow.u
            id: syncFileSelector
            objectName: "syncFileSelector"
            visible: appWindow.syncFiles.length > 1
            Layout.fillWidth: true; Layout.minimumWidth: 0
            enabled: !client.busy
            function bindSelection() { currentIndex = Qt.binding(function() { return appWindow.selectedSyncFileIndex }) }
            onModelChanged: Qt.callLater(bindSelection)
            model: appWindow.syncFiles.map(file => syncDetails.syncFileLabel(file, true))
            currentIndex: appWindow.selectedSyncFileIndex
            displayText: qsTranslate("BookOrbit", "Format: ") + syncDetails.syncFileLabel(appWindow.selectedSyncFile, false)
            Accessible.name: displayText
            contentItem: Text {
                text: syncFileSelector.displayText
                textFormat: Text.PlainText
                font: syncFileSelector.font
                color: syncFileSelector.enabled ? "black" : "#777777"
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideMiddle
            }
            onActivated: index => {
                appWindow.selectedSyncFileId = appWindow.syncFiles[index].fileId
                bindSelection()
            }
            delegate: ItemDelegate {
                id: syncFileOption
                required property string modelData
                required property int index
                objectName: "syncFileOption-" + index
                width: syncFileSelector.width
                implicitHeight: Math.max(48 * appWindow.u, contentItem.implicitHeight + topPadding + bottomPadding)
                text: modelData
                font.pixelSize: 16 * appWindow.u
                highlighted: syncFileSelector.highlightedIndex === index
                Accessible.name: text
                background: Rectangle { color: syncFileOption.highlighted || syncFileOption.down ? "black" : "white" }
                contentItem: Text {
                    text: syncFileOption.text
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    verticalAlignment: Text.AlignVCenter
                    font: syncFileOption.font
                    color: syncFileOption.highlighted || syncFileOption.down ? "white" : "black"
                }
            }
        }
        ColumnLayout {
            id: syncFileDetails
            readonly property var file: appWindow.selectedSyncFile
            visible: !!syncFileDetails.file.fileId
            Layout.fillWidth: true; spacing: 12 * appWindow.u
            Text {
                visible: appWindow.syncFiles.length === 1
                text: qsTranslate("BookOrbit", "Format: ") + (syncFileDetails.file.format || "")
                textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.Wrap
                font.pixelSize: 15 * appWindow.u; color: "#444444"
            }
            Text { objectName: "syncState-" + syncFileDetails.file.fileId; text: syncFileDetails.file.label || ""; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 21 * appWindow.u; font.bold: true }
            Text { text: syncFileDetails.file.reason || ""; textFormat: Text.PlainText; visible: text.length > 0; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 18 * appWindow.u }
            Text { text: syncFileDetails.file.checkedAt ? qsTranslate("BookOrbit", "Last attempt: ") + syncFileDetails.file.checkedAt : ""; visible: text.length > 0; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u; color: "#444444" }
            ReaderButton { unit: appWindow.u; objectName: "choosePosition-" + syncFileDetails.file.fileId; visible: syncFileDetails.file.state === "conflict"; text: qsTranslate("BookOrbit", "Choose position"); Layout.fillWidth: true; checked: true; enabled: !client.busy; onClicked: client.inspectConflict(syncFileDetails.file.fileId) }
            ReaderButton { unit: appWindow.u; objectName: "syncConnectNetwork-" + syncFileDetails.file.fileId; visible: syncFileDetails.file.state === "network"; text: qsTranslate("BookOrbit", "Connect to network"); Layout.fillWidth: true; enabled: !client.busy; onClicked: client.connectForSync() }
            ReaderButton { unit: appWindow.u; objectName: "retrySync-" + syncFileDetails.file.fileId; text: qsTranslate("BookOrbit", "Sync reading position"); visible: syncFileDetails.file.state !== "file" && syncFileDetails.file.state !== "conflict"; Layout.fillWidth: true; enabled: !client.busy && client.authenticated; onClicked: client.syncFile(syncFileDetails.file.fileId) }
            ReaderButton {
                unit: appWindow.u
                objectName: "syncAbout-" + syncFileDetails.file.fileId
                text: syncFileDetails.file.state === "file" ? qsTranslate("BookOrbit", "Open file details") : qsTranslate("BookOrbit", "About this book")
                Layout.fillWidth: true; enabled: !client.busy
                onClicked: appWindow.showFile(syncFileDetails.file.fileId)
            }
            ReaderButton { unit: appWindow.u; objectName: "syncReadLocal-" + syncFileDetails.file.fileId; text: qsTranslate("BookOrbit", "Read locally"); visible: !!syncFileDetails.file.available; Layout.fillWidth: true; enabled: !client.busy; onClicked: client.openFile(syncFileDetails.file.fileId, false) }
        }
    }
}
