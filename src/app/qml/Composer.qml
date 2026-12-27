import QtQuick
import QtQuick.Controls

Item {
    id: root
    property var controller
    property int editRow: -1
    signal addClicked()
    signal modelClicked()

    function startEdit(row, messageText) {
        editRow = row
        textArea.text = messageText
        textArea.forceActiveFocus()
        textArea.cursorPosition = textArea.text.length
    }

    function finishEdit() {
        editRow = -1
        textArea.text = ""
    }

    function sendCurrentText() {
        controller.sendMessage(textArea.text)
        textArea.text = ""
    }

    implicitHeight: column.implicitHeight

    Column {
        id: column
        width: parent.width
        spacing: 8

        Rectangle {
            visible: root.editRow >= 0
            width: parent.width
            implicitHeight: editBannerRow.implicitHeight + 14
            radius: 8
            color: "#eef1f5"
            border.color: "#dce2ea"

            Row {
                id: editBannerRow
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 7
                spacing: 8

                Text {
                    width: Math.max(0, parent.width - editModelButton.width - cancelEditButton.width - 16)
                    text: "Editing"
                    color: "#3d4756"
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                }

                Button {
                    id: editModelButton
                    width: Math.min(190, Math.max(112, editModelLabel.implicitWidth + 24))
                    height: 30
                    padding: 0
                    onClicked: root.modelClicked()
                    contentItem: Text {
                        id: editModelLabel
                        textFormat: Text.PlainText
                        text: controller.selectorLabel
                        color: "#26313f"
                        font.pixelSize: 13
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                    }
                    background: Rectangle { radius: 8; color: "#ffffff"; border.color: "#dce2ea" }
                }

                Button {
                    id: cancelEditButton
                    width: 70
                    height: 30
                    text: "Cancel"
                    padding: 0
                    onClicked: root.finishEdit()
                    contentItem: Text {
                        text: parent.text
                        color: "#526070"
                        font.pixelSize: 13
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle { radius: 8; color: "#ffffff"; border.color: "#dce2ea" }
                }
            }
        }

        Flow {
            id: attachmentFlow
            width: parent.width
            visible: root.editRow < 0 && controller.pendingAttachments.length > 0
            spacing: 8
            leftPadding: 10
            rightPadding: 10
            Repeater {
                model: controller.pendingAttachments
                delegate: Rectangle {
                    height: 34
                    width: Math.min(label.implicitWidth + 42, attachmentFlow.width - 20)
                    radius: 17
                    color: "#eeeeee"
                    border.color: "#dddddd"
                    Row {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 6
                        spacing: 6
                        Text {
                            id: label
                            text: modelData.fileName
                            width: parent.width - 30
                            elide: Text.ElideMiddle
                            font.pixelSize: 13
                            color: "#333333"
                            anchors.verticalCenter: parent.verticalCenter
                        }
                        Button {
                            width: 22
                            height: 22
                            anchors.verticalCenter: parent.verticalCenter
                            text: "x"
                            padding: 0
                            font.pixelSize: 12
                            onClicked: controller.removePendingAttachment(modelData.id)
                            background: Rectangle { radius: 11; color: "#dddddd" }
                        }
                    }
                }
            }
        }

        Rectangle {
            visible: root.editRow < 0 && controller.queuedPromptCount > 0
            width: parent.width
            implicitHeight: queuedRow.implicitHeight + 14
            radius: 8
            color: "#eef1f5"
            border.color: "#dce2ea"

            Row {
                id: queuedRow
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 7
                spacing: 8

                Text {
                    width: parent.width
                    text: controller.supportsMidTurnSteering
                          ? "Steering update pending — it will redirect the current reply."
                          : controller.queuedPromptCount === 1
                          ? "1 message queued — sends after the current reply."
                          : "%1 messages queued — they send after the current reply.".arg(controller.queuedPromptCount)
                    color: "#3d4756"
                    font.pixelSize: 13
                    elide: Text.ElideRight
                }
            }
        }

        Rectangle {
            id: composerBox
            width: parent.width
            height: Math.max(58, Math.min(300, textArea.implicitHeight + 22))
            radius: Math.min(29, height / 2)
            color: "#fbfbfb"
            border.color: "#ffffff"
            border.width: 1

            Row {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 8
                spacing: 8

                Button {
                    id: addButton
                    width: 42
                    height: 42
                    anchors.verticalCenter: parent.verticalCenter
                    visible: root.editRow < 0
                    text: "+"
                    font.pixelSize: 33
                    padding: 0
                    onClicked: root.addClicked()
                    background: Rectangle { radius: 21; color: "transparent" }
                }

                Button {
                    id: approvalButton
                    width: 40
                    height: 40
                    padding: 0
                    visible: addButton.visible
                    anchors.verticalCenter: parent.verticalCenter
                    readonly property string mode: controller.approvalMode
                    readonly property string label: mode === "always" ? "Approve always"
                                                   : mode === "review" ? "Approve for me" : "Always ask"
                    Accessible.name: "Tool approvals — " + label
                    ToolTip.visible: hovered && !approvalMenu.visible
                    ToolTip.text: Accessible.name
                    ToolTip.delay: 450
                    onClicked: approvalMenu.open()
                    background: Rectangle {
                        radius: 20
                        color: approvalButton.down || approvalMenu.visible ? "#e5e9ef" : "transparent"
                        border.color: approvalButton.visualFocus ? "#325faf" : "transparent"
                    }
                    contentItem: Item {
                        Canvas {
                            anchors.centerIn: parent
                            width: 26
                            height: 28
                            onPaint: {
                                const ctx = getContext("2d")
                                ctx.clearRect(0, 0, width, height)
                                ctx.beginPath()
                                ctx.moveTo(13, 2)
                                ctx.lineTo(23, 6)
                                ctx.bezierCurveTo(23, 16, 22, 21, 13, 26)
                                ctx.bezierCurveTo(4, 21, 3, 16, 3, 6)
                                ctx.closePath()
                                ctx.lineWidth = 2
                                ctx.strokeStyle = "#333c48"
                                ctx.stroke()
                            }
                        }
                        Text {
                            anchors.centerIn: parent
                            anchors.verticalCenterOffset: -1
                            text: approvalButton.mode === "always" ? "✓" : approvalButton.mode === "review" ? "✦" : "?"
                            color: approvalButton.mode === "always" ? "#ad410a" : approvalButton.mode === "review" ? "#315ac3" : "#333c48"
                            font.pixelSize: 16
                            font.bold: true
                        }
                    }
                    Menu {
                        id: approvalMenu
                        y: -height - 6
                        width: 244
                        MenuItem { text: "Tool approvals · This chat"; enabled: false }
                        MenuItem {
                            text: "Approve always"
                            checkable: true
                            checked: approvalButton.mode === "always"
                            onTriggered: controller.approvalMode = "always"
                        }
                        MenuItem {
                            text: "Approve for me"
                            checkable: true
                            checked: approvalButton.mode === "review"
                            onTriggered: controller.approvalMode = "review"
                        }
                        MenuItem {
                            text: "Always ask"
                            checkable: true
                            checked: approvalButton.mode === "ask"
                            onTriggered: controller.approvalMode = "ask"
                        }
                    }
                }

                TextArea {
                    id: textArea
                    width: Math.max(0, parent.width - (addButton.visible ? addButton.width + approvalButton.width + micButton.width + 32 : 8) - sendButton.width)
                    // Grow with content until the composer box hits its cap,
                    // then become a viewport of exactly the remaining space.
                    height: Math.min(implicitHeight, composerBox.height - 22)
                    clip: true
                    anchors.verticalCenter: parent.verticalCenter
                    placeholderText: root.editRow >= 0 ? "Edit message" : "Ask AI"
                    textFormat: TextEdit.PlainText
                    wrapMode: TextEdit.Wrap
                    font.pixelSize: 22
                    color: "#111111"
                    placeholderTextColor: "#999999"
                    background: null
                    topPadding: 8
                    bottomPadding: 8
                    verticalAlignment: lineCount > 1 ? Text.AlignTop : Text.AlignVCenter
                    // Qt's TextArea does not reliably follow the caret once it
                    // scrolls internally, so keep the cursor line on screen by
                    // hand: map the caret position to viewport coordinates and
                    // nudge contentY whenever it approaches either edge.
                    onCursorPositionChanged: {
                        const caret = textArea.positionToRectangle(textArea.cursorPosition)
                        const edge = 16
                        if (caret.y < edge) {
                            contentY = Math.max(0, contentY - (edge - caret.y))
                        } else if (caret.y + caret.height > height - edge) {
                            const maxScroll = Math.max(0, contentHeight - height + topPadding + bottomPadding)
                            contentY = Math.min(maxScroll,
                                                contentY + (caret.y + caret.height) - (height - edge))
                        }
                    }
                    Keys.onReturnPressed: function(event) {
                        const mods = event.modifiers & (Qt.ShiftModifier | Qt.AltModifier | Qt.ControlModifier | Qt.MetaModifier)
                        event.accepted = true
                        if (mods === 0) {
                            if (root.editRow >= 0)
                                sendButton.clicked()
                            else
                                sendCurrentText()
                        } else {
                            textArea.insert(textArea.cursorPosition, "\n")
                        }
                    }
                }

                Button {
                    id: micButton
                    width: 40
                    height: 40
                    anchors.verticalCenter: parent.verticalCenter
                    visible: root.editRow < 0
                    onClicked: controller.notifyNotImplemented("Microphone")
                    contentItem: Item {
                        MicrophoneIcon {
                            anchors.centerIn: parent
                            color: "#111111"
                        }
                    }
                    background: Rectangle { radius: 20; color: "transparent" }
                }

                Button {
                    id: sendButton
                    width: 48
                    height: 48
                    anchors.verticalCenter: parent.verticalCenter
                    enabled: controller.busy || root.editRow >= 0
                                 || textArea.length > 0 || controller.pendingAttachments.length > 0
                    readonly property bool canSteer: controller.busy
                                                       && controller.supportsMidTurnSteering
                                                       && textArea.length > 0
                    text: controller.busy && !canSteer ? "■" : (root.editRow >= 0 ? "✓" : "↑")
                    font.pixelSize: controller.busy && !canSteer ? 20 : 25
                    font.weight: Font.Bold
                    Accessible.name: canSteer ? "Steer current response"
                                             : controller.busy ? "Abort"
                                             : (root.editRow >= 0 ? "Save" : "Send")
                    onClicked: {
                        if (controller.busy) {
                            if (canSteer) {
                                sendCurrentText()
                                return
                            }
                            controller.abortActiveRequest()
                            return
                        }
                        if (root.editRow >= 0) {
                            controller.amendUserMessage(root.editRow, textArea.text)
                            root.finishEdit()
                        } else {
                            controller.sendMessage(textArea.text)
                            textArea.text = ""
                        }
                    }
                    contentItem: Text {
                        text: sendButton.text
                        color: "#ffffff"
                        font: sendButton.font
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 24
                        color: !sendButton.enabled ? "#777777"
                            : controller.busy && !sendButton.canSteer ? "#e5484d" : "#000000"
                    }
                }
            }
        }
    }
}
