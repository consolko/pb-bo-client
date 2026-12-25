import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    required property var appWindow
    property alias filterPopup: filterBox.popup
    signal filterSelected()
    readonly property var filters: [
        {code: "all", label: qsTranslate("BookOrbit", "All (%1)").arg(appWindow.syncData.total)},
        {code: "waiting", label: qsTranslate("BookOrbit", "Waiting (%1)").arg(appWindow.syncData.waiting)},
        {code: "attention", label: qsTranslate("BookOrbit", "Needs attention (%1)").arg(appWindow.syncData.attention)},
        {code: "synced", label: qsTranslate("BookOrbit", "Synced (%1)").arg(appWindow.syncData.synced)}
    ]
    Layout.fillWidth: true
    spacing: 10 * appWindow.u
    Text { text: client.username + " · " + client.server; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WrapAnywhere; font.pixelSize: 14 * appWindow.u }
    Text { objectName: "syncSummaryText"; text: qsTranslate("BookOrbit", "Synced: %1 of %2").arg(appWindow.syncData.synced).arg(appWindow.syncData.total); Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 22 * appWindow.u; font.bold: true }
    Text { text: qsTranslate("BookOrbit", "Downloaded book positions · last sync results"); Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u; color: "#444444" }
    Text { text: qsTranslate("BookOrbit", "Waiting: %1 · needs attention: %2").arg(appWindow.syncData.waiting).arg(appWindow.syncData.attention); Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 15 * appWindow.u }
    RowLayout {
        Layout.fillWidth: true
        Text { text: qsTranslate("BookOrbit", "Show:"); font.pixelSize: 16 * appWindow.u }
        ReaderChoice {
            id: filterBox
            unit: appWindow.u
            objectName: "syncFilter"; Layout.fillWidth: true
            function bindSelection() { currentIndex = Qt.binding(function() { return filters.findIndex(filter => filter.code === client.syncFilter) }) }
            onModelChanged: Qt.callLater(bindSelection)
            model: filters.map(filter => filter.label)
            currentIndex: filters.findIndex(filter => filter.code === appWindow.syncFilter)
            Accessible.name: qsTranslate("BookOrbit", "Filter sync status")
            onActivated: index => { client.syncFilter = filters[index].code; bindSelection(); filterSelected() }
        }
    }
}
