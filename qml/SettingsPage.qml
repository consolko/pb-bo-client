import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ScrollView {
    required property var appWindow
    property alias updateAction: checkUpdateAction
    readonly property var openPopup: languageSelector.popup.visible ? languageSelector.popup : accountSelector.popup.visible ? accountSelector.popup : null
    id: settingsScroll
    objectName: "settingsScroll"
    Layout.fillWidth: true
    Layout.fillHeight: true
    clip: true
    contentWidth: availableWidth
    ColumnLayout {
        width: parent.width
        spacing: 8 * appWindow.u
        Text { text: qsTranslate("BookOrbit", "Interface language"); font.pixelSize: 18 * appWindow.u; font.bold: true }
        ReaderChoice {
            id: languageSelector
            unit: appWindow.u
            objectName: "languageSelector"
            Layout.fillWidth: true
            model: [qsTranslate("BookOrbit", "Follow system")].concat(client.languageNames)
            currentIndex: appWindow.languageCodes.indexOf(client.language)
            Accessible.name: qsTranslate("BookOrbit", "Interface language")
            enabled: !client.busy
            onActivated: index => { client.setLanguage(appWindow.languageCodes[index]); currentIndex = Qt.binding(function() { return appWindow.languageCodes.indexOf(client.language) }) }
        }
        Item { Layout.preferredHeight: 10 * appWindow.u }
        Text { text: qsTranslate("BookOrbit", "Saved connections"); font.pixelSize: 18 * appWindow.u; font.bold: true }
        RowLayout {
            Layout.fillWidth: true
            ComboBox {
                id: accountSelector
                Layout.fillWidth: true
                implicitHeight: 48 * appWindow.u
                font.pixelSize: 15 * appWindow.u
                objectName: "accountSelector"
                model: client.accounts
                currentIndex: confirmedIndex
                readonly property int confirmedIndex: client.accounts.indexOf(client.username + " · " + client.server)
                enabled: !client.busy && count > 0
                Accessible.name: qsTranslate("BookOrbit", "Saved connections")
                displayText: count > 0 ? currentText : qsTranslate("BookOrbit", "No connections yet")
                delegate: ItemDelegate {
                    id: accountOption
                    required property int index
                    required property string modelData
                    width: ListView.view.width
                    text: modelData
                    font.weight: accountSelector.currentIndex === index ? Font.DemiBold : Font.Normal
                    highlighted: accountSelector.highlightedIndex === index
                    hoverEnabled: accountSelector.hoverEnabled
                    contentItem: Text {
                        text: accountOption.text
                        textFormat: Text.PlainText
                        font: accountOption.font
                        color: accountOption.highlighted ? accountSelector.palette.highlightedText : accountSelector.palette.text
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                    }
                }
                onActivated: function(index) {
                    client.selectAccount(index)
                    currentIndex = Qt.binding(function() { return confirmedIndex })
                }
            }
            ReaderButton { unit: appWindow.u; objectName: "addConnection"; text: qsTranslate("BookOrbit", "Add"); enabled: !client.busy; onClicked: appWindow.connectionForm(true) }
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 8 * appWindow.u
            ReaderButton {
                unit: appWindow.u
                objectName: "connectButton"
                text: qsTranslate("BookOrbit", "Connect"); Layout.fillWidth: true; Layout.preferredWidth: 1
                enabled: !client.busy && client.accounts.length > 0 && !client.authenticated
                onClicked: client.hasSavedSession ? client.restoreSession() : appWindow.connectionForm(false)
            }
            ReaderButton {
                unit: appWindow.u
                objectName: "logoutButton"
                text: qsTranslate("BookOrbit", "Sign out"); Layout.fillWidth: true; Layout.preferredWidth: 1
                enabled: !client.busy && (client.authenticated || client.hasSavedSession)
                onClicked: client.logout()
            }
        }
        Item { Layout.preferredHeight: 10 * appWindow.u }
        Text { text: qsTranslate("BookOrbit", "Book download folder"); font.pixelSize: 18 * appWindow.u; font.bold: true }
        Text { text: client.downloadDirectory; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WrapAnywhere; font.pixelSize: 14 * appWindow.u }
        ReaderButton { unit: appWindow.u; objectName: "chooseFolder"; text: qsTranslate("BookOrbit", "Choose folder…"); Layout.fillWidth: true; enabled: !client.busy; onClicked: { Qt.inputMethod.hide(); appWindow.openFolders() } }
        Text { text: qsTranslate("BookOrbit", "For new downloads. Books already downloaded will stay where they are."); Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u; color: "#444444" }
        ReaderButton {
            unit: appWindow.u
            objectName: "verifyLibraryButton"
            text: qsTranslate("BookOrbit", "Verify library files")
            Layout.fillWidth: true
            enabled: !client.busy && client.authenticated
            onClicked: client.verifyLibrary()
        }
        Text {
            text: qsTranslate("BookOrbit", "Compares downloaded files with BookOrbit by downloading their contents. Books and reading positions are kept unchanged")
            Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u; color: "#444444"
        }
        CheckBox {
            objectName: "diagnosticLogging"
            text: qsTranslate("BookOrbit", "Write diagnostic log")
            checked: client.diagnosticLogging
            enabled: !client.busy
            onClicked: client.setDiagnosticLogging(checked)
        }
        Text { objectName: "diagnosticPath"; text: client.diagnosticLogPath; Layout.fillWidth: true; wrapMode: Text.WrapAnywhere; font.pixelSize: 14 * appWindow.u; color: "#444444" }
        Text {
            text: client.diagnosticError
            visible: text.length > 0; textFormat: Text.PlainText
            Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u
        }
        ColumnLayout {
            visible: appWindow.updater !== null
            Layout.fillWidth: true
            spacing: 8 * appWindow.u
            Item { Layout.preferredHeight: 12 * appWindow.u }
            Text { text: qsTranslate("BookOrbit", "Application updates"); font.pixelSize: 18 * appWindow.u; font.bold: true }
            Text {
                text: qsTranslate("BookOrbit", "Installed version: %1").arg(appWindow.updater ? appWindow.updater.version : "")
                Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 16 * appWindow.u
            }
            Text {
                visible: !!appWindow.updater && appWindow.updater.lastChecked.length > 0
                text: qsTranslate("BookOrbit", "Last checked: %1").arg(appWindow.updater ? appWindow.updater.lastChecked : "")
                Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u
            }
            CheckBox {
                text: qsTranslate("BookOrbit", "Check at startup when connected")
                checked: !!appWindow.updater && appWindow.updater.automatic
                enabled: !client.busy
                font.pixelSize: 16 * appWindow.u; implicitHeight: 48 * appWindow.u
                onClicked: appWindow.updater.automatic = checked
            }
            Text {
                objectName: "updateMessage"
                text: appWindow.updater ? appWindow.updater.message : ""
                visible: text.length > 0; textFormat: Text.PlainText
                Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 16 * appWindow.u
                Accessible.role: Accessible.StaticText; Accessible.name: text
            }
            ReaderButton {
                unit: appWindow.u
                id: checkUpdateAction
                objectName: "checkUpdateButton"
                text: appWindow.updater && appWindow.updater.state === "checking" ? qsTranslate("BookOrbit", "Checking updates…") : qsTranslate("BookOrbit", "Check for updates")
                Layout.fillWidth: true
                enabled: !client.busy && !!appWindow.updater && ["idle", "error", "available"].indexOf(appWindow.updater.state) >= 0
                onClicked: appWindow.updater.check()
            }
            ReaderButton {
                unit: appWindow.u
                objectName: "downloadUpdateButton"
                text: qsTranslate("BookOrbit", "Download update"); Layout.fillWidth: true
                visible: !!appWindow.updater && appWindow.updater.state === "available"
                enabled: !client.busy
                onClicked: appWindow.updater.download()
            }
            ReaderButton {
                unit: appWindow.u
                text: qsTranslate("BookOrbit", "Cancel update download"); Layout.fillWidth: true
                visible: !!appWindow.updater && ["checking", "downloading", "verifying"].indexOf(appWindow.updater.state) >= 0
                onClicked: appWindow.updater.cancel()
            }
            ReaderButton {
                unit: appWindow.u
                objectName: "installUpdateButton"
                text: appWindow.updater && ["unconfirmed", "cleanup_pending"].indexOf(appWindow.updater.state) >= 0 ? qsTranslate("BookOrbit", "Finish update") : qsTranslate("BookOrbit", "Install and close"); Layout.fillWidth: true
                visible: !!appWindow.updater && appWindow.updater.canInstall
                enabled: !client.busy
                onClicked: appWindow.updater.install()
            }
            Text {
                text: qsTranslate("BookOrbit", "Available version: %1").arg(appWindow.updater ? appWindow.updater.availableVersion : "")
                visible: !!appWindow.updater && appWindow.updater.availableVersion.length > 0
                Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 16 * appWindow.u; font.bold: true
            }
            ProgressBar {
                Layout.fillWidth: true
                visible: !!appWindow.updater && appWindow.updater.state === "downloading"
                value: appWindow.updater ? appWindow.updater.progress : 0
                Accessible.name: qsTranslate("BookOrbit", "Update download progress")
            }
            Text {
                visible: !!appWindow.updater && appWindow.updater.availableVersion.length > 0
                text: appWindow.updater && appWindow.updater.state === "downloading"
                    ? qsTranslate("BookOrbit", "%1% · %2 / %3 KB").arg(Math.round(appWindow.updater.progress * 100)).arg(Math.round(appWindow.updater.progress * appWindow.updater.archiveBytes / 1024)).arg(Math.ceil(appWindow.updater.archiveBytes / 1024))
                    : qsTranslate("BookOrbit", "Download size: %1 KB").arg(appWindow.updater ? Math.ceil(appWindow.updater.archiveBytes / 1024) : 0)
                Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * appWindow.u
            }
            Text {
                objectName: "updateNotes"
                text: appWindow.updater ? appWindow.updater.notes : ""
                visible: text.length > 0; textFormat: Text.PlainText
                Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 15 * appWindow.u
            }
        }
    }
}
