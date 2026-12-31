import QtQuick

ListView {
    id: chatList
    required property var controller
    signal editRequested(int row, string text)

    clip: true
    spacing: 4
    flickableDirection: Flickable.VerticalFlick
    cacheBuffer: Math.max(0, Math.round(height * 1.5))
    model: controller.messages
    delegate: ChatBubble {
        controller: chatList.controller
        onEditRequested: function(row, text) {
            chatList.editRequested(row, text)
        }
    }

    property bool wasAtEnd: false
    property bool followingTurn: false
    property int turnRow: -1
    property real previousHeight: 0

    // Clearing the composer and laying out a reply can both change contentY.
    // Only a scroll gesture should cancel following an active conversation.
    onMovementStarted: followingTurn = false

    footer: Item {
        width: chatList.width
        onYChanged: Qt.callLater(chatList.updateSpace)
    }

    onHeightChanged: {
        // A growing composer can cover the end without the reader scrolling.
        const keepEnd = previousHeight > 0 && count > 0 && footerItem
                        && contentY + previousHeight >= footerItem.y + footerItem.height - 1
        previousHeight = height
        updateSpace()
        if (keepEnd)
            positionViewAtEnd()
    }

    onTurnRowChanged: {
        followingTurn = false
        if (turnRow < 0)
            footerItem.height = 0
    }

    // Measure the laid-out turn, since contentHeight estimates uncached history.
    // Keep the last measurement while the reader is away from this turn.
    function updateSpace() {
        if (turnRow < 0 || !footerItem)
            return
        const start = itemAtIndex(turnRow)
        if (!start) {
            if (itemAtIndex(count - 1))
                footerItem.height = 0
            return
        }
        // Reserve just a few lines below the prompt, keeping history in view.
        const replySpace = Math.min(160, Math.round(height * 0.3))
        const replyHeight = footerItem.y - (start.y + start.height + spacing)
        footerItem.height = Math.max(0, replySpace - replyHeight)
        // Text and attachments may acquire their final size after insertion.
        // Correct for that layout only while the reply fits the reserved space.
        if (followingTurn && footerItem.height > 0 && !atYEnd)
            positionViewAtEnd()
    }

    Connections {
        target: chatList.model

        function onRowsAboutToBeInserted() {
            chatList.wasAtEnd = chatList.count === 0 || chatList.atYEnd || chatList.followingTurn
        }

        function onModelReset() {
            chatList.turnRow = -1
        }

        function onRowsRemoved(parent, first, last) {
            if (first <= chatList.turnRow)
                chatList.turnRow = -1
        }
    }

    Connections {
        target: chatList.controller

        function onUserMessageSubmitted(row) {
            if (!chatList.wasAtEnd)
                return
            chatList.turnRow = row
            chatList.followingTurn = true
            Qt.callLater(function() {
                if (!chatList.followingTurn || chatList.turnRow !== row)
                    return
                chatList.forceLayout()
                // Materialize the last delegates before measuring, then align
                // the viewport with the newly extended end.
                chatList.positionViewAtEnd()
                chatList.updateSpace()
                chatList.positionViewAtEnd()
            })
        }

        function onToolApprovalRequested(row) {
            if (!chatList.wasAtEnd)
                return
            Qt.callLater(function() {
                chatList.forceLayout()
                chatList.positionViewAtIndex(row, ListView.Contain)
            })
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
            const maximum = Math.max(minimum, chatList.footerItem.y
                                     + chatList.footerItem.height - chatList.height)
            chatList.contentY = Math.max(minimum,
                                         Math.min(maximum, startContentY - fingerDelta))
        }

        onActiveChanged: {
            if (active) {
                chatList.followingTurn = false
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
