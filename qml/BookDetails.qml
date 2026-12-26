import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ScrollView {
    required property var appWindow
    function editionText() {
        const d = appWindow.detailData, lines = []
        function field(name, value) { if (value) lines.push(name + ": " + value) }
        const score = d.ratingExact ?? d.rating
        if (typeof score === "number")
            field(qsTranslate("BookOrbit", "My rating"), score.toLocaleString(Qt.locale(), "f", score % 1 === 0 ? 0 : 1) + " / 5")
        field(qsTranslate("BookOrbit", "Publisher"), d.publisher)
        field(qsTranslate("BookOrbit", "Published"), d.publishedDate || d.publishedYear)
        field(qsTranslate("BookOrbit", "Language"), ({ru:qsTranslate("BookOrbit", "Russian"), en:qsTranslate("BookOrbit", "English"), de:qsTranslate("BookOrbit", "German"), fr:qsTranslate("BookOrbit", "French")})[d.language] || d.language)
        field(qsTranslate("BookOrbit", "Page count"), d.pageCount ? d.pageCount + qsTranslate("BookOrbit", " pages") : "")
        field("ISBN", d.isbn13 || d.isbn10)
        field(qsTranslate("BookOrbit", "Library"), d.libraryName)
        field(qsTranslate("BookOrbit", "Genres"), (d.genres || []).join(", "))
        field(qsTranslate("BookOrbit", "Tags"), (d.tags || []).join(", "))
        const series = d.seriesMemberships || []
        if (series.length > 0) field(qsTranslate("BookOrbit", "Series"), series.map(s => s.seriesName + (s.seriesIndex ? " · № " + s.seriesIndex : "")).join("; "))
        for (const rating of d.communityRatings || []) field(qsTranslate("BookOrbit", "Rating: ") + rating.provider, rating.rating)
        return lines.join("\n")
    }
    id: detailScroll
    objectName: "detailScroll"
    Layout.fillWidth: true; Layout.fillHeight: true
    clip: true; contentWidth: availableWidth
    ColumnLayout {
        width: detailScroll.availableWidth
        spacing: 14 * appWindow.u
        RowLayout {
            Layout.fillWidth: true; spacing: 16 * appWindow.u
            Rectangle {
                objectName: "detailCoverFrame"
                Layout.alignment: Qt.AlignTop
                Layout.preferredWidth: 180 * appWindow.u; Layout.preferredHeight: 280 * appWindow.u
                color: "white"; border.color: "#777777"
                Text { anchors.centerIn: parent; visible: detailCover.status !== Image.Ready; text: qsTranslate("BookOrbit", "No cover"); font.pixelSize: 15 * appWindow.u }
                BookCover { id: detailCover; anchors.fill: parent; anchors.margins: 1
                    bookId: appWindow.detailData.bookId || 0
                    Accessible.name: qsTranslate("BookOrbit", "Cover: ") + (appWindow.detailData.title || "")
                }
            }
            ColumnLayout {
                Layout.fillWidth: true; Layout.minimumWidth: 0
                Layout.minimumHeight: 280 * appWindow.u; Layout.alignment: Qt.AlignTop; spacing: 8 * appWindow.u
                Text { objectName: "detailTitle"; text: appWindow.detailData.title || ""; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.Wrap; font.bold: true; font.pixelSize: 23 * appWindow.u }
                Text { text: appWindow.detailData.subtitle || ""; textFormat: Text.PlainText; visible: text.length > 0; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 16 * appWindow.u }
                Text { text: appWindow.detailData.author || ""; visible: text.length > 0; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 17 * appWindow.u }
                Text { text: (appWindow.detailData.seriesName || "") + (appWindow.detailData.seriesIndex ? " · № " + appWindow.detailData.seriesIndex : ""); textFormat: Text.PlainText; visible: !!appWindow.detailData.seriesName; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u }
                Text { objectName: "detailEdition"; text: detailScroll.editionText(); textFormat: Text.PlainText; visible: text.length > 0; Layout.fillWidth: true; wrapMode: Text.Wrap; horizontalAlignment: Text.AlignLeft; font.pixelSize: 14 * appWindow.u }
                Item { Layout.fillHeight: true; Layout.minimumHeight: 8 * appWindow.u }
                Text { objectName: "detailReading"; text: appWindow.readStatusLabel(appWindow.detailData); visible: text.length > 0; Layout.fillWidth: true; horizontalAlignment: Text.AlignLeft; font.bold: true; font.pixelSize: 14 * appWindow.u; wrapMode: Text.Wrap }
                ProgressBar {
                    id: detailProgress
                    objectName: "detailProgress"
                    Layout.fillWidth: true; implicitHeight: 7 * appWindow.u
                    from: 0; to: 100
                    visible: typeof appWindow.detailData.readingProgress === "number" && isFinite(appWindow.detailData.readingProgress) && appWindow.detailData.readingProgress >= 0 && appWindow.detailData.readingProgress <= 100
                    value: visible ? appWindow.detailData.readingProgress : 0
                    Accessible.name: qsTranslate("BookOrbit", "Reading progress in BookOrbit")
                    background: Rectangle { color: "#cccccc"; radius: 3 * appWindow.u }
                    contentItem: Item {
                        Rectangle { width: parent.width * detailProgress.position; height: parent.height; color: "black"; radius: 3 * appWindow.u }
                    }
                }
                ReaderButton {
                    unit: appWindow.u
                    Layout.fillWidth: true
                    objectName: "formatButton"
                    font.pixelSize: 14 * appWindow.u
                    visible: (appWindow.detailData.files || []).length > 1
                    text: qsTranslate("BookOrbit", "Format: ") + (appWindow.detailFormat.format || qsTranslate("BookOrbit", "no files")) + (appWindow.detailFormat.sizeLabel ? " · " + appWindow.detailFormat.sizeLabel : "") + "  ▾"
                    enabled: !client.busy
                    onClicked: appWindow.chooseFormat(false)
                }
                Text { objectName: "detailDownloadState"; text: appWindow.detailData.downloaded ? qsTranslate("BookOrbit", "Downloaded to this device") : appWindow.detailData.needsRepair ? qsTranslate("BookOrbit", "Local file missing or damaged") : qsTranslate("BookOrbit", "File not downloaded yet"); Layout.fillWidth: true; horizontalAlignment: Text.AlignLeft; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u }
                Text { text: appWindow.detailData.remoteFileChanged ? qsTranslate("BookOrbit", "Server file differs") : appWindow.detailData.hasConflict ? qsTranslate("BookOrbit", "Positions differ") : appWindow.detailData.pendingProgress ? qsTranslate("BookOrbit", "Incoming position has not been applied yet") : ""; visible: text.length > 0; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u; font.bold: true }
                ReaderButton {
                    unit: appWindow.u
                    Layout.fillWidth: true
                    objectName: "downloadButton"
                    font.bold: true; font.pixelSize: 18 * appWindow.u
                    text: appWindow.primaryLabel(appWindow.detailData)
                    visible: appWindow.detailData.downloaded ? !!appWindow.detailData.readable : !appWindow.detailData.mergedEdition
                    enabled: !client.busy && (appWindow.detailData.downloaded || !!appWindow.detailData.supported)
                    onClicked: {
                        if (!appWindow.detailData.downloaded) { if (client.authenticated) client.downloadSelected(); else appWindow.editConnection() }
                        else if (appWindow.detailData.hasConflict && !appWindow.detailData.remoteFileChanged) client.inspectConflict(appWindow.detailData.fileId)
                        else client.openSelected(false)
                    }
                }
            }
        }
        Text { objectName: "editionAvailability"; text: appWindow.detailData.downloadReason ? appWindow.detailData.downloadReason : !appWindow.detailData.readable && appWindow.detailData.format ? qsTranslate("BookOrbit", "Available to download; opening this format from the app is not supported yet.") : appWindow.detailData.format && !appWindow.detailData.supportsPosition ? qsTranslate("BookOrbit", "Position sync is not supported for this format yet.") : appWindow.detailData.format === "FB2" ? qsTranslate("BookOrbit", "Experimental FB2 sync: prose books, including covers and long sections. Unsupported structures keep their progress unchanged.") : ""; visible: text.length > 0; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u }
        Repeater {
            model: appWindow.detailData.localEditions || []
            delegate: ReaderButton {
                required property var modelData
                unit: appWindow.u
                objectName: "readLocalEdition-" + modelData.fileId
                text: qsTranslate("BookOrbit", "Read locally") + " · " + modelData.format + " #" + modelData.fileId +
                    (modelData.filename ? " · " + modelData.filename : "")
                Layout.fillWidth: true
                enabled: !client.busy
                onClicked: client.openFile(modelData.fileId, false)
            }
        }
        Text { objectName: "fileCheckResult"; text: appWindow.detailData.syncResult || ""; visible: text.length > 0 && !appWindow.showingMergeNotice; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 16 * appWindow.u }
        Text { text: qsTranslate("BookOrbit", "The reader and BookOrbit have different positions. Choose which position to use."); visible: !appWindow.detailData.remoteFileChanged && !!appWindow.detailData.hasConflict; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 16 * appWindow.u }
        ReaderButton {
            unit: appWindow.u
            objectName: "openPdfBackup"
            text: qsTranslate("BookOrbit", "Open PDF backup")
            visible: !!appWindow.detailData.hasPdfBackup
            Layout.fillWidth: true
            enabled: !client.busy
            onClicked: client.openPdfBackup()
        }
        CheckBox {
            id: replacePdfBackup
            objectName: "replacePdfBackup"
            text: qsTranslate("BookOrbit", "Replace backup with current PDF")
            visible: !!appWindow.detailData.hasPdfBackup && !!appWindow.detailData.downloaded && !!appWindow.detailData.remoteFileChanged && !appWindow.detailData.mergedEdition
            enabled: !client.busy && client.authenticated && !!appWindow.detailData.supported
            font.pixelSize: 16 * appWindow.u
            implicitHeight: 44 * appWindow.u
            onVisibleChanged: if (!visible) checked = false
            onEnabledChanged: if (!enabled) checked = false
            property int fileId: appWindow.detailData.fileId || 0
            onFileIdChanged: checked = false
        }
        Text {
            visible: replacePdfBackup.visible
            text: replacePdfBackup.checked
                ? qsTranslate("BookOrbit", "Only proceed if the current PDF opens correctly. A successful download will overwrite your backup.")
                : qsTranslate("BookOrbit", "A new download will replace the current PDF and keep your backup.")
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            font.pixelSize: 14 * appWindow.u
        }
        ReaderButton { unit: appWindow.u; objectName: "redownloadButton"; text: qsTranslate("BookOrbit", "Download again"); visible: !!appWindow.detailData.remoteFileChanged && !appWindow.detailData.mergedEdition; Layout.fillWidth: true; enabled: !client.busy && client.authenticated && !!appWindow.detailData.supported; onClicked: client.downloadSelected(replacePdfBackup.visible && replacePdfBackup.checked) }
        ReaderButton {
            unit: appWindow.u
            objectName: "downloadMergedEdition"
            text: qsTranslate("BookOrbit", "Download as a separate edition")
            visible: !!appWindow.detailData.mergedEdition
            Layout.fillWidth: true
            enabled: !client.busy && client.authenticated
            onClicked: client.downloadMergedEdition()
        }
        Text {
            visible: !!appWindow.detailData.mergedEdition
            text: qsTranslate("BookOrbit", "The previous reading position and any existing local file will be kept separately.")
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            font.pixelSize: 14 * appWindow.u
        }
        Repeater {
            model: appWindow.detailData.archivedEditions || []
            delegate: ReaderButton {
                required property var modelData
                unit: appWindow.u
                objectName: "readArchivedEdition-" + modelData.bookId
                text: qsTranslate("BookOrbit", "Open previous edition") + " · " + modelData.format + " #" + modelData.bookId
                Layout.fillWidth: true
                enabled: !client.busy
                onClicked: client.openArchivedEdition(modelData.index)
            }
        }
        ReaderButton { unit: appWindow.u; objectName: "readReaderPosition"; text: qsTranslate("BookOrbit", "Read from reader position"); visible: !appWindow.detailData.remoteFileChanged && !!appWindow.detailData.hasConflict && !!appWindow.detailData.readable && !!appWindow.detailData.downloaded; Layout.fillWidth: true; enabled: !client.busy; onClicked: client.openSelected(false) }
        ReaderButton { unit: appWindow.u; objectName: "reconcilePositions"; text: qsTranslate("BookOrbit", "Sync reading position"); visible: !!appWindow.detailData.canSync; Layout.fillWidth: true; enabled: !client.busy && client.authenticated; onClicked: client.syncSelected() }
        Text { text: appWindow.detailData.notice || ""; visible: text.length > 0 && !appWindow.showingMergeNotice; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u; color: "#444444" }
        Text {
            id: description
            objectName: "detailDescription"
            text: appWindow.detailData.description || (appWindow.detailData.detailed ? qsTranslate("BookOrbit", "No description in BookOrbit") : qsTranslate("BookOrbit", "Details not loaded yet"))
            textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 18 * appWindow.u
            maximumLineCount: appWindow.fullDescription ? undefined : 6; elide: Text.ElideRight
        }
        ReaderButton { unit: appWindow.u; objectName: "descriptionToggle"; text: appWindow.fullDescription ? qsTranslate("BookOrbit", "Collapse description") : qsTranslate("BookOrbit", "Read more"); visible: appWindow.fullDescription || description.truncated; onClicked: appWindow.fullDescription = !appWindow.fullDescription }
        ReaderButton { unit: appWindow.u; text: appWindow.detailData.detailed ? qsTranslate("BookOrbit", "Refresh details") : qsTranslate("BookOrbit", "Load details"); visible: client.offlineOnly || !!appWindow.detailData.notice; enabled: !client.busy && client.authenticated; onClicked: client.refreshDetail() }
        Text { text: qsTranslate("BookOrbit", "Personal note"); visible: !!appWindow.detailData.personalNote; font.bold: true; font.pixelSize: 20 * appWindow.u }
        Text { text: appWindow.detailData.personalNote || ""; textFormat: Text.PlainText; visible: text.length > 0; Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 17 * appWindow.u }
        Text { text: qsTranslate("BookOrbit", "In my collections"); visible: (appWindow.detailData.collections || []).length > 0; font.bold: true; font.pixelSize: 20 * appWindow.u }
        Repeater {
            model: appWindow.detailData.collections || []
            ReaderButton {
                unit: appWindow.u
                required property var modelData
                text: modelData.name + "  ›"; Layout.fillWidth: true; enabled: !client.busy
                onClicked: { appWindow.section = "browse"; client.openCollection(modelData.id, modelData.name, appWindow.savedCatalogY, detailScroll.contentItem.contentY, appWindow.rememberBrowseView()) }
            }
        }
    }
}
