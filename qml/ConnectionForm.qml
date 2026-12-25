import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ScrollView {
    id: form
    objectName: "connectionScroll"
    required property real unit
    readonly property bool accountChanged: server.text.trim().replace(/\/+$/, "") !== client.server || username.text.trim() !== client.username
    readonly property bool canSubmit: username.text.length > 0 && (password.text.length > 0 ||
        client.hasSavedSession && username.text === client.username && server.text === client.server)
    clip: true
    contentWidth: availableWidth
    function initialize(fresh) {
        server.text = fresh ? "https://" : client.server
        username.text = fresh ? "" : client.username
        password.text = ""
        showPassword.checked = false
        contentItem.contentY = 0
    }
    function submit() {
        const credential = password.text
        password.text = ""
        Qt.inputMethod.hide()
        client.login(server.text, username.text, credential)
    }
    function revealField(field) {
        if (!field || !field.activeFocus || !field.mapToItem) return
        const y = field.mapToItem(form, 0, 0).y
        const bottom = y + field.height + 12 * unit
        if (bottom > form.height)
            form.contentItem.contentY += bottom - form.height
        else if (y < 12 * unit)
            form.contentItem.contentY = Math.max(0, form.contentItem.contentY + y - 12 * unit)
    }

    Connections {
        target: form.contentItem
        function onMovementStarted() {
            if (Qt.inputMethod.visible) {
                Qt.inputMethod.hide()
                form.forceActiveFocus()
            }
        }
    }
    Connections {
        target: Qt.inputMethod
        function onVisibleChanged() { Qt.callLater(form.revealField, form.Window.window ? form.Window.window.activeFocusItem : null) }
        function onKeyboardRectangleChanged() { Qt.callLater(form.revealField, form.Window.window ? form.Window.window.activeFocusItem : null) }
    }
    ColumnLayout {
        width: form.availableWidth
        spacing: 8 * form.unit
        Text { text: qsTranslate("BookOrbit", "Server address"); font.pixelSize: 16 * form.unit }
        ReaderField { unit: form.unit; enabled: !client.busy; onRevealRequested: field => form.revealField(field); id: server; objectName: "serverField"; inputMethodHints: Qt.ImhUrlCharactersOnly; Accessible.name: qsTranslate("BookOrbit", "Server address") }
        Text { text: qsTranslate("BookOrbit", "Username"); font.pixelSize: 16 * form.unit }
        ReaderField { unit: form.unit; enabled: !client.busy; onRevealRequested: field => form.revealField(field); id: username; objectName: "usernameField"; inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText; Accessible.name: qsTranslate("BookOrbit", "Username") }
        Text { text: qsTranslate("BookOrbit", "Sign-in password"); font.pixelSize: 16 * form.unit }
        ReaderField { unit: form.unit; enabled: !client.busy; onRevealRequested: field => form.revealField(field); id: password; objectName: "passwordField"; echoMode: showPassword.checked ? TextInput.Normal : TextInput.Password; inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText; Accessible.name: qsTranslate("BookOrbit", "Password") }
        CheckBox {
            id: showPassword
            objectName: "showPassword"
            text: qsTranslate("BookOrbit", "Show password")
            font.pixelSize: 16 * form.unit
            implicitHeight: 44 * form.unit
            enabled: !client.busy
            onVisibleChanged: if (!visible) checked = false
        }
        Text {
            text: client.hasSavedSession ? qsTranslate("BookOrbit", "A token is saved on this device to restore your session. Your password is not saved.") : qsTranslate("BookOrbit", "After sign-in, the app will try to save a session token. Your password is not saved.")
            Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 14 * form.unit; color: "#444444"
        }
    }
}
