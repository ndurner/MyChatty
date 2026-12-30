import QtQuick
import QtQuick.Controls

Popup {
    id: root
    property var store
    property var controller
    property string page: "settings"
    property bool savingModels: false
    signal importRequested()

    Connections {
        target: root.store
        function onDiscoveryFinished(success) {
            if (root.savingModels) {
                root.savingModels = false
                if (success)
                    root.close()
                else
                    settingsList.contentY = Math.max(0, anthropicCard.y - 42)
            }
        }
    }
    onClosed: savingModels = false

    modal: true
    dim: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    width: parent ? parent.width : 430
    height: parent ? parent.height : 900
    x: 0
    y: 0
    padding: 0
    onOpened: page = "settings"

    background: Rectangle {
        color: "#efeff3"
    }

    Item {
        anchors.fill: parent

        Rectangle {
            anchors.fill: parent
            anchors.topMargin: 70
            color: "#f5f5f8"
            radius: 34
        }

        Column {
            anchors.fill: parent
            anchors.leftMargin: 20
            anchors.rightMargin: 20
            anchors.topMargin: 86
            anchors.bottomMargin: 24
            spacing: 24

            Row {
                width: parent.width
                height: 56
                Button {
                    width: 56
                    height: 56
                    text: page === "settings" ? "×" : "‹"
                    font.pixelSize: 24
                    onClicked: {
                        if (page === "settings")
                            root.close()
                        else
                            page = "settings"
                    }
                    background: Rectangle {
                        radius: 28
                        color: "#ffffff"
                    }
                }
                Text {
                    width: parent.width - 152
                    height: parent.height
                    text: page === "settings" ? "Settings" : "Personalization"
                    font.pixelSize: 23
                    font.weight: Font.Bold
                    color: "#111111"
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                Button {
                    width: 96
                    height: 56
                    text: store.discovering ? "Loading…" : "Save"
                    font.pixelSize: 20
                    enabled: !store.discovering
                    onClicked: {
                        if (page === "personalization") {
                            store.save()
                            page = "settings"
                            return
                        }
                        const needsModels = (store.anthropicKey.trim().length > 0 || store.gatewaySignedIn) && !store.anthropicModelCount
                        root.savingModels = needsModels
                        store.save(true)
                        if (!needsModels)
                            root.close()
                    }
                    contentItem: Text {
                        text: parent.text
                        color: parent.enabled ? "#111111" : "#aaaaaa"
                        font: parent.font
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 28
                        color: "#ffffff"
                    }
                }
            }

            Flickable {
                id: settingsList
                visible: page === "settings"
                width: parent.width
                height: parent.height - 80
                contentWidth: width
                contentHeight: settingsContent.height
                clip: true

                Column {
                    id: settingsContent
                    width: parent.width
                    enabled: !root.savingModels
                    spacing: 24

                    Text {
                        text: "Providers"
                        color: "#969696"
                        font.pixelSize: 21
                        font.weight: Font.Bold
                        leftPadding: 18
                    }
                    Rectangle {
                        width: parent.width
                        height: 420
                        radius: 26
                        color: "#ffffff"
                        Column {
                            anchors.fill: parent
                            anchors.margins: 18
                            spacing: 12
                            LabeledSecretField {
                                width: parent.width
                                label: "OpenAI API Key"
                                value: store.openAIKey
                                onEdited: value => store.openAIKey = value
                            }
                            LabeledSecretField {
                                width: parent.width
                                label: "OpenRouter API Key"
                                value: store.openRouterKey
                                onEdited: value => store.openRouterKey = value
                            }
                            LabeledSecretField {
                                width: parent.width
                                label: "NVIDIA API Key"
                                value: store.nvidiaKey
                                onEdited: value => store.nvidiaKey = value
                            }
                            LabeledSecretField {
                                width: parent.width
                                label: "Exa API Key"
                                value: store.exaKey
                                onEdited: value => store.exaKey = value
                            }
                        }
                    }
                    Text {
                        text: "Claude Platform"
                        color: "#969696"
                        font.pixelSize: 21
                        font.weight: Font.Bold
                        leftPadding: 18
                    }
                    Rectangle {
                        id: anthropicCard
                        width: parent.width
                        height: anthropicSettings.implicitHeight + 36
                        color: "#ffffff"
                        radius: 26
                        Column {
                            id: anthropicSettings
                            x: 18
                            y: 18
                            width: parent.width - 36
                            spacing: 12
                            ConnectorPanel {
                                width: parent.width
                                hub: root.controller.connectors
                                store: root.store
                                account: root.controller.microsoft365
                                enabled: !root.controller.busy
                                bootstrapOnly: true
                            }
                            LabeledSecretField {
                                width: parent.width
                                label: "Base URL"
                                secret: false
                                placeholder: "https://aws-external-anthropic.eu-central-1.api.aws/v1"
                                value: store.anthropicBaseUrl
                                onEdited: value => store.anthropicBaseUrl = value
                            }
                            LabeledSecretField {
                                width: parent.width
                                label: "API key"
                                visible: !store.gatewaySignedIn
                                value: store.anthropicKey
                                onEdited: value => store.anthropicKey = value
                            }
                            ComboBox {
                                width: parent.width
                                visible: !store.gatewaySignedIn
                                model: ["API key (x-api-key)", "Bearer token (Authorization)"]
                                currentIndex: store.anthropicBearer ? 1 : 0
                                onActivated: index => store.anthropicBearer = index === 1
                            }
                            LabeledSecretField {
                                width: parent.width
                                label: store.anthropicWorkspaceRequired ? "Workspace ID" : "Workspace ID (optional)"
                                secret: false
                                placeholder: store.anthropicWorkspaceRequired ? "From AWS Console → Workspaces" : "If required by your provider"
                                value: store.anthropicWorkspaceId
                                onEdited: value => store.anthropicWorkspaceId = value
                            }
                            Row {
                                width: parent.width
                                spacing: 8
                                Text {
                                    width: parent.width - (refreshModels.visible ? refreshModels.width + 8 : 0)
                                    anchors.verticalCenter: parent.verticalCenter
                                    wrapMode: Text.Wrap
                                    textFormat: Text.PlainText
                                    color: store.discoveryStatus && !store.discovering ? "#ae362c" : "#666666"
                                    text: store.discoveryStatus || (store.anthropicModelCount
                                          ? store.anthropicModelCount + (store.anthropicModelCount === 1 ? " model available" : " models available")
                                          : "Save to load models from this endpoint.")
                                }
                                Button {
                                    id: refreshModels
                                    visible: store.anthropicModelCount > 0
                                    enabled: !store.discovering
                                    flat: true
                                    text: "Refresh"
                                    onClicked: store.discoverAnthropicModels()
                                }
                            }
                        }
                    }
                    Text {
                        text: "Connectors"
                        color: "#969696"
                        font.pixelSize: 21
                        font.weight: Font.Bold
                        leftPadding: 18
                    }
                    Rectangle {
                        width: parent.width
                        height: connectorPanel.implicitHeight + 36
                        color: "#ffffff"
                        radius: 26
                        ConnectorPanel {
                            id: connectorPanel
                            x: 18
                            y: 18
                            width: parent.width - 36
                            hub: root.controller.connectors
                            store: root.store
                            account: root.controller.microsoft365
                            enabled: !root.controller.busy
                        }
                    }
                    Text {
                        visible: !!root.controller.microsoft365
                        text: "Microsoft 365"
                        color: "#969696"
                        font.pixelSize: 21
                        font.weight: Font.Bold
                        leftPadding: 18
                    }
                    Rectangle {
                        id: microsoftCard
                        readonly property var account: root.controller.microsoft365
                        visible: !!account
                        enabled: !root.controller.busy
                        width: parent.width
                        height: microsoftSettings.implicitHeight + 36
                        color: "#ffffff"
                        radius: 26
                        Column {
                            id: microsoftSettings
                            x: 18
                            y: 18
                            width: parent.width - 36
                            spacing: 12
                            Text {
                                width: parent.width
                                wrapMode: Text.Wrap
                                color: "#444444"
                                textFormat: Text.PlainText
                                text: root.controller.connectors.microsoftAccess
                            }
                            Text {
                                width: parent.width
                                visible: !!root.controller.connectors.microsoftName
                                textFormat: Text.PlainText
                                wrapMode: Text.Wrap
                                text: "Managed by " + root.controller.connectors.microsoftName
                            }
                            LabeledSecretField {
                                id: tenantIdField
                                width: parent.width
                                label: "Directory (tenant) ID"
                                placeholder: "Microsoft Entra tenant ID"
                                secret: false
                                visible: !!microsoftCard.account && !microsoftCard.account.connected
                                enabled: visible && !microsoftCard.account.busy && !root.controller.connectors.microsoftName
                                property string manualValue: microsoftCard.account ? microsoftCard.account.tenantId : ""
                                value: root.controller.connectors.microsoftName ? root.controller.connectors.registration.tenant : manualValue
                                onEdited: input => manualValue = input
                            }
                            LabeledSecretField {
                                id: clientIdField
                                width: parent.width
                                label: "Application (client) ID"
                                placeholder: "Desktop app registered for localhost"
                                secret: false
                                visible: tenantIdField.visible
                                enabled: tenantIdField.enabled
                                property string manualValue: microsoftCard.account ? microsoftCard.account.clientId : ""
                                value: root.controller.connectors.microsoftName ? root.controller.connectors.registration.client : manualValue
                                onEdited: input => manualValue = input
                            }
                            Text {
                                width: parent.width
                                wrapMode: Text.Wrap
                                textFormat: Text.PlainText
                                color: "#444444"
                                text: microsoftCard.account ? (microsoftCard.account.connected
                                    ? (root.controller.connectors.microsoftAccess && microsoftCard.account.restriction()) || microsoftCard.account.status
                                    : microsoftCard.account.status) : ""
                            }
                            Flow {
                                width: parent.width
                                spacing: 8
                                Button {
                                    visible: !!microsoftCard.account && !microsoftCard.account.busy
                                    text: microsoftCard.account && microsoftCard.account.connected ? "Check connection" : "Connect"
                                    onClicked: {
                                        if (microsoftCard.account.connected)
                                            microsoftCard.account.checkConnection()
                                        else
                                            microsoftCard.account.signIn(tenantIdField.value, clientIdField.value)
                                    }
                                }
                                Button {
                                    visible: !!microsoftCard.account && microsoftCard.account.connected && !microsoftCard.account.busy
                                    text: "Disconnect"
                                    onClicked: microsoftCard.account.disconnectAccount()
                                }
                                Button {
                                    visible: !!microsoftCard.account && microsoftCard.account.busy
                                    text: "Cancel"
                                    onClicked: microsoftCard.account.cancel()
                                }
                            }
                        }
                    }
                    Text {
                        text: "Chat History"
                        color: "#969696"
                        font.pixelSize: 21
                        font.weight: Font.Bold
                        leftPadding: 18
                    }
                    Button {
                        width: parent.width
                        height: 76
                        text: "Import Chat Export"
                        font.pixelSize: 22
                        onClicked: root.importRequested()
                        background: Rectangle {
                            radius: 26
                            color: "#ffffff"
                        }
                        contentItem: Text {
                            text: parent.text
                            color: "#111111"
                            font: parent.font
                            leftPadding: 22
                            verticalAlignment: Text.AlignVCenter
                        }
                    }

                    Text {
                        text: "Files"
                        color: "#969696"
                        font.pixelSize: 21
                        font.weight: Font.Bold
                        leftPadding: 18
                    }
                    Rectangle {
                        width: parent.width
                        height: 88
                        radius: 26
                        color: "#ffffff"
                        Row {
                            anchors.fill: parent
                            anchors.leftMargin: 22
                            anchors.rightMargin: 18
                            spacing: 14
                            Text {
                                width: parent.width - pdfEngine.width - 14
                                height: parent.height
                                text: "OpenRouter PDF"
                                color: "#111111"
                                font.pixelSize: 22
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                            }
                            ComboBox {
                                id: pdfEngine
                                width: 158
                                anchors.verticalCenter: parent.verticalCenter
                                model: ["cloudflare-ai", "native"]
                                currentIndex: store.openRouterPdfEngine === "native" ? 1 : 0
                                onActivated: store.openRouterPdfEngine = currentText
                            }
                        }
                    }

                    Text {
                        text: "Search"
                        color: "#969696"
                        font.pixelSize: 21
                        font.weight: Font.Bold
                        leftPadding: 18
                    }
                    Rectangle {
                        width: parent.width
                        height: 76
                        radius: 26
                        color: "#ffffff"
                        Item {
                            anchors.fill: parent
                            anchors.leftMargin: 22
                            anchors.rightMargin: 18
                            Text {
                                anchors.left: parent.left
                                anchors.right: exaSearchSwitch.left
                                anchors.rightMargin: 12
                                anchors.verticalCenter: parent.verticalCenter
                                text: "Use Exa"
                                color: "#111111"
                                font.pixelSize: 22
                                elide: Text.ElideRight
                            }
                            Switch {
                                id: exaSearchSwitch
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                checked: store.exaSearchEnabled
                                onToggled: store.exaSearchEnabled = checked
                            }
                        }
                    }
                    Text {
                        text: "Advanced Settings"
                        color: "#969696"
                        font.pixelSize: 21
                        font.weight: Font.Bold
                        leftPadding: 18
                    }
                    Rectangle {
                        width: parent.width
                        height: 76
                        radius: 26
                        color: "#ffffff"
                        Item {
                            anchors.fill: parent
                            anchors.leftMargin: 22
                            anchors.rightMargin: 18
                            Text {
                                anchors.left: parent.left
                                anchors.right: pageScreenshotsSwitch.left
                                anchors.rightMargin: 12
                                anchors.verticalCenter: parent.verticalCenter
                                text: "Page Screenshots"
                                color: "#111111"
                                font.pixelSize: 22
                                elide: Text.ElideRight
                            }
                            Switch {
                                id: pageScreenshotsSwitch
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                checked: store.pageScreenshotsEnabled
                                onToggled: store.pageScreenshotsEnabled = checked
                            }
                        }
                    }
                    Text {
                        text: "Customize"
                        color: "#969696"
                        font.pixelSize: 21
                        font.weight: Font.Bold
                        leftPadding: 18
                    }
                    Button {
                        width: parent.width
                        height: 76
                        onClicked: page = "personalization"
                        background: Rectangle {
                            radius: 26
                            color: "#ffffff"
                        }
                        contentItem: Item {
                            anchors.fill: parent
                            Text {
                                anchors.left: parent.left
                                anchors.leftMargin: 22
                                anchors.right: disclosure.left
                                anchors.rightMargin: 8
                                anchors.verticalCenter: parent.verticalCenter
                                text: "Personalization"
                                color: "#111111"
                                font.pixelSize: 23
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                            }
                            Item {
                                id: disclosure
                                anchors.right: parent.right
                                anchors.rightMargin: 22
                                anchors.verticalCenter: parent.verticalCenter
                                width: 32
                                height: parent.height

                                Chevron {
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    direction: "right"
                                    color: "#bbbbbb"
                                    strokeWidth: 2.3
                                }
                            }
                        }
                    }
                }
            }

            Column {
                visible: page === "personalization"
                width: parent.width
                spacing: 16
                Text {
                    text: "Custom instructions"
                    color: "#969696"
                    font.pixelSize: 21
                    font.weight: Font.Bold
                    leftPadding: 18
                }
                Rectangle {
                    width: parent.width
                    height: 190
                    radius: 26
                    color: "#ffffff"
                    TextArea {
                        anchors.fill: parent
                        anchors.margins: 18
                        text: store.customInstructions
                        wrapMode: TextEdit.Wrap
                        font.pixelSize: 20
                        color: "#111111"
                        background: null
                        onTextChanged: store.customInstructions = text
                    }
                }
            }
        }
    }
}
