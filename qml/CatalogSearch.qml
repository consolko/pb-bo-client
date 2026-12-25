import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

RowLayout {
    required property var appWindow
    property alias query: search.text
    visible: !appWindow.settings && !appWindow.syncView && !client.collectionsView && !client.detailVisible
    Layout.fillWidth: true
    ReaderField { unit: appWindow.u; enabled: !client.busy; id: search; objectName: "searchField"; placeholderText: qsTranslate("BookOrbit", "Title, author or series"); onAccepted: appWindow.submitSearch() }
    ReaderButton { unit: appWindow.u; objectName: "searchButton"; text: qsTranslate("BookOrbit", "Search"); enabled: !client.busy && (client.offlineOnly || client.authenticated); onClicked: appWindow.submitSearch() }
    ReaderButton { unit: appWindow.u; objectName: "clearSearch"; text: qsTranslate("BookOrbit", "Clear"); visible: search.text.length > 0; enabled: !client.busy; onClicked: appWindow.clearSearch() }
    RowLayout {
        visible: !client.offlineOnly
        spacing: 0
        ReaderButton {
            unit: appWindow.u
            objectName: "listViewButton"
            text: qsTranslate("BookOrbit", "List"); icon.source: "qrc:/icons/list.svg"
            checkable: true; autoExclusive: true; checked: !appWindow.coverGrid
            Accessible.role: Accessible.RadioButton
            Accessible.checked: checked
            enabled: !client.busy
            onClicked: appWindow.selectCoverMode(false)
        }
        ReaderButton {
            unit: appWindow.u
            objectName: "coverViewButton"
            text: qsTranslate("BookOrbit", "Covers"); icon.source: "qrc:/icons/grid.svg"
            checkable: true; autoExclusive: true; checked: appWindow.coverGrid
            Accessible.role: Accessible.RadioButton
            Accessible.checked: checked
            enabled: !client.busy
            onClicked: appWindow.selectCoverMode(true)
        }
    }
}
