import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs

ApplicationWindow {
    id: window
    visible: true
    width: 430
    height: 920
    minimumWidth: 360
    minimumHeight: 640
    title: "MyChatty"
    color: "#ffffff"

    property string chooserOrigin: "files"
    property int e2eStep: 0

    Rectangle {
        anchors.fill: parent
        color: "#ffffff"
    }

    Item {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 18
        anchors.rightMargin: 18
        anchors.topMargin: Math.max(12, SafeArea.margins.top)
        height: 58
        z: 2

        IconButton {
            id: menuButton
            iconName: "menu"
            text: "Menu"
            onClicked: sidebar.open()
        }

        Button {
            anchors.horizontalCenter: parent.horizontalCenter
            height: 52
            width: Math.min(300, header.width - 2 * (menuButton.width + 14))
            text: chatController.selectorLabel
            font.pixelSize: chatController.selectorLabel.length > 18 ? 18 : 22
            onClicked: selector.open()
            contentItem: Text {
                textFormat: Text.PlainText
                text: parent.text
                color: "#111111"
                font: parent.font
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
            }
            background: Rectangle {
                radius: 26
                color: "#f7f7f7"
                border.color: "#ffffff"
            }
        }

        IconButton {
            anchors.right: parent.right
            readonly property bool offerTemporary: chatList.count === 0 && !chatController.temporaryChat
            iconName: offerTemporary ? "dashedChat" : "compose"
            text: offerTemporary ? "Start temporary chat" :
                  chatController.temporaryChat ? "Leave temporary chat and start a new chat" : "New chat"
            onClicked: {
                if (offerTemporary)
                    chatController.startTemporaryChat()
                else
                    chatController.newChat()
            }
        }
    }

    Text {
        id: temporaryNotice
        anchors.top: header.bottom
        anchors.horizontalCenter: parent.horizontalCenter
        visible: chatController.temporaryChat
        height: visible ? 24 : 0
        verticalAlignment: Text.AlignVCenter
        text: "Temporary chat · Not saved to history"
        color: "#555555"
        font.pixelSize: 13
    }

    ListView {
        id: chatList
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: temporaryNotice.bottom
        anchors.bottom: composerWrap.top
        anchors.topMargin: 24
        anchors.leftMargin: 0
        anchors.rightMargin: 0
        clip: true
        spacing: 4
        flickableDirection: Flickable.VerticalFlick
        cacheBuffer: Math.max(0, Math.round(height * 1.5))
        model: chatController.messages
        delegate: ChatBubble {
            controller: chatController
            onEditRequested: function(row, text) {
                composer.startEdit(row, text)
            }
        }

        DragHandler {
            id: touchScroll
            target: null
            acceptedDevices: PointerDevice.TouchScreen
            xAxis.enabled: false
            grabPermissions: PointerHandler.CanTakeOverFromAnything
            property real startContentY: 0

            function updateContentPosition() {
                const fingerDelta = centroid.scenePosition.y - centroid.scenePressPosition.y
                const minimum = chatList.originY
                const maximum = Math.max(minimum,
                                         chatList.originY + chatList.contentHeight - chatList.height)
                chatList.contentY = Math.max(minimum,
                                             Math.min(maximum, startContentY - fingerDelta))
            }

            onActiveChanged: {
                if (active) {
                    chatList.cancelFlick()
                    startContentY = chatList.contentY
                    updateContentPosition()
                } else {
                    const velocity = -centroid.velocity.y
                    chatList.returnToBounds()
                    if (Math.abs(velocity) > 1)
                        chatList.flick(0, velocity)
                }
            }

            onCentroidChanged: {
                if (active)
                    updateContentPosition()
            }
        }
    }

    Connections {
        target: chatController

        function onTemporaryChatChanged() {
            if (!chatController.temporaryChat)
                composer.finishEdit()
        }

        function onUserMessageSubmitted(row) {
            Qt.callLater(function() {
                chatList.forceLayout()
                chatList.positionViewAtIndex(row, ListView.Contain)
            })
        }

        function onToolApprovalRequested(row) {
            Qt.callLater(function() {
                chatList.forceLayout()
                chatList.positionViewAtIndex(row, ListView.Contain)
            })
        }
    }

    Item {
        id: emptySpace
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.bottom: composerWrap.top
        visible: chatList.count === 0
    }

    Item {
        id: composerWrap
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 14
        anchors.rightMargin: 14
        anchors.bottomMargin: 8
        height: composer.implicitHeight
        z: 3

        Composer {
            id: composer
            width: parent.width
            controller: chatController
            onAddClicked: attachmentMenu.open()
            onModelClicked: selector.open()
        }
    }

    FolderDialog {
        id: sharedFolderDialog
        title: "Share folder with Code Interpreter"
        acceptLabel: "Share"
        onAccepted: chatController.shareFolder(selectedFolder)
    }

    AttachmentMenu {
        id: attachmentMenu
        parent: Overlay.overlay
        controller: chatController
        store: settingsStore
        onChooserRequested: function(origin) {
            if (origin === "folder") {
                sharedFolderDialog.open()
                return
            }
            chooserOrigin = origin
            fileDialog.title = origin === "camera" ? "Choose from Camera Roll" :
                               origin === "photos" ? "Choose Photos" : "Choose Files"
            fileDialog.nameFilters = origin === "files" ? ["All files (*)"] :
                                                       ["Images (*.png *.jpg *.jpeg *.heic *.webp)", "All files (*)"]
            fileDialog.open()
        }
    }

    FileDialog {
        id: fileDialog
        fileMode: FileDialog.OpenFiles
        onAccepted: chatController.attachFiles(selectedFiles, chooserOrigin)
    }

    FileDialog {
        id: importDialog
        title: "Import Chat Export"
        fileMode: FileDialog.OpenFile
        nameFilters: ["Chat exports (*.json)", "All files (*)"]
        onAccepted: chatController.importConversation(selectedFile)
    }

    ModelEffortSelector {
        id: selector
        parent: Overlay.overlay
        controller: chatController
        onOpened: {
            if (initialUiState !== "selector-model")
                page = "effort"
        }
    }

    Sidebar {
        id: sidebar
        parent: Overlay.overlay
        controller: chatController
        onSettingsRequested: settingsSheet.open()
    }

    SettingsSheet {
        id: settingsSheet
        parent: Overlay.overlay
        store: settingsStore
        controller: chatController
        onImportRequested: importDialog.open()
    }

    Rectangle {
        id: toast
        visible: chatController.toast.length > 0
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: composerWrap.top
        anchors.bottomMargin: 14
        width: Math.min(toastText.implicitWidth + 34, parent.width - 40)
        height: toastText.implicitHeight + 20
        radius: 18
        color: "#111111"
        z: 8
        Text {
            id: toastText
            anchors.centerIn: parent
            width: parent.width - 22
            text: chatController.toast
            color: "#ffffff"
            font.pixelSize: 14
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignHCenter
        }
        Timer {
            running: toast.visible
            repeat: false
            interval: 2600
            onTriggered: chatController.clearToast()
        }
    }

    Timer {
        id: e2eTimer
        interval: 1000
        repeat: true
        onTriggered: {
            if (chatController.busy)
                return

            if (window.e2eStep === 0) {
                window.e2eStep = 1
                chatController.sendMessage("Reply with one short sentence about Qt.")
            } else if (window.e2eStep === 1) {
                window.e2eStep = 2
                chatController.sendMessage("Reply with one short sentence about Markdown.")
            } else {
                stop()
            }
        }
    }

    Component.onCompleted: {
        if (Qt.platform.os === "ios" || Qt.platform.os === "android")
            window.showFullScreen()
        if (initialUiState === "selector")
            selector.open()
        else if (initialUiState === "selector-model") {
            selector.page = "models"
            selector.open()
        }
        else if (initialUiState === "sidebar")
            sidebar.open()
        else if (initialUiState === "settings")
            settingsSheet.open()
        else if (initialUiState === "personalization") {
            settingsSheet.open()
            Qt.callLater(function() { settingsSheet.page = "personalization" })
        }
        else if (initialUiState === "attachments")
            attachmentMenu.open()
        else if (initialUiState === "chat-demo")
            chatController.loadDemoConversation()
        else if (initialUiState === "gemma-chat")
            chatController.selectedModel = "Gemma 4 Free"
        else if (initialUiState === "e2e-openrouter") {
            chatController.selectedModel = "Gemma 4 Free"
            e2eTimer.start()
        }
    }
}
