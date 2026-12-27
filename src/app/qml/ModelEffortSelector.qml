import QtQuick
import QtQuick.Controls

Popup {
    id: root
    property var controller
    property string page: "effort"
    property var selectedModelOption: null

    modal: true
    dim: false
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    width: Math.min(300, parent ? parent.width - 72 : 300)
    height: (page === "models" || page === "subcategories" || controller.effortOptions.length > 5 || controller.supportsProReasoning) ? 548 : 512
    x: parent ? (parent.width - width) / 2 : 80
    y: 78

    background: Rectangle {
        color: "#f4f4f4"
        radius: 30
        border.color: "#ffffff"
        border.width: 1
    }

    Column {
        anchors.fill: parent
        anchors.margins: 26
        spacing: 14

        Button {
            width: parent.width
            height: 56
            padding: 0
            onClicked: root.page = root.page === "providers" ? "effort" : "providers"
            background: Rectangle { color: "transparent" }
            contentItem: Item {
                Text {
                    anchors.left: parent.left
                    anchors.right: chevronWrap.left
                    anchors.verticalCenter: parent.verticalCenter
                    textFormat: Text.PlainText
                    readonly property bool stacked: controller.selectedMenuTitle.length > 0
                    text: controller.selectedProviderDisplayName + (controller.selectedMenuTitle
                          ? (stacked ? "\n" : " / ") + controller.selectedMenuTitle : "")
                    maximumLineCount: stacked ? 2 : 1
                    font.pixelSize: stacked ? 18 : 22
                    font.weight: Font.Bold
                    color: "#111111"
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                }
                Item {
                    id: chevronWrap
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    width: 36
                    height: parent.height

                    Chevron {
                        anchors.centerIn: parent
                        direction: root.page === "providers" ? "down" : "right"
                        color: "#111111"
                        strokeWidth: 2.5
                    }
                }
            }
        }

        Rectangle {
            width: parent.width
            height: 1
            color: "#dddddd"
        }

        Column {
            visible: root.page === "effort"
            width: parent.width
            spacing: 5
            Text {
                visible: controller.supportsProReasoning
                text: "Reasoning mode"
                color: "#999999"
                font.pixelSize: 18
                leftPadding: 35
                height: 34
                verticalAlignment: Text.AlignVCenter
            }
            Row {
                visible: controller.supportsProReasoning
                width: parent.width
                height: 44
                spacing: 8
                Repeater {
                    model: ["Standard", "Pro"]
                    delegate: Button {
                        width: (parent.width - parent.spacing) / 2
                        height: parent.height
                        padding: 0
                        onClicked: controller.selectedReasoningMode = modelData
                        background: Rectangle {
                            radius: 12
                            color: controller.selectedReasoningMode === modelData ? "#dedede" : "transparent"
                            border.color: "#d2d2d2"
                        }
                        contentItem: Text {
                            text: modelData
                            font.pixelSize: 18
                            color: "#111111"
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }
            }
            Text {
                text: "Intelligence"
                color: "#999999"
                font.pixelSize: 18
                leftPadding: 35
                height: 38
                verticalAlignment: Text.AlignVCenter
            }
            Repeater {
                model: controller.effortOptions
                delegate: Button {
                    width: parent.width
                    height: controller.supportsProReasoning && controller.effortOptions.length > 5 ? 41 : 50
                    padding: 0
                    onClicked: {
                        controller.selectedEffort = modelData
                        root.close()
                    }
                    background: Rectangle {
                        radius: 14
                        color: down ? "#e6e6e6" : "transparent"
                    }
                    contentItem: Item {
                        Text {
                            id: effortCheck
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            width: 36
                            text: controller.selectedEffort === modelData ? "✓" : ""
                            font.pixelSize: 20
                            color: "#111111"
                            verticalAlignment: Text.AlignVCenter
                            horizontalAlignment: Text.AlignLeft
                        }
                        Text {
                            anchors.left: effortCheck.right
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData
                            font.pixelSize: 22
                            color: "#111111"
                            verticalAlignment: Text.AlignVCenter
                            elide: Text.ElideRight
                        }
                    }
                }
            }
        }

        Column {
            visible: root.page === "providers"
            width: parent.width
            spacing: 5
            Text {
                text: "Provider"
                color: "#999999"
                font.pixelSize: 18
                leftPadding: 35
                height: 38
                verticalAlignment: Text.AlignVCenter
            }
            Repeater {
                model: controller.providerOptions
                delegate: Button {
                    width: parent.width
                    height: 56
                    padding: 0
                    onClicked: {
                        controller.selectedProvider = modelData.name
                        root.page = "models"
                    }
                    background: Rectangle {
                        radius: 14
                        color: down ? "#e6e6e6" : "transparent"
                    }
                    contentItem: Item {
                        Text {
                            id: providerCheck
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            width: 36
                            text: controller.selectedProvider === modelData.name ? "✓" : ""
                            font.pixelSize: 20
                            color: "#111111"
                            verticalAlignment: Text.AlignVCenter
                            horizontalAlignment: Text.AlignLeft
                        }
                        Text {
                            anchors.left: providerCheck.right
                            anchors.right: providerChevron.left
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData.displayName
                            font.pixelSize: 22
                            fontSizeMode: Text.HorizontalFit
                            minimumPixelSize: 17
                            color: "#111111"
                            verticalAlignment: Text.AlignVCenter
                            elide: Text.ElideRight
                        }
                        Item {
                            id: providerChevron
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            width: 28
                            height: parent.height
                            Chevron {
                                anchors.centerIn: parent
                                direction: "right"
                                color: "#bbbbbb"
                                strokeWidth: 2.2
                            }
                        }
                    }
                }
            }
        }

        Flickable {
            id: modelList
            visible: root.page === "models"
            width: parent.width
            height: root.height - 26 * 2 - 56 - 14 - 1 - 14
            contentWidth: width
            contentHeight: modelColumn.height
            clip: true
            flickableDirection: Flickable.VerticalFlick

            DragHandler {
                target: null
                acceptedDevices: PointerDevice.TouchScreen
                xAxis.enabled: false
                grabPermissions: PointerHandler.CanTakeOverFromAnything
                property real startContentY: 0

                function updateContentPosition() {
                    const fingerDelta = centroid.scenePosition.y - centroid.scenePressPosition.y
                    const minimum = modelList.originY
                    const maximum = Math.max(minimum,
                                             modelList.originY + modelList.contentHeight - modelList.height)
                    modelList.contentY = Math.max(minimum,
                                                  Math.min(maximum, startContentY - fingerDelta))
                }

                onActiveChanged: {
                    if (active) {
                        modelList.cancelFlick()
                        startContentY = modelList.contentY
                        updateContentPosition()
                    } else {
                        const velocity = -centroid.velocity.y
                        modelList.returnToBounds()
                        if (Math.abs(velocity) > 1)
                            modelList.flick(0, velocity)
                    }
                }

                onCentroidChanged: {
                    if (active)
                        updateContentPosition()
                }
            }

            Column {
                id: modelColumn
                width: parent.width
                spacing: 5
                Text {
                    text: controller.selectedProviderDisplayName
                    color: "#999999"
                    font.pixelSize: 18
                    leftPadding: 35
                    height: 38
                    verticalAlignment: Text.AlignVCenter
                }
                Text {
                    width: parent.width
                    visible: controller.selectedProvider === "Anthropic" && controller.modelOptions.length === 0
                    text: "Save your Claude Platform connection in Settings to load models."
                    color: "#595959"
                    wrapMode: Text.Wrap
                    font.pixelSize: 16
                }
                Repeater {
                    model: controller.modelOptions
                    delegate: Button {
                        width: parent.width
                        height: 52
                        padding: 0
                        onClicked: {
                            if (modelData.providerCategories.length > 1) {
                                root.selectedModelOption = modelData
                                root.page = "subcategories"
                            } else {
                                controller.selectModel(modelData.displayName,
                                                       modelData.providerCategories.length === 1
                                                           ? modelData.providerCategories[0].name : "")
                                root.close()
                            }
                        }
                        background: Rectangle {
                            radius: 14
                            color: down ? "#e6e6e6" : "transparent"
                        }
                        contentItem: Item {
                            Text {
                                id: modelCheck
                                anchors.left: parent.left
                                anchors.verticalCenter: parent.verticalCenter
                                width: 36
                                text: controller.selectedModel === modelData.displayName ? "✓" : ""
                                font.pixelSize: 20
                                color: "#111111"
                                verticalAlignment: Text.AlignVCenter
                                horizontalAlignment: Text.AlignLeft
                            }
                            Text {
                                anchors.left: modelCheck.right
                                anchors.right: modelFlag.left
                                anchors.verticalCenter: parent.verticalCenter
                                text: modelData.provider === "Anthropic" ? modelData.menuTitle : modelData.displayName
                                textFormat: Text.PlainText
                                font.pixelSize: 20
                                color: "#111111"
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                            }
                            Text {
                                id: modelFlag
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                width: modelData.countryFlag.length > 0 ? 34 : 0
                                visible: modelData.countryFlag.length > 0
                                text: modelData.countryFlag
                                font.family: (Qt.platform.os === "osx" || Qt.platform.os === "ios")
                                             ? "Apple Color Emoji" : ""
                                font.pixelSize: 22
                                renderType: Text.NativeRendering
                                horizontalAlignment: Text.AlignRight
                                verticalAlignment: Text.AlignVCenter
                            }
                        }
                    }
                }
            }
        }

        Column {
            visible: root.page === "subcategories"
            width: parent.width
            spacing: 5
            Text {
                text: root.selectedModelOption ? root.selectedModelOption.displayName : ""
                color: "#999999"
                font.pixelSize: 18
                leftPadding: 35
                height: 38
                verticalAlignment: Text.AlignVCenter
            }
            Repeater {
                model: root.selectedModelOption ? root.selectedModelOption.providerCategories : []
                delegate: Button {
                    width: parent.width
                    height: 52
                    padding: 0
                    onClicked: {
                        controller.selectModel(root.selectedModelOption.displayName, modelData.name)
                        root.close()
                    }
                    background: Rectangle {
                        radius: 14
                        color: down ? "#e6e6e6" : "transparent"
                    }
                    contentItem: Item {
                        Text {
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            width: 36
                            text: controller.selectedModel === root.selectedModelOption.displayName
                                  && controller.selectedProviderCategory === modelData.name ? "✓" : ""
                            font.pixelSize: 20
                            color: "#111111"
                        }
                        Text {
                            anchors.left: parent.left
                            anchors.leftMargin: 36
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData.name
                            font.pixelSize: 20
                            color: "#111111"
                        }
                        Text {
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData.countryFlag
                            font.pixelSize: 22
                        }
                    }
                }
            }
        }
    }
}
