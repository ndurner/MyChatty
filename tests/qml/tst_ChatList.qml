import QtQuick
import QtTest
import "../../src/app/qml"

TestCase {
    name: "ChatList"
    when: windowShown
    width: 430
    height: 600
    visible: true

    QtObject {
        id: chat
        property ListModel messages: ListModel {}
        signal userMessageSubmitted(int row)
        signal toolApprovalRequested(int row)
    }

    ChatList {
        id: view
        width: parent.width
        height: 600
        controller: chat
        cacheBuffer: 0

        // Fixed pixel sizes keep the layout checks independent of platform fonts.
        delegate: Item {
            required property int pixels
            width: view.width
            height: pixels
        }
    }

    function layout() {
        view.forceLayout()
        wait(0) // Allow the deferred submission and footer updates to run.
        view.forceLayout()
    }

    function init() {
        view.height = 600
        for (let i = 0; i < 30; ++i)
            chat.messages.append({ pixels: 60 + (i % 5) * 20 })
        layout()
        view.positionViewAtIndex(chat.messages.count - 1, ListView.End)
        layout()
        view.positionViewAtEnd()
        layout()
        verify(view.atYEnd)
    }

    function cleanup() {
        chat.messages.clear()
        layout()
        compare(view.footerItem.height, 0)
    }

    function submit(promptHeight = 70) {
        const row = chat.messages.count
        chat.messages.append({ pixels: promptHeight })
        chat.userMessageSubmitted(row)
        chat.messages.append({ pixels: 40 })
        layout()
        return row
    }

    function growReply(pixels) {
        chat.messages.setProperty(chat.messages.count - 1, "pixels", pixels)
        layout()
    }

    function verifyContext(row) {
        const prompt = view.itemAtIndex(row)
        const reply = view.itemAtIndex(row + 1)
        verify(prompt.y > view.contentY + view.height / 2)
        verify(reply.y + reply.height < view.contentY + view.height)
        verify(view.atYEnd)
    }

    function test_atEnd() {
        const row = submit()
        verifyContext(row)
        const y = view.contentY
        growReply(100)
        compare(view.contentY, y)
        verify(view.atYEnd)

        const next = submit()
        verifyContext(next)
        const nextY = view.contentY
        growReply(1200)
        compare(view.contentY, nextY)
        compare(view.footerItem.height, 0)
        verify(!view.atYEnd)
    }

    function test_readingHistory() {
        view.positionViewAtIndex(12, ListView.Beginning)
        layout()
        const y = view.contentY
        submit()
        compare(view.contentY, y)
        growReply(1000)
        compare(view.contentY, y)
        chat.messages.append({ pixels: 100 })
        chat.toolApprovalRequested(chat.messages.count - 1)
        layout()
        compare(view.contentY, y)
    }

    function test_scrollDuringReply() {
        submit()
        const bottom = view.contentY
        mouseWheel(view, 100, 100, 0, 120)
        tryVerify(() => view.contentY < bottom)
        tryCompare(view, "moving", false)
        const y = view.contentY
        growReply(180)
        compare(view.contentY, y)
        submit()
        compare(view.contentY, y)
        growReply(1200)
        compare(view.contentY, y)
    }

    function test_continuingAfterLayoutAdjustment() {
        chat.messages.clear()
        layout()
        view.height = 560
        for (let i = 0; i < 3; ++i) {
            submit(80)
            growReply(92)
        }
        // A small position correction during layout is not a scroll gesture.
        view.contentY -= 2
        layout()
        verify(!view.atYEnd)
        verify(view.footerItem.y <= view.contentY + view.height)
        const fourth = submit()
        growReply(92)
        verifyContext(fourth)
    }

    function test_longPrompt() {
        const row = submit(1400)
        const reply = view.itemAtIndex(row + 1)
        verify(reply.y > view.contentY && reply.y + reply.height < view.contentY + view.height)
        verify(view.atYEnd)
    }

    function test_shortConversation() {
        chat.messages.clear()
        layout()
        submit()
        verify(view.atYEnd)
        const y = view.contentY
        submit()
        compare(view.contentY, y)
        compare(view.itemAtIndex(0).y, view.contentY)
    }

    function test_firstOverflowAfterShortReplies() {
        chat.messages.clear()
        layout()
        for (let i = 0; i < 3; ++i) {
            // Text layout can finish after the initial insertion.
            const row = submit(18)
            chat.messages.setProperty(row, "pixels", 80)
            layout()
            growReply(92)
        }
        verify(view.footerItem.y <= view.contentY + view.height)
        const fourth = submit()
        verifyContext(fourth)
    }

    function test_delayedPromptLayout() {
        const row = submit(18)
        chat.messages.setProperty(row, "pixels", 230)
        layout()
        const reply = view.itemAtIndex(row + 1)
        verify(reply && reply.y + reply.height < view.contentY + view.height)
    }

    function test_growingComposer() {
        view.height = 430
        layout()
        const row = submit()
        view.height = 600
        layout()
        verifyContext(row)
    }
}
