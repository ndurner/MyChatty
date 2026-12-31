import QtQuick
import QtQuick.Controls

Item {
    id: root
    required property int index
    required property bool isUser
    required property bool isAssistant
    required property string text
    required property var blocks
    required property string reasoning
    required property bool outputLimitReached
    required property var attachments
    required property bool streaming
    required property var toolCalls
    required property bool toolOnly
    required property var approval
    property var controller
    signal editRequested(int row, string text)

    function hasUsefulReasoning(value) {
        var text = (value || "").trim()
        return text.length > 0 && text !== "Thought"
    }

    function displayReasoning(value) {
        var lines = (value || "").trim().split(/\r?\n/)
        var output = []
        var current = ""

        function flush() {
            if (current.length > 0) {
                output.push(current)
                current = ""
            }
        }

        for (var i = 0; i < lines.length; ++i) {
            var line = lines[i].trim()
            if (line.length === 0)
                continue

            var isListItem = /^([-*+]\s+|\d+[.)]\s+)/.test(line)
            var isStructure = isListItem || /^(#{1,6}\s+|```|>\s*)/.test(line)
            if (isStructure) {
                flush()
                output.push(line)
            } else if (output.length > 0 && /^([-*+]\s+|\d+[.)]\s+)/.test(output[output.length - 1])) {
                output[output.length - 1] += " " + line
            } else {
                current += (current.length > 0 ? " " : "") + line
            }
        }
        flush()
        return output.join("\n")
    }

    function openLink(link) {
        Qt.openUrlExternally(link)
    }

    // Each paragraph delegate owns a text editor and a selection menu. Render
    // adjacent paragraphs in one editor, preserving the column's spacing.
    function displayBlocks(source, spacing) {
        if (source.length < 2)
            return source
        const result = []
        for (let i = 0; i < source.length; ++i) {
            const first = source[i]
            if (first.type !== "paragraph" || source[i + 1]?.type !== "paragraph") {
                result.push(first)
                continue
            }
            let html = '<p style="margin:0">' + first.html + '</p>'
            while (source[i + 1]?.type === "paragraph") {
                html += '<p style="margin:' + spacing + 'px 0 0 0">' + source[++i].html + '</p>'
            }
            result.push({ type: "paragraph", html: html })
        }
        return result
    }

    width: ListView.view ? ListView.view.width : 400
    visible: !root.toolOnly
    implicitHeight: root.toolOnly ? 0 : bubbleColumn.implicitHeight + 18

    Column {
        id: bubbleColumn
        width: parent.width - 32
        x: 16
        y: 8
        spacing: 12

        Text {
            visible: root.index === 0
            anchors.horizontalCenter: parent.horizontalCenter
            text: "Today"
            color: "#999999"
            font.pixelSize: 14
            font.weight: Font.DemiBold
        }

        Flow {
            visible: attachments.length > 0
            width: parent.width
            spacing: 8
            Repeater {
                model: attachments
                delegate: Rectangle {
                    width: modelData.isImage ? 112 : Math.min(fileName.implicitWidth + 28, parent.width)
                    height: modelData.isImage ? 112 : 38
                    radius: 18
                    color: "#eeeeee"
                    border.color: "#dddddd"
                    clip: true
                    Image {
                        visible: modelData.isImage
                        anchors.fill: parent
                        anchors.margins: 2
                        source: modelData.url
                        fillMode: Image.PreserveAspectCrop
                    }
                    Text {
                        id: fileName
                        visible: !modelData.isImage
                        anchors.centerIn: parent
                        width: parent.width - 20
                        text: modelData.fileName
                        elide: Text.ElideMiddle
                        color: "#333333"
                        font.pixelSize: 13
                    }
                }
            }
        }

        Item {
            id: userMessageWrap
            visible: root.isUser
            width: parent.width
            implicitHeight: userBubble.height + (userHover.hovered ? userActions.height + 6 : 0)

            HoverHandler {
                id: userHover
            }

            TapHandler {
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                gesturePolicy: TapHandler.WithinBounds
                onLongPressed: userMenu.popup()
            }

            Menu {
                id: userMenu
                MenuItem {
                    text: "Copy"
                    onTriggered: controller.copyMessage(root.index)
                }
                MenuItem {
                    text: "Edit"
                    enabled: !controller.busy
                    onTriggered: root.editRequested(root.index, root.text)
                }
            }

            Rectangle {
                id: userBubble
                anchors.right: parent.right
                width: Math.min(userText.implicitWidth + 42, parent.width * 0.78)
                height: userText.implicitHeight + 30
                radius: 26
                color: "#000000"

                SelectableTextEdit {
                    id: userText
                    anchors.fill: parent
                    anchors.margins: 17
                    text: root.text
                    textFormat: TextEdit.PlainText
                    wrapMode: TextEdit.Wrap
                    readOnly: true
                    selectByMouse: true
                    selectByKeyboard: true
                    color: "#ffffff"
                    font.pixelSize: 20
                }
            }

            Row {
                id: userActions
                visible: userHover.hovered || userMenu.visible
                anchors.top: userBubble.bottom
                anchors.topMargin: 6
                anchors.right: userBubble.right
                height: 30
                spacing: 8

                Button {
                    width: 58
                    height: 30
                    text: "Copy"
                    padding: 0
                    onClicked: controller.copyMessage(root.index)
                    contentItem: Text {
                        text: parent.text
                        color: "#666666"
                        font.pixelSize: 13
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle { radius: 8; color: "#f1f1f1" }
                }

                Button {
                    width: 54
                    height: 30
                    text: "Edit"
                    padding: 0
                    enabled: !controller.busy
                    onClicked: root.editRequested(root.index, root.text)
                    contentItem: Text {
                        text: parent.text
                        color: parent.enabled ? "#666666" : "#aaaaaa"
                        font.pixelSize: 13
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle { radius: 8; color: "#f1f1f1" }
                }
            }
        }

        Column {
            visible: root.isAssistant
            width: parent.width
            spacing: 12

            Text {
                visible: root.streaming && !root.text && !root.hasUsefulReasoning(root.reasoning)
                         && root.toolCalls.length === 0
                text: qsTr("Thinking…")
                color: "#777777"
                font.pixelSize: 17
            }

            SelectableTextEdit {
                visible: root.hasUsefulReasoning(reasoning)
                width: parent.width
                text: root.displayReasoning(reasoning)
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.WordWrap
                readOnly: true
                selectByMouse: true
                selectByKeyboard: true
                color: "#9b9b9b"
                font.pixelSize: 19
            }

            Column {
                visible: root.toolCalls.length > 0
                width: parent.width
                spacing: 8
                Repeater {
                    model: root.toolCalls
                    delegate: Rectangle {
                        id: toolCard
                        readonly property var reviews: modelData.reviews || []
                        readonly property string reviewer: reviews.length ? (reviews[0].reviewer || "Luna") : ""
                        readonly property real lowestScore: modelData.minimumSafetyScore ?? 1
                        readonly property string outcome: reviews.length ? (reviews[0].outcome || "") : ""
                        function outcomeLabel(value) {
                            return value === "not_flagged" ? "Not flagged" : value === "flagged" ? "Flagged" : "Unavailable"
                        }
                        function scoreLabel(score) {
                            return (Math.floor(score * 10000 + 1e-8) / 100) + "%"
                        }
                        width: parent.width
                        implicitHeight: toolHeader.height + (detailLoader.active ? detailLoader.height + 10 : 0)
                        height: implicitHeight
                        radius: 8
                        color: "#eef1f5"
                        border.color: "#dce2ea"
                        property bool expanded: false
                        clip: true

                        Column {
                            anchors.fill: parent
                            anchors.margins: 0

                            Button {
                                id: toolHeader
                                width: parent.width
                                height: 42
                                padding: 0
                                onClicked: toolCard.expanded = !toolCard.expanded
                                background: Rectangle {
                                    color: toolHeader.down ? "#dde4ee" : "transparent"
                                }
                                contentItem: Row {
                                    anchors.fill: parent
                                    anchors.leftMargin: 12
                                    anchors.rightMargin: 12
                                    spacing: 8
                                    Text {
                                        text: modelData.isOutput ? "✓" : "⚒"
                                        color: "#627084"
                                        font.pixelSize: 16
                                        anchors.verticalCenter: parent.verticalCenter
                                    }
                                    Text {
                                        width: Math.max(0, parent.width - 48 - (scoreBadge.visible ? scoreBadge.width + 8 : 0))
                                        text: modelData.isOutput ? modelData.label : "Used tool " + modelData.label + (modelData.hasOutput ? " · result" : "")
                                        color: "#3d4756"
                                        font.pixelSize: 15
                                        font.weight: Font.DemiBold
                                        elide: Text.ElideRight
                                        anchors.verticalCenter: parent.verticalCenter
                                    }
                                    Text {
                                        id: scoreBadge
                                        visible: toolCard.reviews.length > 0
                                        anchors.verticalCenter: parent.verticalCenter
                                        text: toolCard.outcome ? toolCard.outcomeLabel(toolCard.outcome)
                                              : toolCard.reviewer + (toolCard.reviews.length > 1 ? " min " : " ") + toolCard.scoreLabel(toolCard.lowestScore)
                                        color: toolCard.outcome ? (toolCard.outcome === "not_flagged" ? "#126447" : toolCard.outcome === "flagged" ? "#9b1c1c" : "#805000")
                                               : toolCard.lowestScore < 0.30 ? "#9b1c1c" : toolCard.lowestScore < 0.70 ? "#805000" : "#126447"
                                        font.pixelSize: 13
                                        font.weight: Font.DemiBold
                                    }
                                    Text {
                                        text: toolCard.expanded ? "▴" : "▾"
                                        color: "#7b8795"
                                        font.pixelSize: 16
                                        anchors.verticalCenter: parent.verticalCenter
                                    }
                                }
                            }

                            Loader {
                                id: detailLoader
                                active: toolCard.expanded
                                asynchronous: true
                                visible: active
                                width: parent.width - 14
                                x: 7
                                height: item ? item.implicitHeight : 0
                                sourceComponent: Component {
                                    Rectangle {
                                        implicitHeight: toolDetailsColumn.implicitHeight + 18
                                        radius: 6
                                        color: "#dfe5ee"
                                        Column {
                                            id: toolDetailsColumn
                                            anchors.left: parent.left
                                            anchors.right: parent.right
                                            anchors.top: parent.top
                                            anchors.margins: 9
                                            spacing: 10
                                            Repeater {
                                                model: toolCard.reviews
                                                delegate: Text {
                                                    required property var modelData
                                                    width: toolDetailsColumn.width
                                                    textFormat: Text.PlainText
                                                    wrapMode: Text.Wrap
                                                    font.pixelSize: 13
                                                    color: modelData.safetyScore < 0.30 ? "#9b1c1c" : "#26313f"
                                                    readonly property string action: modelData.type === "script_fetch"
                                                        ? (modelData.redirect ? "Redirect · " : "GET · ") + modelData.host
                                                        : "Tool call"
                                                    text: action + " · " + (modelData.reviewer || "Luna") + " "
                                                          + (modelData.outcome ? toolCard.outcomeLabel(modelData.outcome) : toolCard.scoreLabel(modelData.safetyScore))
                                                          + (modelData.automatic ? " · Auto-approved" : " · Manual review")
                                                }
                                            }
                                            Column {
                                                visible: !modelData.isOutput
                                                width: parent.width
                                                spacing: 4
                                                Text {
                                                    width: parent.width
                                                    text: modelData.label + " arguments"
                                                    color: "#526070"
                                                    font.pixelSize: 12
                                                    font.weight: Font.DemiBold
                                                    elide: Text.ElideRight
                                                }
                                                SelectableTextEdit {
                                                    width: parent.width
                                                    text: modelData.arguments
                                                    textFormat: TextEdit.PlainText
                                                    wrapMode: TextEdit.Wrap
                                                    readOnly: true
                                                    selectByMouse: true
                                                    selectByKeyboard: true
                                                    color: "#26313f"
                                                    font.family: "Menlo"
                                                    font.pixelSize: 12
                                                }
                                            }
                                            Column {
                                                visible: modelData.hasOutput || modelData.isOutput
                                                width: parent.width
                                                spacing: 4
                                                Text {
                                                    width: parent.width
                                                    text: "Result"
                                                    color: "#526070"
                                                    font.pixelSize: 12
                                                    font.weight: Font.DemiBold
                                                    elide: Text.ElideRight
                                                }
                                                SelectableTextEdit {
                                                    width: parent.width
                                                    text: modelData.output
                                                    textFormat: TextEdit.PlainText
                                                    wrapMode: TextEdit.Wrap
                                                    readOnly: true
                                                    selectByMouse: true
                                                    selectByKeyboard: true
                                                    color: "#26313f"
                                                    font.family: "Menlo"
                                                    font.pixelSize: 12
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            Rectangle {
                id: approvalBox
                readonly property bool warning: !!root.approval && root.approval.status === "pending" && !!root.approval.highRisk
                readonly property bool reviewing: !!root.approval && root.approval.type === "tool_review"
                readonly property bool fetching: !!root.approval && root.approval.type === "script_fetch"
                visible: fetching || reviewing || (!!root.approval && root.approval.type === "open_web_page")
                width: parent.width
                implicitHeight: approvalColumn.implicitHeight + 20
                radius: 8
                color: warning ? "#ffeded" : "#fff4d8"
                border.color: warning ? "#c13636" : "#ead79c"

                Column {
                    id: approvalColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 10
                    spacing: 10

                    Text {
                        width: parent.width
                        textFormat: Text.PlainText
                        text: approvalBox.reviewing
                              ? (root.approval.status === "pending" ? "Allow " + root.approval.tool + "?"
                                                                    : root.approval.tool + " " + root.approval.status)
                              : (approvalBox.fetching ? "JavaScript fetch " : "Web Browser access ") + root.approval.status
                        color: "#4c3a00"
                        font.pixelSize: 15
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                    }

                    Text {
                        visible: !!root.approval.reviewUnavailable || root.approval.safetyScore !== undefined
                        width: parent.width
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        color: approvalBox.warning ? "#9b1c1c" : "#4c3a00"
                        font.weight: Font.DemiBold
                        font.pixelSize: 13
                        text: root.approval.reviewUnavailable ? (root.approval.reviewer || "Automatic") + " review unavailable. Check this action yourself."
                              : (approvalBox.warning ? "Potentially unsafe · " : "")
                                + (root.approval.reviewer || "Luna") + " safety score " + Math.floor(100 * (root.approval.safetyScore || 0)) + "%"
                    }

                    SelectableTextEdit {
                        width: parent.width
                        text: approvalBox.reviewing ? [root.approval.reason, root.approval.arguments].filter(Boolean).join("\n")
                                                    : root.approval.url || ""
                        textFormat: TextEdit.PlainText
                        wrapMode: TextEdit.Wrap
                        readOnly: true
                        selectByMouse: true
                        selectByKeyboard: true
                        color: "#2d260f"
                        font.pixelSize: 13
                    }

                    Flow {
                        width: parent.width
                        visible: approvalBox.reviewing && root.approval.status === "pending"
                        spacing: 8
                        Button {
                            text: root.approval.microsoftWrite ? "Confirm change" : "Yes"
                            onClicked: controller.resolveToolApproval(root.index, "yes")
                            background: Rectangle { radius: 14; color: "#ffffff"; border.color: "#e0cc8f" }
                        }
                        Button {
                            text: "No"
                            onClicked: controller.resolveToolApproval(root.index, "no")
                            background: Rectangle { radius: 14; color: "#ffffff"; border.color: "#e0cc8f" }
                        }
                        Button {
                            visible: controller.approvalMode !== "review" && !root.approval.manualOnly
                            text: "Yes, and approve for me"
                            onClicked: controller.resolveToolApproval(root.index, "review")
                            background: Rectangle { radius: 14; color: "#ffffff"; border.color: "#e0cc8f" }
                        }
                        Button {
                            visible: !!root.approval.trustTool
                            text: controller.approvalMode === "ask" ? "Trust tool and enable review" : "Trust tool for this session"
                            onClicked: controller.resolveToolApproval(root.index, "trust")
                            background: Rectangle { radius: 14; color: "#ffffff"; border.color: "#e0cc8f" }
                        }
                    }
                }
            }

            Column {
                width: parent.width
                spacing: 10
                Repeater {
                    model: root.displayBlocks(root.blocks, parent.spacing)
                    delegate: Loader {
                        width: parent.width
                        property real contentHeight: item ? item.implicitHeight : 0
                        height: contentHeight
                        sourceComponent: {
                            if (modelData.type === "heading")
                                return headingComponent
                            if (modelData.type === "code")
                                return codeComponent
                            if (modelData.type === "rule")
                                return ruleComponent
                            if (modelData.type === "list")
                                return listComponent
                            if (modelData.type === "table")
                                return tableComponent
                            if (modelData.type === "quote")
                                return quoteComponent
                            return paragraphComponent
                        }
                        property var block: modelData
                        onLoaded: item.block = block
                    }
                }
            }

            Text {
                visible: root.outputLimitReached
                width: parent.width
                text: qsTr("Response cut short. The model reached its output token limit.")
                wrapMode: Text.Wrap
                color: "#935000"
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }

            Row {
                spacing: 14
                visible: root.text.length > 0 && !root.streaming
                Button {
                    text: "Copy"
                    onClicked: controller.copyMessage(root.index)
                    contentItem: Text {
                        text: parent.text
                        color: "#666666"
                        font.pixelSize: 14
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle { radius: 14; color: "#f1f1f1" }
                }
                Button {
                    text: "Read"
                    onClicked: controller.readAloud(root.index)
                    contentItem: Text {
                        text: parent.text
                        color: "#666666"
                        font.pixelSize: 14
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle { radius: 14; color: "#f1f1f1" }
                }
                Button {
                    text: "Share"
                    onClicked: controller.shareMessage(root.index)
                    contentItem: Text {
                        text: parent.text
                        color: "#666666"
                        font.pixelSize: 14
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle { radius: 14; color: "#f1f1f1" }
                }
                Button {
                    text: "Fork"
                    onClicked: controller.forkConversation(root.index)
                    contentItem: Text {
                        text: parent.text
                        color: "#666666"
                        font.pixelSize: 14
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle { radius: 14; color: "#f1f1f1" }
                }
            }
        }
    }

    Component {
        id: paragraphComponent
        SelectableTextEdit {
            property var block
            width: parent.width
            text: block.html
            textFormat: TextEdit.RichText
            wrapMode: TextEdit.WordWrap
            readOnly: true
            selectByMouse: true
            selectByKeyboard: true
            color: "#111111"
            font.pixelSize: 21
            onLinkActivated: function(link) { root.openLink(link) }
        }
    }

    Component {
        id: headingComponent
        SelectableTextEdit {
            property var block
            width: parent.width
            text: block.html
            textFormat: TextEdit.RichText
            wrapMode: TextEdit.WordWrap
            readOnly: true
            selectByMouse: true
            selectByKeyboard: true
            color: "#111111"
            font.pixelSize: Math.max(20, 29 - block.level * 2)
            font.weight: Font.Bold
            onLinkActivated: function(link) { root.openLink(link) }
        }
    }

    Component {
        id: codeComponent
        Rectangle {
            property var block
            width: parent.width
            implicitHeight: codeText.implicitHeight + 24
            height: implicitHeight
            radius: 12
            color: "#f4f4f4"
            border.color: "#e5e5e5"
            clip: true
            SelectableTextEdit {
                id: codeText
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 12
                text: block.text
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.Wrap
                readOnly: true
                selectByMouse: true
                selectByKeyboard: true
                color: "#111111"
                font.family: "Menlo"
                font.pixelSize: 16
            }
        }
    }

    Component {
        id: ruleComponent
        Rectangle {
            property var block
            width: parent.width
            implicitHeight: 1
            height: implicitHeight
            color: "#dddddd"
        }
    }

    Component {
        id: quoteComponent
        Item {
            property var block
            width: parent.width
            implicitHeight: quoteText.implicitHeight
            Rectangle {
                x: 0
                width: 3
                height: quoteText.implicitHeight
                radius: 2
                color: "#dddddd"
            }
            SelectableTextEdit {
                id: quoteText
                x: 13
                width: parent.width - 13
                text: block.html
                textFormat: TextEdit.RichText
                wrapMode: TextEdit.WordWrap
                readOnly: true
                selectByMouse: true
                selectByKeyboard: true
                color: "#555555"
                font.pixelSize: 20
                onLinkActivated: function(link) { root.openLink(link) }
            }
        }
    }

    Component {
        id: listComponent
        Column {
            property var block
            width: parent.width
            spacing: 6
            function ordinal(row, level) {
                var count = 0
                for (var i = 0; i <= row; ++i) {
                    var item = block.items[i]
                    if (item && item.ordered && (item.level || 0) === (level || 0))
                        count += 1
                }
                return count
            }
            Repeater {
                model: block.items
                delegate: Row {
                    x: Math.min(48, (modelData.level || 0) * 22)
                    width: parent.width - x
                    spacing: 8
                    Text {
                        width: 24
                        text: modelData.ordered ? ordinal(index, modelData.level) + "." : "•"
                        color: "#111111"
                        font.pixelSize: 20
                        horizontalAlignment: Text.AlignRight
                    }
                    SelectableTextEdit {
                        width: parent.width - 32
                        text: modelData.html
                        textFormat: TextEdit.RichText
                        wrapMode: TextEdit.WordWrap
                        readOnly: true
                        selectByMouse: true
                        selectByKeyboard: true
                        color: "#111111"
                        font.pixelSize: 21
                        onLinkActivated: function(link) { root.openLink(link) }
                    }
                }
            }
        }
    }

    Component {
        id: tableComponent
        Rectangle {
            property var block
            width: parent.width
            implicitHeight: tableColumn.implicitHeight
            height: implicitHeight
            radius: 10
            border.color: "#e2e2e2"
            color: "#ffffff"
            clip: true

            Column {
                id: tableColumn
                width: parent.width

                Row {
                    width: parent.width
                    Repeater {
                        model: block.headers
                        delegate: Rectangle {
                            width: tableColumn.width / Math.max(1, block.headers.length)
                            height: Math.max(40, headerText.implicitHeight + 18)
                            color: "#f1f1f1"
                            border.color: "#e2e2e2"
                            SelectableTextEdit {
                                id: headerText
                                anchors.fill: parent
                                anchors.margins: 8
                                text: modelData.html
                                textFormat: TextEdit.RichText
                                wrapMode: TextEdit.WordWrap
                                readOnly: true
                                selectByMouse: true
                                selectByKeyboard: true
                                font.pixelSize: 15
                                font.weight: Font.Bold
                                color: "#111111"
                                onLinkActivated: function(link) { root.openLink(link) }
                            }
                        }
                    }
                }

                Repeater {
                    model: block.rows
                    delegate: Row {
                        width: tableColumn.width
                        property var rowData: modelData
                        Repeater {
                            model: rowData.cells
                            delegate: Rectangle {
                                width: tableColumn.width / Math.max(1, block.headers.length)
                                height: Math.max(38, cellText.implicitHeight + 16)
                                color: "#ffffff"
                                border.color: "#e9e9e9"
                                SelectableTextEdit {
                                    id: cellText
                                    anchors.fill: parent
                                    anchors.margins: 8
                                    text: modelData.html
                                    textFormat: TextEdit.RichText
                                    wrapMode: TextEdit.WordWrap
                                    readOnly: true
                                    selectByMouse: true
                                    selectByKeyboard: true
                                    font.pixelSize: 15
                                    color: "#111111"
                                    onLinkActivated: function(link) { root.openLink(link) }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
