import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Dialogs

Column {
    id: panel
    required property var hub
    required property var store
    required property var account
    property bool bootstrapOnly: false
    property bool expanded: false
    property string selected: ""
    property string action: ""
    property string detail: ""
    spacing: 10

    component ActionButton: Basic.Button {
        property bool primary: false
        implicitWidth: Math.max(70, implicitContentWidth + 26)
        implicitHeight: 36
        font.pixelSize: 14
        font.weight: Font.DemiBold
        palette.buttonText: primary ? "white" : "#25466b"
        opacity: enabled ? 1 : 0.55
        background: Rectangle {
            radius: 9
            color: parent.primary ? (parent.down ? "#173f85" : parent.hovered ? "#2054a3" : "#285eb5")
                                  : (parent.down ? "#dce4ef" : parent.hovered ? "#e5ebf4" : "#eef1f6")
            border.width: parent.visualFocus ? 2 : 0
            border.color: "#142e50"
        }
    }

    component Note: Text {
        width: parent.width
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: "#50505a"
        font.pixelSize: 14
    }

    FileDialog {
        id: openFile
        nameFilters: ["JSON files (*.json)", "All files (*)"]
        onAccepted: {
            if (panel.bootstrapOnly)
                hub.importBootstrap(selectedFile)
            else
                hub.importServers(selectedFile)
        }
    }
    FileDialog {
        id: saveFile
        fileMode: FileDialog.SaveFile
        defaultSuffix: "json"
        nameFilters: ["JSON files (*.json)"]
        onAccepted: hub.exportServers(selectedFile)
    }

    Row {
        width: parent.width
        spacing: 6
        ActionButton {
            width: parent.width - (setup.visible ? setup.width + parent.spacing : 0)
            text: (panel.expanded ? "▾  " : "▸  ") + (panel.bootstrapOnly ? "Bootstrap configuration" : "Manage connectors")
            onClicked: panel.expanded = !panel.expanded
        }
        ActionButton {
            id: setup
            visible: panel.expanded && !panel.bootstrapOnly
            enabled: !!hub && !hub.busy
            text: "More…"
            Accessible.name: "Add, import or export connectors"
            onClicked: setupMenu.open()
            Menu {
                id: setupMenu
                x: setup.width - width
                y: setup.height
                MenuItem { text: "Add HTTP server…"; onTriggered: panel.action = "add" }
                MenuItem { text: "Import .mcp.json…"; onTriggered: openFile.open() }
                MenuItem { text: "Export…"; onTriggered: panel.action = "export" }
            }
        }
    }
    Note {
        visible: bootstrapOnly && text.length > 0
        text: hub ? hub.summary : ""
    }
    Column {
        visible: panel.expanded && panel.bootstrapOnly
        width: parent.width
        spacing: 8
        enabled: !!hub && !hub.busy
        Note { text: "Use a trusted configuration server or import a saved JSON file. Review changes before applying them." }
        LabeledSecretField {
            id: endpoint
            width: parent.width
            label: "Bootstrap URL"
            secret: false
            placeholder: "https://gateway.example.org/bootstrap"
            value: hub ? hub.source.url || "" : ""
            onEdited: input => value = input
        }
        CheckBox {
            id: advanced
            checked: issuer.value.length > 0
            text: "Use an external OIDC provider"
        }
        LabeledSecretField {
            id: issuer
            visible: advanced.checked
            width: parent.width
            label: "OIDC issuer"
            secret: false
            placeholder: "https://login.example.org"
            value: hub ? hub.source.issuer || "" : ""
            onEdited: input => value = input
        }
        LabeledSecretField {
            id: client
            visible: advanced.checked
            width: parent.width
            label: "Public client ID"
            secret: false
            placeholder: "OAuth application ID"
            value: hub ? hub.source.clientId || "" : ""
            onEdited: input => value = input
        }
        LabeledSecretField {
            id: scope
            visible: advanced.checked
            width: parent.width
            label: "Scopes"
            secret: false
            placeholder: "openid profile email"
            value: hub ? hub.source.scopes || "" : ""
            onEdited: input => value = input
        }
        Flow {
            width: parent.width
            spacing: 6
            Button {
                text: "Bootstrap…"
                enabled: endpoint.value.trim().length > 0
                onClicked: hub.bootstrap(endpoint.value, advanced.checked ? issuer.value : "",
                                         advanced.checked ? client.value : "", scope.value)
            }
            Button { text: "Import JSON…"; onClicked: openFile.open() }
        }
        Button {
            id: viewConfig
            visible: !!hub && !!hub.configuration
            text: checked ? "Hide configuration" : "View configuration"
            checkable: true
        }
        Note {
            visible: viewConfig.visible && viewConfig.checked
            text: "Selected fields only. Credentials and command arguments are omitted."
        }
        ScrollView {
            width: parent.width
            height: 260
            visible: viewConfig.visible && viewConfig.checked
            clip: true
            TextArea {
                readOnly: true
                selectByMouse: true
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.WrapAnywhere
                font.pixelSize: 13
                text: visible && hub ? hub.configuration : ""
            }
        }
        Note {
            visible: text.length > 0
            text: hub ? hub.preview : ""
        }
        Flow {
            visible: !!hub && !!hub.preview
            width: parent.width
            spacing: 6
            Button { text: "Apply configuration"; onClicked: hub.apply(true) }
            Button { text: "Catalog only"; onClicked: hub.apply(false) }
            Button { text: "Discard"; onClicked: hub.cancel() }
        }
    }
    Flow {
        width: parent.width
        visible: bootstrapOnly && !!hub && hub.gateway
        spacing: 6
        Button {
            text: store && store.gatewaySignedIn ? "Renew gateway sign-in" : "Sign in to gateway"
            enabled: !!hub && !hub.busy
            onClicked: hub.signIn()
        }
        Note { text: store && store.gatewaySignedIn ? "Organizational sign-in active" : "Sign in to use the managed gateway." }
    }

    Column {
        width: parent.width
        visible: panel.expanded && !panel.bootstrapOnly
        spacing: 10
        enabled: !!hub && !hub.busy
        Note {
            text: "Remote sign-ins can reconnect on startup. Local servers start manually. Your model sees tool names and descriptions. Trusted tools follow chat approvals. Changes and restricted actions still ask."
        }
        Column {
            width: parent.width
            visible: panel.action === "add"
            spacing: 8
            LabeledSecretField {
                id: manualName
                label: "Name"
                secret: false
                width: parent.width
                placeholder: "My server"
                onEdited: input => value = input
            }
            LabeledSecretField {
                id: manualEndpoint
                label: "Streamable HTTP URL"
                secret: false
                width: parent.width
                placeholder: "https://example.org/mcp"
                onEdited: input => value = input
            }
            LabeledSecretField {
                id: manualClient
                label: "OAuth client ID (optional)"
                secret: false
                width: parent.width
                placeholder: "Automatic discovery"
                onEdited: input => value = input
            }
            Row {
                spacing: 6
                Button {
                    text: "Add"
                    onClicked: {
                        hub.add(manualName.value, manualEndpoint.value, manualClient.value)
                        panel.action = ""
                    }
                }
                Button { text: "Cancel"; onClicked: panel.action = "" }
            }
        }
        Column {
            width: parent.width
            visible: panel.action === "export"
            spacing: 6
            Note { text: "Export portable definitions only. Local command arguments and URLs will appear in plain text. Review before sharing." }
            Row {
                spacing: 6
                Button { text: "Choose file…"; onClicked: { panel.action = ""; saveFile.open() } }
                Button { text: "Cancel"; onClicked: panel.action = "" }
            }
        }
    }
    Note {
        visible: !!hub && !hub.authServer && !!hub.status && (expanded || hub.busy)
        text: visible ? hub.status : ""
    }
    Button {
        visible: !!hub && hub.busy && !hub.authServer && expanded
        text: "Cancel"
        onClicked: hub.cancel()
    }
    Repeater {
        model: panel.expanded && !panel.bootstrapOnly && hub ? hub.rows : []
        delegate: Column {
            id: item
            required property var modelData
            width: panel.width
            spacing: 5
            readonly property bool reviewing: panel.selected === modelData.name && panel.action === "review"
            readonly property bool locked: !!panel.account && (panel.account.connected || panel.account.busy)
                                           && (modelData.name === hub.microsoftName || modelData.label.indexOf("microsoft365") >= 0)
            readonly property bool signingIn: !!panel.hub && panel.hub.authServer === modelData.name
            Rectangle { width: parent.width; height: 1; color: "#e5e5ea"; visible: !item.signingIn }
            Row {
                width: parent.width
                visible: !item.signingIn
                spacing: 8
                Column {
                    width: parent.width - review.width - parent.spacing
                    spacing: 2
                    Note { text: item.modelData.name; font.bold: true; color: "#16161c"; font.pixelSize: 16 }
                    Note { text: item.modelData.label }
                }
                ActionButton {
                    id: review
                    text: item.reviewing ? "Close" : item.modelData.canStart || item.modelData.active ? "Details" : "Review…"
                    Accessible.name: text + " " + item.modelData.name
                    onClicked: {
                        if (item.reviewing) {
                            panel.action = ""
                        } else {
                            panel.selected = item.modelData.name
                            panel.detail = hub.details(panel.selected)
                            panel.action = "review"
                        }
                    }
                }
            }
            Note {
                visible: !!item.modelData.connectionError && !item.signingIn
                color: "#a32e24"
                text: item.modelData.connectionError || ""
            }
            ActionButton {
                visible: item.modelData.remote && item.modelData.canStart && !item.signingIn
                enabled: !!hub && !hub.busy && !item.locked
                text: item.modelData.connectionError ? "Try again" : "Connect"
                Accessible.name: text + " " + item.modelData.name
                onClicked: { panel.action = ""; hub.start(item.modelData.name) }
            }
            Rectangle {
                visible: item.signingIn
                width: parent.width
                height: signInBody.implicitHeight + 28
                radius: 14
                color: "#f1f6ff"
                border.color: "#c5d8f6"
                Column {
                    id: signInBody
                    x: 14
                    y: 14
                    width: parent.width - 28
                    spacing: 10
                    Note {
                        text: item.modelData.name
                        color: "#162e53"
                        font.bold: true
                        font.pixelSize: 18
                    }
                    Note {
                        color: "#354961"
                        text: item.signingIn ? (hub.confirmation || hub.status) : ""
                    }
                    Flow {
                        width: parent.width
                        spacing: 6
                        ActionButton {
                            visible: item.signingIn && !!hub.confirmation
                            primary: true
                            text: item.signingIn && hub.signInDetails ? "Sign in" : "Continue"
                            Accessible.name: text + " · " + item.modelData.name
                            onClicked: hub.confirm()
                        }
                        ActionButton { text: "Cancel"; onClicked: hub.cancel() }
                        ActionButton {
                            id: permissions
                            visible: item.signingIn && !!hub.signInDetails
                            checkable: true
                            text: checked ? "Hide permissions" : "Permissions"
                        }
                    }
                    Note {
                        visible: permissions.visible && permissions.checked
                        text: visible && hub ? hub.signInDetails : ""
                        font.pixelSize: 13
                    }
                }
            }
            Note { visible: item.locked && item.reviewing; text: "Disconnect Microsoft 365 before changing its registration." }
            Note {
                visible: item.reviewing && !!item.modelData.reconnect && !item.signingIn
                text: "Reconnects when MyChatty starts. Disconnect to stop automatic reconnection."
            }
            Note { visible: item.reviewing && !item.signingIn; text: item.reviewing ? panel.detail : "" }
            Flow {
                width: parent.width
                spacing: 6
                visible: item.reviewing && !item.signingIn
                enabled: !!hub && !hub.busy && !item.locked
                Button {
                    visible: item.modelData.canAdd
                    text: item.modelData.configured ? "Accept changes" : "Configure"
                    onClicked: { panel.action = ""; hub.configure(item.modelData.name) }
                }
                Button {
                    visible: item.modelData.canStart && !item.modelData.remote
                    text: "Connect"
                    onClicked: { panel.action = ""; hub.start(item.modelData.name) }
                }
                Button {
                    visible: item.modelData.active || !!item.modelData.reconnect
                    text: "Disconnect"
                    onClicked: { panel.action = ""; hub.disconnectServer(item.modelData.name) }
                }
                Button {
                    visible: item.modelData.configured
                    text: "Remove"
                    onClicked: { panel.action = ""; hub.remove(item.modelData.name) }
                }
            }
        }
    }
}
