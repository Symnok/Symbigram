// Symbigram - a Telegram client for Symbian Anna/Belle.
// Copyright (C) 2026 - GPL-3.0-or-later, see LICENSE.
//
// One conversation: the chat's avatar and presence in the header, messages oldest at the
// top (older pages on request), and the composer with an attach button. Long-press a bubble
// to copy, save an attachment, retry or delete. Tapping an image opens the viewer.
import QtQuick 1.1
import com.nokia.symbian 1.1
import com.nokia.extras 1.1

Page {
    id: page
    property variant chat: app.chat

    // A file staged for sending: the composer becomes its caption. Kept out of a dialog so the
    // text field's own copy/paste bubble is not hidden behind one.
    property string pendingFile: ""
    property bool pendingPhoto: true

    function pickFile(photo) {
        var p = app.pickAttachment(photo)
        if (p == "") return
        page.pendingFile = p
        page.pendingPhoto = photo
        composer.forceActiveFocus()
        composer.openSoftwareInputPanel()
    }

    // Send the composed text, or the staged file with the composer as its caption. Shared by the
    // Send button and the keyboard Enter key (E6/E7 etc.: Enter sends instead of a newline).
    function sendMessage() {
        if (chat.peerKey == "" || app.connection != "online") return
        list.followNew = true   // sending always brings us back to the newest message
        if (chat.isSecret && chat.secretState != 2) return
        if (page.pendingFile != "") {
            app.sendAttachment(page.pendingFile, page.pendingPhoto, composer.text)
            page.pendingFile = ""
            composer.text = ""
            return
        }
        if (composer.text.length == 0) return
        if (chat.editing) chat.commitEdit(composer.text)
        else chat.send(composer.text)
        composer.text = ""
    }

    tools: ToolBarLayout {
        ToolButton {
            iconSource: "toolbar-back"
            // Out of a comment thread, back goes to the post it belongs to rather than out of the
            // chat: one MessagesModel shows one chat at a time, so the channel is not still
            // sitting under this page waiting to be uncovered.
            onClicked: {
                if (chat.canReturn()) chat.returnFromComments()
                else { chat.close(); pageStack.pop() }
            }
        }
        ToolButton { iconSource: "toolbar-menu"; onClicked: menu.open() }
    }

    Menu {
        id: menu
        MenuLayout {
            // Jump back to the newest message (and resume following new arrivals).
            MenuItem { text: qsTr("Skip to bottom"); onClicked: list.scrollToEnd() }
            MenuItem { text: chat.hasOlder ? qsTr("Load older messages") : qsTr("Reload"); visible: !chat.isSecret; onClicked: chat.hasOlder ? chat.loadOlder() : reopen() }
            MenuItem { text: qsTr("Go to latest messages"); visible: chat.hasNewer; onClicked: chat.jumpToEnd() }
            MenuItem { text: chat.peerMuted ? qsTr("Unmute") : qsTr("Mute"); visible: !chat.isSecret; onClicked: chat.setMuted(!chat.peerMuted) }
            MenuItem { text: qsTr("Mark as read"); visible: !chat.isSecret; onClicked: chat.markRead() }
            MenuItem {
                // Saves the person in the phone's address book with t.me/<name> as the Web
                // Address, so they can be reopened from Contacts without a phone number.
                text: qsTr("Add to local contacts")
                visible: !chat.isSecret && !chat.peerIsGroup && chat.peerUsername != ""
                onClicked: window.openNewContact(chat.title, chat.peerUsername)
            }
            MenuItem {
                text: qsTr("Start secret chat")
                visible: !chat.isSecret && !chat.peerIsGroup && !chat.peerIsChannel && chat.peerKey != ""
                onClicked: app.startSecretChat(chat.peerKey)
            }
            MenuItem {
                text: qsTr("Verify encryption key")
                visible: chat.isSecret && chat.secretState == 2
                onClicked: { verifyDialog.hex = chat.secretKeyHex(); verifyDialog.open() }
            }
            MenuItem {
                text: qsTr("Self-destruct timer")
                visible: chat.isSecret && chat.secretState == 2
                onClicked: ttlDialog.open()
            }
            MenuItem {
                text: chat.peerIsChannel ? qsTr("Leave channel") : qsTr("Leave group")
                visible: chat.canLeave
                onClicked: leaveDialog.open()
            }
            MenuItem {
                text: qsTr("Delete secret chat")
                visible: chat.isSecret
                onClicked: discardDialog.open()
            }
        }
    }

    // Confirmed, not immediate: a private group cannot be rejoined without another invite,
    // and the menu item sits one row away from the ones that only mute or mark read.
    QueryDialog {
        id: leaveDialog
        titleText: chat.peerIsChannel ? qsTr("Leave channel") : qsTr("Leave group")
        message: chat.peerIsChannel
                 ? qsTr("Leave \"%1\"? You will stop receiving its posts and it leaves your chat list. You can rejoin it later if it is public.").arg(chat.title)
                 : qsTr("Leave \"%1\"? You will stop receiving its messages. Rejoining needs an invite link.").arg(chat.title)
        acceptButtonText: chat.peerIsChannel ? qsTr("Leave channel") : qsTr("Leave group")
        rejectButtonText: qsTr("Cancel")
        onAccepted: chat.leave()
    }

    function reopen() { var k = chat.peerKey; chat.close(); chat.open(k) }

    Connections {
        target: chat
        onMediaSaved: { savedDialog.path = path; savedDialog.open() }
        onForwarded: { forwardedBanner.text = qsTr("Forwarded to %1").arg(toTitle); forwardedBanner.open() }
    }

    InfoBanner { id: forwardedBanner; timeout: 3000 }

    // Pick a reaction. The icons are bundled images - the phone font has no emoji glyphs - but
    // the emoticon itself is what gets sent, so other clients see a normal reaction.
    CommonDialog {
        id: reactDialog
        property int row: -1
        titleText: qsTr("React")
        buttonTexts: [qsTr("Cancel")]
        content: Item {
            width: parent.width
            height: reactGrid.height + 2 * platformStyle.paddingMedium
            Grid {
                id: reactGrid
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.verticalCenter: parent.verticalCenter
                columns: 6
                spacing: platformStyle.paddingSmall
                Repeater {
                    model: chat.availableReactions()
                    delegate: Rectangle {
                        width: 48; height: 48; radius: 8
                        color: reactMouse.pressed ? "#3d5a80" : "transparent"
                        Image {
                            anchors.centerIn: parent
                            source: modelData.icon
                            width: 32; height: 32
                            smooth: true
                        }
                        MouseArea {
                            id: reactMouse
                            anchors.fill: parent
                            onClicked: { var e = modelData.emoticon; reactDialog.close(); chat.react(reactDialog.row, e) }
                        }
                    }
                }
            }
        }
    }

    // Pick a chat or person to forward the selected message to. Existing chats are matched locally
    // as you type; other people are searched on the server and appended. Tapping a row forwards.
    Timer { id: forwardSearchTimer; interval: 350; onTriggered: app.searchPeers(forwardSearch.text) }
    CommonDialog {
        id: forwardDialog
        property int row: -1
        titleText: qsTr("Forward to")
        buttonTexts: [qsTr("Cancel")]
        content: Item {
            width: parent.width
            height: 340
            Column {
                anchors.fill: parent
                spacing: platformStyle.paddingSmall
                TextField {
                    id: forwardSearch
                    width: parent.width
                    placeholderText: qsTr("search chats and people")
                    inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
                    onTextChanged: forwardSearchTimer.restart()
                }
                ListView {
                    id: forwardList
                    width: parent.width
                    height: parent.height - forwardSearch.height - platformStyle.paddingSmall
                    clip: true
                    model: app.peerSearchResults
                    delegate: Item {
                        width: forwardList.width
                        height: (typeof privateStyle != "undefined") ? privateStyle.menuItemHeight : 56
                        Rectangle { anchors.fill: parent; color: fwdMouse.pressed ? "#3d5a80" : "transparent" }
                        Column {
                            anchors { left: parent.left; leftMargin: platformStyle.paddingLarge; right: parent.right; rightMargin: platformStyle.paddingLarge; verticalCenter: parent.verticalCenter }
                            Label { width: parent.width; text: modelData.title; color: "white"; elide: Text.ElideRight }
                            Label {
                                width: parent.width
                                visible: !modelData.local
                                text: qsTr("not in your chats")
                                color: platformStyle.colorNormalMid
                                font.pixelSize: platformStyle.fontSizeSmall
                                elide: Text.ElideRight
                            }
                        }
                        MouseArea {
                            id: fwdMouse
                            anchors.fill: parent
                            onClicked: { var k = modelData.peerKey; forwardDialog.close(); chat.forwardTo(forwardDialog.row, k) }
                        }
                    }
                    ScrollDecorator { flickableItem: forwardList }
                }
            }
        }
    }

    QueryDialog {
        id: savedDialog
        property string path: ""
        titleText: qsTr("Saved")
        message: qsTr("File saved to: %1").arg(path)
        acceptButtonText: qsTr("OK")
    }

    QueryDialog {
        id: discardDialog
        titleText: qsTr("Delete secret chat")
        message: qsTr("End this secret chat? Its messages, which live only on this device, will be removed here.")
        acceptButtonText: qsTr("Delete")
        rejectButtonText: qsTr("Cancel")
        onAccepted: { chat.discardSecret(); chat.close(); pageStack.pop() }
    }

    SelectionDialog {
        id: ttlDialog
        property variant secsList: [0, 5, 30, 60, 3600, 86400, 604800]
        titleText: qsTr("Self-destruct timer")
        selectedIndex: -1
        model: [qsTr("Off"), qsTr("5 seconds"), qsTr("30 seconds"), qsTr("1 minute"), qsTr("1 hour"), qsTr("1 day"), qsTr("1 week")]
        onAccepted: if (selectedIndex >= 0) chat.setSecretTtl(secsList[selectedIndex])
    }

    CommonDialog {
        id: verifyDialog
        property string hex: ""
        titleText: qsTr("Encryption key")
        buttonTexts: [qsTr("Close")]
        content: Item {
            width: parent.width
            height: verifyCol.height + 2 * platformStyle.paddingLarge
            Column {
                id: verifyCol
                anchors { left: parent.left; right: parent.right; top: parent.top; margins: platformStyle.paddingLarge }
                spacing: platformStyle.paddingMedium
                Label {
                    width: parent.width
                    wrapMode: Text.Wrap
                    font.pixelSize: platformStyle.fontSizeSmall
                    color: platformStyle.colorNormalLight
                    text: qsTr("If this key matches on both phones, no one is intercepting the chat. Compare it with %1 in person or over a trusted channel.").arg(chat.title)
                }
                Label {
                    width: parent.width
                    wrapMode: Text.WrapAnywhere
                    font.family: "Courier"
                    font.pixelSize: platformStyle.fontSizeMedium
                    horizontalAlignment: Text.AlignHCenter
                    text: verifyDialog.hex
                }
            }
        }
    }

    Component { id: imagePickerPage; ImagePickerPage {} }
    Component { id: emojiPickerPage; EmojiPickerPage {} }

    // The picker hands back a SHORTCODE, not the emoji itself, and it goes in at the cursor: the
    // composer is drawn in the phone font, which has no emoji glyph, so a real character would
    // show as an empty box that says nothing about what was picked. MessagesModel turns it back
    // into a real emoji on the way out, so the recipient sees a normal one.
    function openEmojiPicker() {
        var picker = pageStack.push(emojiPickerPage)
        picker.picked.connect(function(code) {
            if (code == "") return
            var at = composer.cursorPosition
            var t = composer.text
            composer.text = t.substring(0, at) + code + t.substring(at)
            composer.cursorPosition = at + code.length
            composer.forceActiveFocus()
            composer.openSoftwareInputPanel()
        })
    }

    // Our own thumbnail grid, not the platform's Photos picker - that one froze or came up blank
    // on several phones (see imagepicker.h).
    function openImagePicker() {
        var picker = pageStack.push(imagePickerPage)
        picker.picked.connect(function(path) {
            if (path == "") return
            page.pendingFile = path
            page.pendingPhoto = true
            composer.forceActiveFocus()
            composer.openSoftwareInputPanel()
        })
    }

    // Every attach action starts from a timer rather than straight out of onClicked, so the menu
    // has finished closing first. The file dialog is modal and runs its own event loop, which is
    // not a good thing to enter from inside the still-open menu's signal handler.
    Timer {
        id: attachTimer
        interval: 50
        // 0 = our thumbnail grid, 1 = the file browser filtered to images, 2 = any file,
        // 3 = the emoji grid.
        property int mode: 0
        onTriggered: {
            if (mode == 0) page.openImagePicker()
            else if (mode == 3) page.openEmojiPicker()
            else page.pickFile(mode == 1)
        }
    }

    function startAttach(mode) {
        attachTimer.mode = mode
        attachTimer.start()
    }

    // Two ways to pick a picture on purpose: the thumbnail grid has to read and decode every
    // image it shows, which is slow on a big card, while the file browser is instant if you know
    // where the file is. Opinion among users is genuinely split, so both stay.
    Menu {
        id: attachMenu
        MenuLayout {
            MenuItem { text: qsTr("Image from Gallery (Slow)"); visible: !chat.isSecret; onClicked: page.startAttach(0) }
            MenuItem { text: qsTr("Image from File System"); visible: !chat.isSecret; onClicked: page.startAttach(1) }
            MenuItem { text: qsTr("File"); visible: !chat.isSecret; onClicked: page.startAttach(2) }
            MenuItem { text: qsTr("Emoji"); onClicked: page.startAttach(3) }
        }
    }

    ContextMenu {
        id: contextMenu
        property int row: -1
        property variant item
        MenuLayout {
            MenuItem {
                text: qsTr("Reply")
                visible: contextMenu.item ? (!contextMenu.item.pending && !contextMenu.item.service && !chat.isSecret && !chat.peerIsChannel) : false
                onClicked: { chat.startReply(contextMenu.row); composer.forceActiveFocus(); composer.openSoftwareInputPanel() }
            }
            MenuItem {
                text: qsTr("Forward")
                visible: contextMenu.item ? (!contextMenu.item.pending && !contextMenu.item.service && !chat.isSecret) : false
                onClicked: { forwardDialog.row = contextMenu.row; forwardSearch.text = ""; app.searchPeers(""); forwardDialog.open() }
            }
            MenuItem {
                text: qsTr("Edit")
                visible: contextMenu.row >= 0 ? chat.canEdit(contextMenu.row) : false
                onClicked: {
                    chat.startEdit(contextMenu.row)
                    composer.text = contextMenu.item.body
                    composer.forceActiveFocus()
                    composer.openSoftwareInputPanel()
                }
            }
            MenuItem {
                text: qsTr("Save to phone")
                visible: contextMenu.item ? (contextMenu.item.mediaKind != "" && contextMenu.item.mediaKind != "sticker") : false
                onClicked: chat.saveMedia(contextMenu.row)
            }
            MenuItem {
                text: qsTr("Open")
                visible: contextMenu.item ? (contextMenu.item.mediaState == "ready" && contextMenu.item.mediaKind != "photo") : false
                onClicked: chat.openMedia(contextMenu.row)
            }
            MenuItem {
                text: qsTr("React")
                visible: contextMenu.item ? (!contextMenu.item.pending && !contextMenu.item.service && !chat.isSecret) : false
                onClicked: { reactDialog.row = contextMenu.row; reactDialog.open() }
            }
            MenuItem {
                text: qsTr("Copy link")
                visible: contextMenu.row >= 0 ? chat.messageLink(contextMenu.row) != "" : false
                onClicked: app.copyText(chat.messageLink(contextMenu.row))
            }
            MenuItem {
                text: qsTr("Copy text")
                visible: contextMenu.item ? contextMenu.item.body != "" : false
                onClicked: app.copyText(contextMenu.item.body)
            }
            MenuItem {
                text: qsTr("Retry")
                visible: contextMenu.item ? contextMenu.item.failed : false
                onClicked: chat.retry(contextMenu.row)
            }
            MenuItem {
                text: qsTr("Delete for me")
                visible: contextMenu.item ? !contextMenu.item.pending : false
                onClicked: chat.deleteMessage(contextMenu.row, false)
            }
            MenuItem {
                text: qsTr("Delete for everyone")
                visible: contextMenu.row >= 0 ? chat.canDeleteForEveryone(contextMenu.row) : false
                onClicked: chat.deleteMessage(contextMenu.row, true)
            }
        }
    }

    // -- header --
    Rectangle {
        id: heading
        anchors { top: parent.top; left: parent.left; right: parent.right }
        height: platformStyle.graphicSizeMedium + 2 * platformStyle.paddingMedium
        color: "#1c2a3a"
        Rectangle { anchors { left: parent.left; right: parent.right; bottom: parent.bottom } height: 1; color: "#3d5a80" }
        Rectangle {
            id: avatar
            anchors { left: parent.left; leftMargin: platformStyle.paddingLarge; verticalCenter: parent.verticalCenter }
            width: platformStyle.graphicSizeMedium
            height: platformStyle.graphicSizeMedium
            radius: width / 2
            color: chat.color != "" ? chat.color : "#3d5a80"
            clip: true
            Label { anchors.centerIn: parent; text: chat.initials; color: "white"; font.bold: true; visible: headerAvatar.status != Image.Ready }
            Image {
                id: headerAvatar
                anchors.fill: parent
                source: chat.avatar
                sourceSize.width: avatar.width       // decode to the circle, not to the sent size
                sourceSize.height: avatar.height
                fillMode: Image.PreserveAspectCrop
                smooth: true
            }
        }
        Column {
            anchors { left: avatar.right; leftMargin: platformStyle.paddingLarge; right: parent.right; rightMargin: platformStyle.paddingLarge; verticalCenter: parent.verticalCenter }
            Row {
                width: parent.width
                spacing: platformStyle.paddingSmall
                Image {
                    source: "qrc:/images/lock.png"
                    visible: chat.isSecret
                    width: 16; height: 16; smooth: true
                    anchors.verticalCenter: parent.verticalCenter
                }
                Label {
                    width: parent.width - (chat.isSecret ? 16 + platformStyle.paddingSmall : 0)
                    text: chat.title; elide: Text.ElideRight; font.bold: true
                    color: chat.isSecret ? "#8fd18f" : "white"
                }
            }
            Label {
                width: parent.width
                font.pixelSize: platformStyle.fontSizeSmall
                text: app.connection == "online" ? chat.subtitle : (app.connection == "connecting" ? qsTr("connecting...") : qsTr("offline"))
                elide: Text.ElideRight
                color: chat.peerTyping || chat.subtitle == qsTr("online") ? "#8fd18f" : platformStyle.colorNormalMid
            }
        }
    }

    // -- secret-chat status / accept bar --
    Rectangle {
        id: secretBar
        anchors { top: heading.bottom; left: parent.left; right: parent.right }
        color: "#12321c"
        visible: chat.isSecret && chat.secretState != 2
        height: visible ? secretCol.height + 2 * platformStyle.paddingMedium : 0
        Rectangle { anchors { left: parent.left; right: parent.right; bottom: parent.bottom } height: 1; color: "#2f6b3f"; visible: secretBar.visible }
        Column {
            id: secretCol
            anchors { left: parent.left; right: parent.right; margins: platformStyle.paddingLarge; verticalCenter: parent.verticalCenter }
            spacing: platformStyle.paddingMedium
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                font.pixelSize: platformStyle.fontSizeSmall
                color: "#bfe6c6"
                text: chat.secretState == 1
                      ? qsTr("%1 wants to start an end-to-end encrypted chat.").arg(chat.title)
                      : qsTr("Waiting for the other side to come online and accept...")
            }
            Row {
                spacing: platformStyle.paddingLarge
                visible: chat.secretState == 1
                Button { text: qsTr("Accept"); onClicked: chat.acceptSecret() }
                Button { text: qsTr("Decline"); onClicked: { chat.discardSecret(); chat.close(); pageStack.pop() } }
            }
            Button {
                text: qsTr("Cancel request")
                visible: chat.secretState == 0
                onClicked: { chat.discardSecret(); chat.close(); pageStack.pop() }
            }
        }
    }

    // -- messages --
    ListView {
        id: list
        anchors { top: secretBar.bottom; left: parent.left; right: parent.right; bottom: replyBar.top }
        model: chat
        clip: true
        spacing: platformStyle.paddingSmall
        cacheBuffer: 800

        header: Item {
            width: list.width
            height: chat.hasOlder || chat.loading ? platformStyle.graphicSizeMedium + platformStyle.paddingLarge : 0
            Button {
                anchors.centerIn: parent
                visible: chat.hasOlder && !chat.loading
                text: qsTr("Older messages")
                onClicked: chat.loadOlder()
            }
            BusyIndicator {
                anchors.centerIn: parent
                running: chat.loading
                visible: running
            }
        }

        // The chat opens on its first unread message rather than at the end, so there is usually
        // history below as well as above. "Latest" is the way out for someone who does not want
        // to walk through a few hundred messages fifty at a time.
        footer: Item {
            width: list.width
            height: chat.hasNewer ? platformStyle.graphicSizeMedium + platformStyle.paddingLarge : 0
            Row {
                anchors.centerIn: parent
                spacing: platformStyle.paddingMedium
                visible: chat.hasNewer && !chat.loading
                Button { text: qsTr("Newer messages"); onClicked: chat.loadNewer() }
                Button { text: qsTr("Latest"); onClicked: chat.jumpToEnd() }
            }
        }

        delegate: MessageDelegate {
            width: list.width
            onPressAndHold: {
                contextMenu.row = index
                contextMenu.item = chat.get(index)
                contextMenu.open()
            }
            onOpenImage: viewer.show(path, row)
        }

        ScrollDecorator { flickableItem: list }

        // Only stay pinned to the newest message while the user is actually at the bottom.
        // Once they scroll up to read older messages, new ones are appended quietly instead of
        // yanking the view down - which matters most in busy groups and channels.
        property bool followNew: true
        onMovementEnded: followNew = atYEnd

        function scrollToEnd() {
            if (count > 0) positionViewAtEnd()
            followNew = true
        }
        Component.onCompleted: scrollToEnd()
    }

    Connections {
        target: chat
        onMessageAppended: if (list.followNew) list.scrollToEnd()
        onOlderPrepended: list.positionViewAtIndex(count, ListView.Beginning)
        // Tapped a reply quote and the message was already loaded: no page arrives, so
        // nothing else would move the view. Beginning, not Center, matches where a jumped
        // page lands, and puts everything said after the quoted message below it.
        onJumpToRow: {
            if (row >= 0 && row < list.count) {
                list.positionViewAtIndex(row, ListView.Beginning)
                list.followNew = false
            }
        }
        onChatChanged: { page.pendingFile = ""; list.scrollToEnd() }
        // First page in: jump to the first unread message, or the end when all is read. Landing on
        // an unread/linked message means the user reads from there, so do not follow new arrivals.
        onInitialLoaded: {
            if (firstUnreadRow >= 0 && firstUnreadRow < list.count) {
                list.positionViewAtIndex(firstUnreadRow, ListView.Beginning)
                list.followNew = false
            } else {
                list.scrollToEnd()
            }
        }
    }

    Label {
        anchors.centerIn: list
        width: parent.width - 2 * platformStyle.paddingLarge
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        color: platformStyle.colorNormalMid
        visible: list.count == 0 && !chat.loading
        text: chat.error != "" ? qsTr("Could not load the messages: %1").arg(chat.error) : qsTr("No messages yet.")
    }

    // -- staged-file bar (above the composer): shows the file whose caption you are typing --
    Item {
        id: attachmentBar
        property bool active: page.pendingFile != ""
        anchors { left: parent.left; right: parent.right; bottom: composerRow.top }
        height: active ? attachContent.height + 2 * platformStyle.paddingSmall : 0
        visible: active
        clip: true
        Rectangle { anchors.fill: parent; color: "#173021" }
        Rectangle { anchors { left: parent.left; top: parent.top; bottom: parent.bottom } width: 3; color: "#5ab943" }
        Row {
            id: attachContent
            anchors { left: parent.left; leftMargin: platformStyle.paddingLarge; right: cancelAttach.left; rightMargin: platformStyle.paddingSmall; verticalCenter: parent.verticalCenter }
            Column {
                width: parent.width
                Label { text: page.pendingPhoto ? qsTr("Image") : qsTr("File"); color: "#5ab943"; font.pixelSize: platformStyle.fontSizeSmall }
                Label { width: parent.width; text: page.pendingFile.split(/[\\/]/).pop(); color: "white"; font.pixelSize: platformStyle.fontSizeSmall; elide: Text.ElideMiddle }
            }
        }
        Button {
            id: cancelAttach
            anchors { right: parent.right; rightMargin: platformStyle.paddingSmall; verticalCenter: parent.verticalCenter }
            width: 56
            text: "X"
            onClicked: page.pendingFile = ""
        }
    }

    // -- reply / edit bar (above the composer, or the staged-file bar) --
    Item {
        id: replyBar
        property bool active: chat.replyToId > 0 || chat.editing
        anchors { left: parent.left; right: parent.right; bottom: attachmentBar.top }
        height: active ? replyContent.height + 2 * platformStyle.paddingSmall : 0
        visible: active
        clip: true
        Rectangle { anchors.fill: parent; color: "#1c2a3a" }
        Rectangle { anchors { left: parent.left; top: parent.top; bottom: parent.bottom } width: 3; color: "#5b8fd0" }
        Row {
            id: replyContent
            anchors { left: parent.left; leftMargin: platformStyle.paddingLarge; right: cancelReply.left; rightMargin: platformStyle.paddingSmall; verticalCenter: parent.verticalCenter }
            spacing: platformStyle.paddingSmall
            Column {
                width: parent.width
                Label { text: chat.editing ? qsTr("Editing message") : qsTr("Replying to"); color: "#5b8fd0"; font.pixelSize: platformStyle.fontSizeSmall }
                Label { width: parent.width; text: chat.editing ? qsTr("edit the text, then tap Save") : chat.replyToText; color: "white"; font.pixelSize: platformStyle.fontSizeSmall; elide: Text.ElideRight }
            }
        }
        Button {
            id: cancelReply
            anchors { right: parent.right; rightMargin: platformStyle.paddingSmall; verticalCenter: parent.verticalCenter }
            width: 56
            text: "X"    // ✕
            onClicked: { if (chat.editing) { chat.cancelEdit(); composer.text = "" } else chat.cancelReply() }
        }
    }

    // -- composer --
    Item {
        id: composerRow
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        // A public channel or group can be read before joining, so this row carries one of three
        // things: the Join button, the "admins only" note, or the composer.
        height: chat.canJoin ? joinButton.height + 2 * platformStyle.paddingMedium
              : chat.peerIsChannel ? channelNote.height + 2 * platformStyle.paddingMedium
              : composer.height + 2 * platformStyle.paddingSmall

        Button {
            id: joinButton
            visible: chat.canJoin
            anchors {
                left: parent.left; right: parent.right
                margins: platformStyle.paddingLarge
                verticalCenter: parent.verticalCenter
            }
            text: chat.peerIsChannel ? qsTr("Join channel") : qsTr("Join group")
            enabled: app.connection == "online"
            onClicked: chat.join()
        }
        Label {
            id: channelNote
            anchors.centerIn: parent
            visible: chat.peerIsChannel && !chat.canJoin
            color: platformStyle.colorNormalMid
            font.pixelSize: platformStyle.fontSizeSmall
            text: qsTr("channel - only its admins can post")
        }
        ToolButton {
            id: attachButton
            // Shown in a secret chat too, where the menu offers Emoji alone: attachments are not
            // supported there, but an emoji is just text and works like any other message.
            visible: !chat.peerIsChannel && !app.recording && !chat.canJoin
            anchors { left: parent.left; leftMargin: platformStyle.paddingSmall; verticalCenter: parent.verticalCenter }
            iconSource: "toolbar-add"
            enabled: app.connection == "online"
            onClicked: attachMenu.open()
        }
        TextArea {
            id: composer
            visible: !chat.peerIsChannel && !app.recording && !chat.canJoin
            // Most of what looks like empty space beside this field is padding INSIDE the
            // controls next to it - a ToolButton's box is close to twice the width of the glyph
            // it draws - plus the width the row reserves for "Send" even while the narrower
            // record circle stands in its place. The field now reaches halfway into the padding
            // on the left and takes back the reserved slack on the right: wider, without
            // crowding either icon or swallowing the whole row.
            //
            // The right edge stays anchored to sendButton even while that button is hidden, so
            // the field does not change width the moment the first character is typed.
            anchors {
                left: attachButton.visible ? attachButton.right : parent.left
                leftMargin: attachButton.visible ? -platformStyle.paddingMedium
                                                 : platformStyle.paddingSmall
                right: sendButton.left; rightMargin: platformStyle.paddingSmall / 2
                verticalCenter: parent.verticalCenter
            }
            placeholderText: page.pendingFile != "" ? qsTr("add a caption") : (chat.isSecret ? qsTr("encrypted message") : qsTr("message"))
            enabled: !chat.isSecret || chat.secretState == 2
            wrapMode: TextEdit.Wrap
            platformMaxImplicitHeight: 120
            onTextChanged: chat.composing(text)
            // Hardware Enter sends the message (E6/E7 etc.) rather than inserting a newline.
            Keys.onReturnPressed: { page.sendMessage(); event.accepted = true }
            Keys.onEnterPressed: { page.sendMessage(); event.accepted = true }
        }
        Button {
            id: sendButton
            visible: !chat.peerIsChannel && !app.recording && !chat.canJoin && (composer.text.length > 0 || page.pendingFile != "")
            anchors { right: parent.right; rightMargin: platformStyle.paddingSmall; verticalCenter: parent.verticalCenter }
            // A floor for the tap target, not a reservation: the 80 held the field back
            // by whatever "Send" did not need.
            width: Math.max(64, implicitWidth)
            text: chat.editing ? qsTr("Save") : qsTr("Send")
            enabled: (composer.text.length > 0 || page.pendingFile != "") && chat.peerKey != "" && app.connection == "online" && (!chat.isSecret || chat.secretState == 2)
            onClicked: page.sendMessage()
        }
        // a round record button when there is nothing typed and no file staged
        Rectangle {
            id: micButton
            visible: !chat.peerIsChannel && !chat.isSecret && !app.recording && !chat.canJoin && composer.text.length == 0 && page.pendingFile == ""
            // Centred on the Send button rather than on the screen edge: the two share
            // one slot, so the field keeps its width whichever of them is showing.
            anchors { horizontalCenter: sendButton.horizontalCenter; verticalCenter: parent.verticalCenter }
            width: 56; height: 56; radius: 28
            color: micMouse.pressed ? "#3d5a80" : "#2f4a66"
            enabled: app.connection == "online"
            opacity: enabled ? 1 : 0.4
            Rectangle { anchors.centerIn: parent; width: 16; height: 16; radius: 8; color: "#e04b4b" }
            MouseArea { id: micMouse; anchors.fill: parent; enabled: app.connection == "online"; onClicked: app.startRecording() }
        }
        // while recording: a pulsing dot, the elapsed time, cancel and send
        Item {
            id: recordingBar
            visible: app.recording
            anchors.fill: parent
            Rectangle {
                id: recDot
                anchors { left: parent.left; leftMargin: platformStyle.paddingLarge; verticalCenter: parent.verticalCenter }
                width: 16; height: 16; radius: 8; color: "#e04b4b"
                SequentialAnimation on opacity {
                    running: app.recording; loops: Animation.Infinite
                    NumberAnimation { to: 0.25; duration: 550 }
                    NumberAnimation { to: 1.0; duration: 550 }
                }
            }
            Label {
                anchors { left: recDot.right; leftMargin: platformStyle.paddingMedium; verticalCenter: parent.verticalCenter }
                text: page.recText
                color: "white"
                font.pixelSize: platformStyle.fontSizeLarge
            }
            Button {
                id: recSend
                anchors { right: parent.right; rightMargin: platformStyle.paddingSmall; verticalCenter: parent.verticalCenter }
                text: qsTr("Send")
                onClicked: app.stopRecording()
            }
            Button {
                anchors { right: recSend.left; rightMargin: platformStyle.paddingSmall; verticalCenter: parent.verticalCenter }
                text: qsTr("Cancel")
                onClicked: app.cancelRecording()
            }
        }
    }

    property string recText: "0:00"
    Timer {
        interval: 250; repeat: true; running: app.recording
        onTriggered: {
            var ms = app.recordingMs()
            var t = Math.floor(ms / 1000)
            page.recText = Math.floor(t / 60) + ":" + (t % 60 < 10 ? "0" : "") + (t % 60)
        }
    }

    // -- full-screen image viewer --
    // Opens fit-to-screen (the whole image visible). Double-tap toggles a zoom that can be panned;
    // a single tap zooms back out, or closes when already fit. The tap MouseArea lives INSIDE the
    // Flickable so the Flickable can take over drags for panning (a MouseArea on top would eat them).
    Rectangle {
        id: viewer
        anchors.fill: parent
        color: "black"
        visible: false
        z: 100
        property string path: ""
        property int row: -1
        property bool zoomed: false
        function show(p, r) { path = p; row = r; zoomed = false; visible = true }
        function hide() { visible = false; path = ""; zoomed = false }

        Flickable {
            id: viewerFlick
            anchors.fill: parent
            contentWidth: Math.max(width, viewerImage.width)
            contentHeight: Math.max(height, viewerImage.height)
            clip: true
            interactive: viewer.zoomed
            Image {
                id: viewerImage
                source: viewer.path
                // This opens the FULL-resolution file, so it is the one allocation in the app big
                // enough to bring the process down on its own: a 1280x1280 photo wants 6.5 MB in
                // a single contiguous block, which a long-running fragmented heap often cannot
                // give even with megabytes free. So the decode is bounded by the viewport rather
                // than by the file, and PreserveAspectFit does the fitting that the sourceSize
                // arithmetic here used to do by hand.
                //
                // Zoomed, that bound doubles: 2:1 against a 360-pixel-wide screen is as much
                // detail as panning can show, at a quarter of the memory. Changing sourceSize
                // re-decodes, which is why it is asynchronous - and why un-zooming hands the
                // larger buffer straight back.
                property real zf: viewer.zoomed ? 2 : 1
                sourceSize.width: Math.round(viewerFlick.width * zf)
                sourceSize.height: Math.round(viewerFlick.height * zf)
                width: viewerFlick.width * zf
                height: viewerFlick.height * zf
                x: Math.max(0, (viewerFlick.contentWidth - width) / 2)
                y: Math.max(0, (viewerFlick.contentHeight - height) / 2)
                fillMode: Image.PreserveAspectFit
                smooth: true
                asynchronous: true
            }
            MouseArea {
                anchors.fill: parent
                onClicked: viewerTap.restart()
                onDoubleClicked: { viewerTap.stop(); viewer.zoomed = !viewer.zoomed }
            }
        }
        // Distinguish a single tap from the first tap of a double-tap.
        Timer { id: viewerTap; interval: 250; onTriggered: { if (viewer.zoomed) viewer.zoomed = false; else viewer.hide() } }
        BusyIndicator { anchors.centerIn: parent; running: viewerImage.status == Image.Loading; visible: running }
        Row {
            anchors { bottom: parent.bottom; horizontalCenter: parent.horizontalCenter; bottomMargin: platformStyle.paddingLarge }
            spacing: platformStyle.paddingLarge
            Button {
                text: qsTr("Save")
                onClicked: if (viewer.row >= 0) chat.saveMedia(viewer.row)
            }
            Button { text: qsTr("Close"); onClicked: viewer.hide() }
        }
    }
}
