import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: window
    visible: true
    width: screenWidth
    height: screenHeight
    title: "BookOrbit"
    color: "white"
    property real u: width / 600
    property bool startupLoading: true
    Component.onCompleted: startupLoading = client.libraryLoading
    Connections {
        target: client
        function onLibraryLoadingChanged() {
            if (!client.libraryLoading) window.startupLoading = false
        }
    }
    Rectangle {
        objectName: "startupScreen"
        parent: Overlay.overlay
        anchors.fill: parent
        z: 1000
        visible: window.startupLoading
        color: "white"
        Column {
            anchors.centerIn: parent
            spacing: 12 * window.u
            Image {
                objectName: "startupIcon"
                anchors.horizontalCenter: parent.horizontalCenter
                width: 240 * window.u
                height: width
                source: "qrc:/icons/bookorbit.png"
                sourceSize: Qt.size(width, height)
                fillMode: Image.PreserveAspectFit
            }
            Text {
                objectName: "startupTitle"
                width: 400 * window.u
                height: 40 * window.u
                text: "BookOrbit client"
                color: "black"
                font.pixelSize: 26 * window.u
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
        }
        MouseArea { anchors.fill: parent }
    }
    property var browseViews: ({})
    property var libraryAnchors: null
    property var resultAnchors: null
    property int browseRestoreRevision: 0
    property bool browseRestorePending: false
    function browseKey() {
        if (client.offlineOnly) return "downloads"
        if (client.collectionsView) return "collections"
        return client.collectionId > 0 ? "collection" : "catalog"
    }
    function savedBrowseView() {
        const saved = browseViews[browseKey()]
        return saved && saved.collection === client.collectionId ? saved : null
    }
    function scrollView() {
        return route === "collections" ? collectionList : activeCatalog
    }
    function viewMode(view) { return view && view.objectName === "coverCatalog" ? "grid" : "list" }
    function viewIds(view) {
        if (view && view.objectName === "collectionList") return client.collections.map(item => item.id)
        const ids = []
        for (let i = 0; i < view.count; ++i) ids.push(catalogBooks.idAt(i))
        return ids
    }
    function captureAnchor(view, ids) {
        if (view.width <= 0 || view.height <= 0 || ids.length === 0) return null
        const grid = view && view.objectName === "coverCatalog"
        const columns = grid ? Math.max(1, Math.floor(view.width / view.cellWidth)) : 1
        let row = view.indexAt(1, view.contentY + 1)
        if (row < 0) row = view.indexAt(1, view.contentY + (grid ? view.cellHeight / 2 : 20 * u))
        if (grid && row < 0) row = Math.min(ids.length - 1, Math.max(0, Math.floor((view.contentY - view.originY) / view.cellHeight) * columns))
        if (row < 0) return null
        const item = view.itemAtIndex(row)
        const y = grid ? view.originY + Math.floor(row / columns) * view.cellHeight : item ? item.y : view.contentY
        return {ids: ids, row: row, offset: view.contentY - y}
    }
    function restoreAnchor(view, anchor, direction) {
        view.forceLayout()
        if (!anchor) {
            if (direction < 0) view.positionViewAtEnd()
            else view.positionViewAtBeginning()
            return
        }
        const collectionIds = view && view.objectName === "collectionList" ? viewIds(view) : null
        const rowFor = id => collectionIds ? collectionIds.indexOf(id) : catalogBooks.rowFor(id)
        let row = rowFor(anchor.ids[anchor.row])
        // Prefer the closest surviving item in the previous order.
        for (let distance = 1; row < 0 && distance < anchor.ids.length; ++distance) {
            if (anchor.row + distance < anchor.ids.length) row = rowFor(anchor.ids[anchor.row + distance])
            if (row < 0 && anchor.row >= distance) row = rowFor(anchor.ids[anchor.row - distance])
        }
        if (row < 0) { view.positionViewAtBeginning(); return }
        view.positionViewAtIndex(row, ListView.Beginning)
        view.forceLayout()
        const item = view.itemAtIndex(row)
        const top = view.originY
        let y
        if (view && view.objectName === "coverCatalog") {
            const columns = Math.max(1, Math.floor(view.width / view.cellWidth))
            y = top + Math.floor(row / columns) * view.cellHeight
        } else if (item) y = item.y
        else return
        const bottom = top + Math.max(0, view.contentHeight - view.height)
        view.contentY = Math.max(top, Math.min(y + anchor.offset, bottom))
    }
    function rememberBrowseView() {
        const view = scrollView(), previous = savedBrowseView()
        const anchors = previous ? Object.assign({}, previous.anchors) : {}
        if (view && view.visible && !browseRestorePending) anchors[viewMode(view)] = captureAnchor(view, viewIds(view))
        const saved = {collection: client.collectionId, draft: searchBar.query, grid: coverGrid, anchors: anchors}
        browseViews[browseKey()] = saved
        return saved
    }
    function scheduleBrowseRestore(anchors, direction) {
        const revision = ++browseRestoreRevision
        browseRestorePending = true
        Qt.callLater(function() {
            if (revision !== browseRestoreRevision) return
            browseRestorePending = false
            if (client.detailVisible || settings || syncView) return
            const view = scrollView()
            if (view) restoreAnchor(view, anchors && anchors[viewMode(view)], direction)
        })
    }
    function restoreBrowseView(saved) {
        browseViews[browseKey()] = saved
        searchBar.query = saved ? saved.draft : client.offlineOnly ? client.localQuery : client.catalogQuery
        if (!client.offlineOnly && !client.collectionsView) coverGrid = saved ? saved.grid : false
        scheduleBrowseRestore(saved ? saved.anchors : null, 0)
    }
    function selectTab(tab) {
        Qt.inputMethod.hide()
        client.selectTab(tab)
    }
    function selectCoverMode(grid) {
        Qt.inputMethod.hide()
        if (coverGrid === grid) return
        const saved = rememberBrowseView()
        const anchor = saved.anchors[grid ? "list" : "grid"]
        const mode = grid ? "grid" : "list"
        if (!saved.anchors[mode] && anchor) saved.anchors[mode] = {ids: anchor.ids, row: anchor.row, offset: 0}
        coverGrid = grid
        scheduleBrowseRestore(saved.anchors, 0)
    }
    function captureLibraryAnchor() {
        const view = scrollView()
        if (!client.offlineOnly || !view || browseRestorePending) return
        if (libraryAnchors && libraryAnchors.view === view && libraryAnchors.revision === browseRestoreRevision) return
        libraryAnchors = {anchor: captureAnchor(view, viewIds(view)), view: view, revision: browseRestoreRevision}
    }
    function restoreLibraryAnchor() {
        // Several resets can finish before ListView has laid out the new rows.
        // Keep the first visible book until the whole group of resets has settled.
        Qt.callLater(applyLibraryAnchor)
    }
    function applyLibraryAnchor() {
        const saved = libraryAnchors
        libraryAnchors = null
        if (saved && saved.anchor && saved.revision === browseRestoreRevision && saved.view && saved.view === scrollView())
            restoreAnchor(saved.view, saved.anchor, 0)
    }
    readonly property var updater: typeof updateManager === "undefined" ? null : updateManager
    Connections {
        target: window.updater
        function onChanged() {
            if (window.settings && window.updater.state === "ready")
                window.showUpdates()
        }
    }
    property bool fullDescription: false
    property bool coverGrid: false
    readonly property var activeCatalog: pageLoader.item && ["catalog", "coverCatalog"].includes(pageLoader.item.objectName) ? pageLoader.item : null
    readonly property var collectionList: pageItem("collectionList")
    readonly property var detailScroll: pageItem("detailScroll")
    readonly property var syncList: pageItem("syncList")
    readonly property var syncDetails: pageItem("syncDetails")
    readonly property var connectionPage: pageItem("connectionScroll")
    readonly property var settingsScroll: pageItem("settingsScroll")
    function pageItem(name) { return pageLoader.item && pageLoader.item.objectName === name ? pageLoader.item : null }
    property real savedCatalogY: 0
    property int pendingFileId: 0
    property bool formatDownload: false
    readonly property var languageCodes: ["system"].concat(client.languageCodes)
    property string section: "browse"
    property string settingsOrigin: "browse"
    readonly property bool settings: ["settings", "connection", "folders"].includes(section)
    readonly property bool syncView: section === "sync" || (settings && settingsOrigin === "sync")
    readonly property string route: settings ? section : client.detailVisible ? "book" : syncView ?
        (syncBookKey ? "syncDetail" : "syncList") : client.collectionsView ? "collections" :
        (coverGrid && !client.offlineOnly && catalogCount > 0 ? "grid" : "list")
    property real settingsY: 0
    property real syncListY: 0
    property real syncDetailY: 0
    property real detailY: 0
    readonly property string syncFilter: client.syncFilter
    property string syncBookKey: ""
    readonly property var catalogBooks: client.books
    property int catalogCount: catalogBooks.rowCount ? catalogBooks.rowCount() : catalogBooks.length
    Connections {
        target: window.catalogBooks.rowCount ? window.catalogBooks : null
        function onModelReset() { window.catalogCount = window.catalogBooks.rowCount() }
        function onRowsInserted() { window.catalogCount = window.catalogBooks.rowCount() }
        function onRowsRemoved() { window.catalogCount = window.catalogBooks.rowCount() }
    }
    readonly property var detailData: client.detail
    readonly property var syncData: route === "syncList" ? client.syncSummary : ({})
    readonly property var detailFormat: (detailData.files || []).find(file => file.id === detailData.fileId) || ({})
    readonly property var pendingFormat: (detailData.files || []).find(file => file.id === pendingFileId) || ({})
    property var selectedSyncBook: ({})
    readonly property var syncFiles: selectedSyncBook.files || []
    property int selectedSyncFileId: 0
    readonly property int selectedSyncFileIndex: syncFiles.findIndex(file => file.fileId === selectedSyncFileId)
    readonly property var selectedSyncFile: syncFiles[selectedSyncFileIndex] || ({})
    onSyncBookKeyChanged: {
        selectedSyncFileId = 0
        if (syncBookKey && route === "syncDetail") refreshSyncBook()
        if (!syncBookKey) selectedSyncBook = ({})
    }
    function refreshSyncBook() {
        const book = syncBookKey ? client.syncBookDetails(syncBookKey) : ({})
        const files = book.files || []
        const selected = files.find(file => file.fileId === selectedSyncFileId)
            || files.find(file => file.state === book.state) || files[0]
        selectedSyncFileId = selected ? selected.fileId : 0
        selectedSyncBook = book
        if (syncBookKey && !book.key) syncBookKey = ""
    }
    readonly property bool loginRequired: !client.authenticated && !client.hasSavedSession
    readonly property bool addingConnection: section === "connection"
    property bool connectionFromSettings: false
    readonly property bool browsingFolders: section === "folders"
    property string folderPath: client.storageRoot
    property real keyboardSpace: Qt.inputMethod.visible ? Math.max(Qt.inputMethod.keyboardRectangle.height, height * 0.4) : 0
    font.pixelSize: 18 * u

    readonly property string uiContext: settings ? (addingConnection ? "connection" : "settings") : client.detailVisible ? "book" : syncView ? "sync" : "catalog"
    readonly property var uiMessage: client.feedback
    readonly property bool showingMergeNotice: client.detailVisible && !!detailData.mergedEdition
        && !!detailData.notice && uiMessage.text === detailData.notice && messageVisible
    readonly property bool messageVisible: (uiMessage.context === uiContext || (settings && !addingConnection && uiMessage.context === "connection"))
        && (!uiMessage.bookId || !client.detailVisible || uiMessage.bookId === detailData.bookId)
        && (!uiMessage.fileId || (client.detailVisible ? uiMessage.fileId === detailData.fileId
            : uiContext !== "sync" || !syncBookKey || uiMessage.fileId === selectedSyncFileId))
    onUiContextChanged: Qt.callLater(function() { client.setUiContext(window.uiContext) })

    Connections { target: Qt.application; function onStateChanged() { if (Qt.application.state === Qt.ApplicationActive) client.refreshRecents() } }
    function showFile(fileId) {
        rememberBrowseView()
        if (activeCatalog) savedCatalogY = activeCatalog.contentY
        if (syncDetails) syncDetailY = syncDetails.contentItem.contentY
        fullDescription = false
        client.showSyncFile(fileId)
        detailY = 0
    }
    function primaryLabel(book) {
        if (!book.downloaded) return book.needsRepair ? qsTranslate("BookOrbit", "Download again") : qsTranslate("BookOrbit", "Download ") + (book.format || "")
        if (!book.readable) return qsTranslate("BookOrbit", "Downloaded")
        if (book.remoteFileChanged) return qsTranslate("BookOrbit", "Read locally")
        if (book.hasConflict) return qsTranslate("BookOrbit", "Choose position")
        if (book.pendingProgress) return qsTranslate("BookOrbit", "Read from reader position")
        return qsTranslate("BookOrbit", "Read ") + book.format
    }
    function quickAction(book, index) {
        if (book.downloaded && book.readable && (book.remoteFileChanged || (!book.pendingProgress && !book.hasConflict))) client.openFile(book.fileId, false)
        else if (book.downloaded || book.needsRepair) showFile(book.fileId)
        else if (!client.authenticated) editConnection()
        else if (book.fileCount > 1) { showBook(book.bookId); chooseFormat(true) }
        else client.download(index)
    }
    function submitSearch() {
        Qt.inputMethod.hide()
        if (client.offlineOnly) {
            client.searchDownloaded(searchBar.query)
            if (client.localQuery === searchBar.query) scheduleBrowseRestore(null, 0)
        } else client.refresh(0, searchBar.query)
    }
    function clearSearch() { searchBar.query = ""; submitSearch() }
    function showBook(id) {
        rememberBrowseView()
        if (activeCatalog) savedCatalogY = activeCatalog.contentY
        fullDescription = false
        client.showDetail(id)
        detailY = 0
    }
    function chooseFormat(download) {
        pendingFileId = window.detailData.fileId || 0
        formatDownload = download
        formatDialog.open()
    }
    function readStatusLabel(book) {
        const status = book.readStatus ? book.readStatus.status : "unread"
        const labels = { unread: qsTranslate("BookOrbit", "Unread"), want_to_read: qsTranslate("BookOrbit", "Want to read"), reading: qsTranslate("BookOrbit", "Reading"), on_hold: qsTranslate("BookOrbit", "On hold"), rereading: qsTranslate("BookOrbit", "Rereading"), read: qsTranslate("BookOrbit", "Read"), skimmed: qsTranslate("BookOrbit", "Skimmed"), abandoned: qsTranslate("BookOrbit", "Abandoned") }
        let label = labels[status] || ""
        if (label) label = qsTranslate("BookOrbit", "In BookOrbit: ") + label.charAt(0).toLowerCase() + label.slice(1)
        const progress = book.readingProgress
        if ((status === "reading" || status === "rereading") && typeof progress === "number" && isFinite(progress) && progress >= 0 && progress <= 100)
            label += " · " + progress.toLocaleString(Qt.locale(), "f", progress % 1 === 0 ? 0 : 1) + " %"
        return label
    }
    function showUpdates() {
        if (!updater) return
        if (!settings) editConnection()
        const target = settingsScroll
        Qt.callLater(function() {
            if (!target || target !== settingsScroll || section !== "settings") return
            settingsScroll.contentItem.contentY = Math.max(0, Math.min(settingsScroll.contentHeight - settingsScroll.height,
                settingsScroll.contentItem.contentY + settingsScroll.updateAction.mapToItem(settingsScroll.contentItem, 0, 0).y))
        })
    }
    function openPopup() {
        if (settingsScroll) return settingsScroll.openPopup
        if (syncDetails && syncDetails.filePopup.visible) return syncDetails.filePopup
        if (filterLoader.item && filterLoader.item.filterPopup.visible) return filterLoader.item.filterPopup
        return null
    }
    function pageContent(direction) {
        if (formatDialog.visible || openPopup() || progressDialog.visible || Qt.inputMethod.visible || settings || client.busy) return
        const target = client.detailVisible ? (detailScroll && detailScroll.contentItem) : syncView ? (syncBookKey ? (syncDetails && syncDetails.contentItem) : syncList) : client.collectionsView ? collectionList : activeCatalog
        if (!target) return
        const top = target.originY === undefined ? 0 : target.originY
        const bottom = top + Math.max(0, target.contentHeight-target.height)
        const edge = direction > 0 ? target.contentY >= bottom-1 : target.contentY <= top+1
        if (edge && !client.detailVisible && !syncView && !client.collectionsView && !client.offlineOnly &&
                (direction > 0 ? (client.page+1)*client.pageSize < client.total : client.page > 0)) {
            client.refresh(client.page + direction, client.catalogQuery)
        } else target.contentY = Math.max(top, Math.min(bottom, target.contentY + direction*target.height*0.85))
    }
    function backCollection() {
        const saved = client.backFromCollection()
        if (saved.query !== undefined) {
            restoreBrowseView(saved.navigation && saved.navigation.draft !== undefined ? saved.navigation : savedBrowseView())
            savedCatalogY = saved.catalogY
            detailY = saved.detailY
            restorePageOffset()
        } else client.showCollectionList()
    }
    function rememberPage() {
        if (activeCatalog || collectionList) rememberBrowseView()
        if (detailScroll) detailY = detailScroll.contentItem.contentY
        if (syncList) syncListY = syncList.contentY
        if (syncDetails) syncDetailY = syncDetails.contentItem.contentY
        if (section === "settings" && settingsScroll) settingsY = settingsScroll.contentItem.contentY
    }
    function restorePageOffset() {
        const page = pageLoader.item
        const pageRoute = route
        Qt.callLater(function() {
            if (!page || page !== pageLoader.item || pageRoute !== route) return
            switch (pageRoute) {
            case "book": page.contentItem.contentY = detailY; break
            case "settings": page.contentItem.contentY = settingsY; break
            case "syncList": page.contentY = syncListY; break
            case "syncDetail": page.contentItem.contentY = syncDetailY; break
            }
        })
    }
    function openSync() {
        if (section !== "sync") {
            rememberPage()
            client.syncFilter = "all"
            syncListY = 0
        }
        syncBookKey = ""
        section = "sync"
    }
    function openSyncBook(key) {
        rememberPage()
        syncDetailY = 0
        syncBookKey = key
    }
    function editConnection() {
        rememberPage()
        if (!settings) { settingsOrigin = section; settingsY = 0 }
        section = "settings"
    }
    function openFolders() { rememberPage(); section = "folders" }
    function closeFolders() { section = "settings" }
    function connectionForm(fresh) {
        rememberPage()
        connectionFromSettings = settings
        if (!settings) settingsOrigin = section
        section = "connection"
        connectionPage.initialize(fresh)
    }
    function back() {
        if (formatDialog.visible) { formatDialog.close(); return }
        const popup = openPopup()
        if (popup) { popup.close(); return }
        if (Qt.inputMethod.visible) { Qt.inputMethod.hide(); return }
        if (addingConnection) {
            section = connectionFromSettings ? "settings" : settingsOrigin
            restorePageOffset()
            return
        }
        if (client.progressConflict) { if (!client.busy) client.dismissConflict(); return }
        if (browsingFolders) { closeFolders(); return }
        if (settings) { section = settingsOrigin; return }
        if (client.detailVisible) {
            client.closeDetail()
        } else if (syncView) {
            if (syncBookKey) {
                // Both pages share the sync context. A late reply still belongs to the closed card.
                if (client.busy) client.dismissConflict()
                syncBookKey = ""
            } else section = "browse"
        }
        else if (client.collectionId > 0 && !client.busy) window.backCollection()
        else if (!client.busy) Qt.quit()
    }

    ColumnLayout {
        id: mainLayout
        anchors.fill: parent
        anchors.margins: Math.round(20 * window.u)
        spacing: 12 * window.u
        enabled: !window.startupLoading
        focus: !window.startupLoading
        Keys.onEscapePressed: window.back()
        Keys.onBackPressed: window.back()
        Keys.onPressed: event => {
            if (!window.settings && (event.key === Qt.Key_PageDown || event.key === Qt.Key_Right)) {
                window.pageContent(1)
                event.accepted = true
            } else if (!window.settings && (event.key === Qt.Key_PageUp || event.key === Qt.Key_Left)) {
                window.pageContent(-1)
                event.accepted = true
            }
        }
        RowLayout {
            objectName: "header"
            Layout.fillWidth: true
            Text { text: window.browsingFolders ? qsTranslate("BookOrbit", "Book folder") : (window.addingConnection ? qsTranslate("BookOrbit", "Connection") : (window.settings ? qsTranslate("BookOrbit", "Settings") : client.detailVisible ? qsTranslate("BookOrbit", "About this book") : window.syncView ? (window.syncBookKey ? qsTranslate("BookOrbit", "Reading position") : qsTranslate("BookOrbit", "Sync")) : "BookOrbit")); font.pixelSize: 29 * window.u; font.bold: true; Layout.fillWidth: true }
            ReaderButton {
                unit: window.u
                objectName: "syncButton"
                visible: !window.settings && !window.syncView && !client.detailVisible
                text: qsTranslate("BookOrbit", "Sync")
                icon.source: "qrc:/icons/sync.svg"
                Accessible.name: qsTranslate("BookOrbit", "Open sync for downloaded books")
                enabled: !client.busy && client.authenticated
                onClicked: window.openSync()
            }
            ReaderButton {
                unit: window.u
                objectName: "loginButton"
                text: qsTranslate("BookOrbit", "Sign in")
                visible: !window.browsingFolders && (window.loginRequired || !!window.connectionPage && window.connectionPage.accountChanged)
                enabled: !client.busy && (!window.addingConnection || !!window.connectionPage && window.connectionPage.canSubmit)
                onClicked: {
                    if (window.connectionPage) window.connectionPage.submit()
                    else window.connectionForm(false)
                }
            }
            ReaderButton {
                unit: window.u
                objectName: "navigationButton"
                text: window.settings || client.detailVisible || window.syncView ? qsTranslate("BookOrbit", "Back") : qsTranslate("BookOrbit", "Settings")
                icon.source: window.settings || client.detailVisible || window.syncView ? "" : "qrc:/icons/settings.svg"
                enabled: !client.busy
                onClicked: window.settings || client.detailVisible || window.syncView ? window.back() : window.editConnection()
            }
            ReaderButton { unit: window.u; objectName: "exitButton"; visible: !window.settings && !window.syncView && !client.detailVisible; text: qsTranslate("BookOrbit", "Close application"); icon.source: "qrc:/icons/exit.svg"; enabled: !client.busy; onClicked: Qt.quit() }
        }
        ReaderButton {
            unit: window.u
            objectName: "updateNotification"
            visible: !window.settings && !!window.updater && window.updater.state === "available"
            text: qsTranslate("BookOrbit", "Available version: %1").arg(window.updater ? window.updater.availableVersion : "")
            Layout.fillWidth: true; enabled: !client.busy
            onClicked: window.showUpdates()
        }
        Text {
            Layout.fillWidth: true
            visible: window.settings
            objectName: "settingsAccountLabel"
            textFormat: Text.PlainText
            text: client.username + " · " + client.server
            font.pixelSize: 14 * window.u
            color: "#444444"
            maximumLineCount: 2
            elide: Text.ElideRight
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            maximumLineCount: client.busy ? 2 : 3
            elide: Text.ElideRight
            objectName: "operationMessage"
            readonly property bool shownInSyncDetails: window.uiContext === "sync" && !!window.syncBookKey
                && window.uiMessage.fileId === window.selectedSyncFileId
                && window.uiMessage.text === window.selectedSyncFile.reason
            text: client.libraryLoading ? qsTranslate("BookOrbit", "Loading downloaded books…")
                : window.messageVisible && !shownInSyncDetails && !window.uiMessage.queryTooLong ? (window.uiMessage.text || "") : ""
            visible: text.length > 0
            font.pixelSize: 15 * window.u
            font.bold: client.busy
            wrapMode: Text.Wrap
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }
        Text {
            Layout.fillWidth: true
            visible: client.sessionWarning.length > 0
            text: client.sessionWarning
            wrapMode: Text.Wrap
            font.pixelSize: 14 * window.u
            Accessible.name: text
        }
        RowLayout {
            visible: !window.settings && !window.syncView && !client.detailVisible
            Layout.fillWidth: true
            spacing: 8 * window.u
            ReaderButton { unit: window.u; objectName: "downloadsTab"; text: qsTranslate("BookOrbit", "Downloads"); checked: client.offlineOnly; Layout.fillWidth: true; enabled: !client.busy; onClicked: window.selectTab(0) }
            ReaderButton { unit: window.u; objectName: "catalogTab"; text: qsTranslate("BookOrbit", "Catalog"); checked: !client.offlineOnly && !client.collectionsView && client.collectionId === 0; Layout.fillWidth: true; enabled: !client.busy; onClicked: window.selectTab(1) }
            ReaderButton { unit: window.u; objectName: "collectionsTab"; text: qsTranslate("BookOrbit", "Collections"); checked: client.collectionsView || client.collectionId > 0; Layout.fillWidth: true; enabled: !client.busy; onClicked: window.selectTab(2) }
        }
        RowLayout {
            visible: !window.settings && !window.syncView && !client.detailVisible && client.collectionId > 0
            Layout.fillWidth: true
            ReaderButton { unit: window.u; text: qsTranslate("BookOrbit", "‹ Back"); enabled: !client.busy; onClicked: window.backCollection() }
            Text { text: client.collectionName; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.Wrap; maximumLineCount: 2; elide: Text.ElideRight; font.bold: true; font.pixelSize: 20 * window.u }
        }
        CatalogSearch {
            id: searchBar
            appWindow: window
        }
        // A hard TextField maximumLength would silently truncate pasted text.
        // Apply the same UTF-16 limit as the client while retaining the whole draft.
        Text {
            objectName: "searchLimitNotice"
            readonly property string applied: client.offlineOnly ? client.localQuery : client.catalogQuery
            visible: searchBar.visible && searchBar.query.length > client.searchLimit
            text: qsTranslate("BookOrbit", "Enter up to %1 characters.").arg(client.searchLimit) + " "
                + (applied.length ? qsTranslate("BookOrbit", "Results still match “%1”.").arg(applied)
                                  : qsTranslate("BookOrbit", "No search filter is applied."))
            textFormat: Text.PlainText
            Layout.fillWidth: true
            font.pixelSize: 15 * window.u
            maximumLineCount: 2
            elide: Text.ElideRight
            wrapMode: Text.Wrap
            Accessible.name: text
        }
        Text {
            objectName: "localCount"
            visible: client.offlineOnly && !window.settings && !window.syncView && !client.detailVisible && client.localQuery.length > 0
            text: qsTranslate("BookOrbit", "Found: %1").arg(activeCatalog ? activeCatalog.count : 0)
            font.pixelSize: 14 * window.u
        }
        Loader {
            id: filterLoader
            active: window.route === "syncList"
            visible: active
            Layout.fillWidth: true
            sourceComponent: SyncFilters {
                appWindow: window
                onFilterSelected: if (window.syncList) window.syncList.contentY = 0
            }
        }
        Loader {
            id: pageLoader
            objectName: "pageLoader"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.bottomMargin: window.settings && !window.browsingFolders ? window.keyboardSpace : 0
            sourceComponent: {
                switch (window.route) {
                case "settings": return settingsPage
                case "connection": return loginPage
                case "folders": return folderPage
                case "book": return bookPage
                case "syncList": return syncListPage
                case "syncDetail": return syncDetailPage
                case "collections": return collectionsPage
                case "grid": return gridPage
                default: return listPage
                }
            }
            onLoaded: {
                if (["collections", "list", "grid"].includes(window.route)) {
                    const saved = window.savedBrowseView()
                    window.scheduleBrowseRestore(saved ? saved.anchors : null, 0)
                } else {
                    if (window.route === "syncDetail") window.refreshSyncBook()
                    window.restorePageOffset()
                }
                mainLayout.forceActiveFocus()
            }
            Component { id: settingsPage; SettingsPage { appWindow: window } }
            Component { id: loginPage; ConnectionForm { unit: window.u } }
            Component {
                id: folderPage
                FolderPage {
                    unit: window.u
                    path: window.folderPath
                    onPathRequested: next => window.folderPath = next
                    onFinished: window.closeFolders()
                }
            }
            Component { id: bookPage; BookDetails { appWindow: window } }
            Component { id: syncListPage; SyncList { appWindow: window } }
            Component { id: syncDetailPage; SyncDetails { appWindow: window } }
            Component { id: collectionsPage; CollectionList { appWindow: window } }
            Component { id: listPage; CatalogList { appWindow: window; searchText: searchBar.query } }
            Component { id: gridPage; CatalogGrid { appWindow: window } }
        }
        Text { visible: window.syncView && !window.settings && !client.detailVisible && !window.syncBookKey && window.syncData.unsupported > 0; text: qsTranslate("BookOrbit", "Other books without position sync support: %1").arg(window.syncData.unsupported || 0); Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * window.u }
        ReaderButton { unit: window.u; objectName: "syncAllStatusButton"; visible: window.syncView && !window.settings && !client.detailVisible && !window.syncBookKey; text: client.busy ? qsTranslate("BookOrbit", "Syncing books…") : qsTranslate("BookOrbit", "Sync all books"); Layout.fillWidth: true; checked: true; enabled: !client.busy && client.authenticated && window.syncData.total > 0; onClicked: client.syncAll() }
        Text { objectName: "batchProgress"; visible: client.syncBatch.running; text: qsTranslate("BookOrbit", "Files completed: %1 of %2").arg(client.syncBatch.completed).arg(client.syncBatch.total); Layout.fillWidth: true; font.pixelSize: 16 * window.u }
        ReaderButton {
            unit: window.u
            objectName: "stopSync"; visible: client.syncBatch.running; Layout.fillWidth: true
            text: client.syncBatch.stopRequested ? qsTranslate("BookOrbit", "Stopping after the current file…") : qsTranslate("BookOrbit", "Stop after current file")
            enabled: !client.syncBatch.stopRequested; onClicked: client.stopSyncAfterCurrent()
        }
        RowLayout {
            visible: !window.settings && !window.syncView && !client.offlineOnly && !client.collectionsView && !client.detailVisible
            Layout.fillWidth: true
            ReaderButton { unit: window.u; objectName: "previousPage"; text: "‹"; Layout.preferredWidth: 100 * window.u; Accessible.name: qsTranslate("BookOrbit", "Previous page"); enabled: !client.busy && client.authenticated && (client.page > 0 || !!activeCatalog && activeCatalog.contentY > 1); onClicked: window.pageContent(-1) }
            Text {
                objectName: "catalogRange"
                readonly property int firstBook: client.page * client.pageSize + 1
                readonly property int lastBook: Math.min((client.page + 1) * client.pageSize, client.total)
                text: client.total === 0 ? qsTranslate("BookOrbit", "Books: 0")
                    : client.catalogQuery ? qsTranslate("BookOrbit", "Found: %1 · showing %2–%3").arg(client.total).arg(firstBook).arg(lastBook)
                    : qsTranslate("BookOrbit", "Books %1–%2 of %3").arg(firstBook).arg(lastBook).arg(client.total)
                Layout.fillWidth: true; horizontalAlignment: Text.AlignHCenter; font.pixelSize: 14 * window.u
            }
            ReaderButton { unit: window.u; objectName: "nextPage"; text: "›"; Layout.preferredWidth: 100 * window.u; Accessible.name: qsTranslate("BookOrbit", "Next page"); enabled: !client.busy && client.authenticated && ((client.page+1)*client.pageSize < client.total || !!activeCatalog && activeCatalog.contentY < Math.max(0, activeCatalog.contentHeight-activeCatalog.height)-1); onClicked: window.pageContent(1) }
        }
        ReaderButton { unit: window.u; visible: client.downloading; text: qsTranslate("BookOrbit", "Cancel download"); enabled: client.downloadCancellable; Layout.fillWidth: true; onClicked: client.cancelDownload() }
        ReaderButton { unit: window.u; objectName: "cancelVerificationButton"; visible: client.verifyingLibrary; text: qsTranslate("BookOrbit", "Cancel verification"); Layout.fillWidth: true; onClicked: client.cancelLibraryVerification() }
        ReaderButton { unit: window.u; objectName: "retryOperation"; visible: client.canRetry && window.messageVisible && !window.showingMergeNotice; text: qsTranslate("BookOrbit", "Retry"); Layout.fillWidth: true; onClicked: client.retry() }
    }
    FormatDialog {
        id: formatDialog
        appWindow: window
    }
    PositionDialog {
        id: progressDialog
        appWindow: window
    }
    Connections {
        target: client
        function onLibraryAboutToReset() { window.captureLibraryAnchor() }
        function onLibraryReset() { window.restoreLibraryAnchor() }
        function onBrowseViewAboutToChange() { window.rememberBrowseView() }
        function onBrowseViewChanged(restore) { window.restoreBrowseView(restore ? window.savedBrowseView() : null) }
        function onBrowseResultsAboutToChange(keepAnchor, direction) {
            const saved = window.rememberBrowseView()
            if (!keepAnchor) saved.anchors = {}
            window.resultAnchors = {anchors: saved.anchors, direction: direction}
        }
        function onBrowseResultsChanged() {
            const pending = window.resultAnchors
            window.resultAnchors = null
            if (pending) window.scheduleBrowseRestore(pending.anchors, pending.direction)
        }
        function onBrowseSessionReset() {
            window.browseViews = ({})
            window.libraryAnchors = null
            window.resultAnchors = null
            window.savedCatalogY = 0
            window.coverGrid = false
            window.restoreBrowseView(null)
        }
        function onSyncSummaryChanged() {
            if (window.route === "syncDetail") window.refreshSyncBook()
        }
        function onSyncBatchChanged() {
            if (client.syncBatch.running && !window.settings && !client.detailVisible && !window.syncView) window.openSync()
        }
        function onCompleted(operation, success) {
            if (operation === "sync" && !window.settings && client.syncSummary.total > 0) {
                window.openSync()
            }
            if (success && operation === "catalog" && client.authenticated && window.addingConnection) {
                window.section = "browse"
                window.syncBookKey = ""
                searchBar.query = client.catalogQuery
            }
        }
    }
}
