import QtQuick
import QtQuick.Controls

Popup {
    id: root
    property var controller
    property var store
    signal chooserRequested(string origin)

    modal: true
    dim: false
    focus: true
    width: Math.min(330, parent ? parent.width - 28 : 330)
    padding: 0
    height: Math.min(menuColumn.implicitHeight + 34, parent ? parent.height - 44 : 680)
    x: 14
    y: parent ? Math.max(22, parent.height - height - 150) : 360
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    background: Rectangle {
        color: "#f4f4f4"
        radius: 28
        border.color: "#ffffff"
        border.width: 1
    }

    component PluginSwitch: Item {
        id: control
        required property string iconName
        required property string text
        property alias checked: toggle.checked
        signal toggled()
        width: parent.width
        height: 54
        Row {
            anchors.fill: parent
            spacing: 12
            Rectangle {
                width: 54
                height: 54
                radius: 27
                color: control.iconName === "webSearch" ? "#e7f4ef" : "#e7e7e7"
                AttachmentMenuIcon {
                    anchors.centerIn: parent
                    iconName: control.iconName
                    stroke: control.iconName === "webSearch" ? "#0d3b34" : "#111111"
                    accent: control.iconName === "webSearch" ? "#008f68" : "#111111"
                }
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 54 - toggle.width - 2 * parent.spacing
                text: control.text
                color: "#111111"
                font.pixelSize: 20
                minimumPixelSize: 16
                fontSizeMode: Text.HorizontalFit
                elide: Text.ElideRight
            }
            Switch {
                id: toggle
                anchors.verticalCenter: parent.verticalCenter
                Accessible.name: control.text
                onToggled: control.toggled()
            }
        }
    }

    contentItem: Flickable {
        clip: true
        contentHeight: menuColumn.implicitHeight + 34
        boundsBehavior: Flickable.StopAtBounds

        Column {
            id: menuColumn
            x: 17
            y: 17
            width: parent.width - 34
            spacing: 12

            AttachmentMenuRow {
                label: "Camera"
                iconName: "camera"
                onClicked: {
                    root.close()
                    root.chooserRequested("camera")
                }
            }
            AttachmentMenuRow {
                label: "Photos"
                iconName: "photos"
                onClicked: {
                    root.close()
                    root.chooserRequested("photos")
                }
            }
            AttachmentMenuRow {
                label: "Files"
                iconName: "files"
                onClicked: {
                    root.close()
                    root.chooserRequested("files")
                }
            }
            Text {
                width: parent.width
                text: "Plugins"
                color: "#777777"
                font.pixelSize: 15
                font.weight: Font.Bold
                leftPadding: 8
            }
            PluginSwitch {
                text: "Web Search"
                iconName: "webSearch"
                checked: root.store ? root.store.webSearchEnabled : false
                onToggled: root.store.webSearchEnabled = checked
            }
            PluginSwitch {
                text: "Code Interpreter"
                iconName: "webBrowser"
                checked: root.store ? root.store.javaScriptUseEnabled : false
                onToggled: root.store.javaScriptUseEnabled = checked
            }
            Column {
                width: parent.width
                spacing: 6
                visible: (root.store && root.store.javaScriptUseEnabled) || shares.count > 0
                enabled: root.controller && !root.controller.busy
                Button {
                    width: parent.width
                    text: "Share folder…"
                    onClicked: {
                        root.close()
                        root.chooserRequested("folder")
                    }
                }
                Text {
                    width: parent.width
                    wrapMode: Text.Wrap
                    color: "#555555"
                    font.pixelSize: 14
                    text: "Scripts can read, change and delete files in shared folders until you leave this chat."
                }
                Repeater {
                    id: shares
                    model: root.controller ? root.controller.sharedFolders : []
                    delegate: Row {
                        required property var modelData
                        width: parent.width
                        spacing: 6
                        Column {
                            width: parent.width - removeButton.width - parent.spacing
                            Text {
                                width: parent.width
                                text: "/mnt/" + modelData.name
                                textFormat: Text.PlainText
                                wrapMode: Text.WrapAnywhere
                                font.bold: true
                                color: "#111111"
                            }
                            Text {
                                width: parent.width
                                text: modelData.path
                                textFormat: Text.PlainText
                                wrapMode: Text.WrapAnywhere
                                color: "#555555"
                                font.pixelSize: 13
                            }
                        }
                        Button {
                            id: removeButton
                            text: "Unshare"
                            onClicked: root.controller.unshareFolder(modelData.name)
                        }
                    }
                }
            }
            PluginSwitch {
                text: "Web Browser"
                iconName: "plugins"
                checked: root.store ? root.store.webBrowserEnabled : false
                onToggled: root.store.webBrowserEnabled = checked
            }
            Rectangle {
                visible: root.controller && root.controller.selectedProvider === "Anthropic"
                width: parent.width
                height: reviewColumn.implicitHeight + 24
                color: "#ffffff"
                radius: 18
                Column {
                    id: reviewColumn
                    x: 14
                    y: 12
                    width: parent.width - 28
                    spacing: 4
                    Row {
                        width: parent.width + 14
                        Text {
                            width: parent.width - reviewSwitch.width
                            anchors.verticalCenter: parent.verticalCenter
                            text: "Tool review"
                            font.pixelSize: 20
                            font.weight: Font.DemiBold
                            color: "#111111"
                        }
                        Switch {
                            id: reviewSwitch
                            Accessible.name: "Server-side tool review for this chat"
                            checked: root.controller ? root.controller.anthropicSafeguards : false
                            onToggled: root.controller.anthropicSafeguards = checked
                        }
                    }
                    Text {
                        width: parent.width
                        wrapMode: Text.Wrap
                        font.pixelSize: 14
                        color: "#595959"
                        text: "The server reviews tool calls in this chat. You decide on flagged or unreviewed calls."
                    }
                }
            }
        }
    }
}
