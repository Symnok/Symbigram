// Symbigram - a Telegram client for Symbian Anna/Belle.
// Copyright (C) 2026 - GPL-3.0-or-later, see LICENSE.
//
// One message: date separator, sender (in groups), forwarded/reply lines, the attachment
// (a photo shown inline, or a file row with a download/save control) and/or text, time and
// delivery marks. Outgoing on the right, incoming on the left, service messages centred - in
// every language, including the right-to-left ones (see LayoutMirroring below).
import QtQuick 1.1
import com.nokia.symbian 1.1

Item {
    id: root
    // main.qml mirrors the whole UI for a right-to-left language, and that is right for toolbars,
    // menus and the composer - but NOT for the message bubbles. Which side a bubble sits on means
    // "mine" or "theirs", not which way the script runs, so mirroring it swaps the two: a Persian
    // user sees everyone else's messages on the right and their own on the left. Telegram itself
    // keeps incoming left / outgoing right in Persian, Arabic and Hebrew. Turning mirroring off
    // here also keeps the inner layout (sender line, time row, the AlignLeft pins below) exactly
    // as it is in English - one flag instead of a direction test on every anchor in this file.
    LayoutMirroring.enabled: false
    LayoutMirroring.childrenInherit: true
    signal pressAndHold
    // tapping a ready image opens the viewer; a file row's button downloads / saves / opens
    signal openImage(string path, int row)

    property int maxBubbleWidth: width * 0.82
    // Settings > Font size. 1.0 is "Small", the original message text size.
    property real fontScale: app.fontScale
    // Reactions are bundled artwork: the phone font cannot draw emoji at all.
    property variant reactionList: model.reactions
    property int msgIndex: index
    property real reactionIconSize: 18 * fontScale
    // "29s" under a minute, "M:SS" above; blank when no self-destruct timer.
    // The first URL in the text (for tapping), with a scheme added for www. links.
    // Tappable targets, the body as rich text and the count all come from the model now
    // (MessagesModel::buildBodyHtml). They used to be built here, but a hidden link - one carried
    // as a message entity, where the visible words are not the URL - cannot be found by scanning
    // the text, and the entity offsets index the unescaped original, so escaping first moved them.

    function burnText(s) {
        if (s < 0) return ""
        if (s < 60) return s + "s"
        var m = Math.floor(s / 60), ss = s % 60
        return m + ":" + (ss < 10 ? "0" + ss : ss)
    }
    // GIFs (animated MPEG4 and real .gif files) are not shown on the phone: we just flag them.
    property bool isGif: model.mediaKind == "gif"
    property bool isPhoto: model.mediaKind == "photo" || model.mediaKind == "sticker"
    property bool hasFileRow: model.mediaKind != "" && !isPhoto && !isGif

    height: column.height + platformStyle.paddingSmall

    Column {
        id: column
        anchors { left: parent.left; right: parent.right }
        spacing: platformStyle.paddingSmall

        Item {
            width: parent.width
            height: model.showDate ? dateLabel.height + platformStyle.paddingMedium : 0
            visible: model.showDate
            Label {
                id: dateLabel
                anchors.centerIn: parent
                text: model.dateText
                font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale)
                color: platformStyle.colorNormalMid
            }
        }

        Label {
            width: parent.width - 4 * platformStyle.paddingLarge
            anchors.horizontalCenter: parent.horizontalCenter
            visible: model.service
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale)
            color: platformStyle.colorNormalMid
            text: (model.sender != "" ? model.sender + " " : "") + model.note
        }

        Rectangle {
            id: bubble
            visible: !model.service
            function w(item) { return item.visible ? item.paintedWidth : 0 }
            function wReply() { return replyBlock.visible ? replyLabel.paintedWidth + platformStyle.paddingSmall : 0 }
            property real textWidth: Math.max(w(bodyLabel), Math.max(w(senderLabel), Math.max(w(fwdLabel), wReply())))
            property real innerWidth: Math.max(Math.max(Math.max(textWidth, timeRow.width),
                                               Math.max(reactionsRow.width, commentsRow.width)),
                                               isPhoto && photo.shownWidth > 0 ? photo.shownWidth : (hasFileRow ? fileRow.width : 0))
            width: Math.min(maxBubbleWidth, innerWidth + 2 * platformStyle.paddingMedium)
            height: inner.height + timeRow.height + 2 * platformStyle.paddingMedium + platformStyle.paddingSmall
            radius: 8
            color: model.failed ? "#6b2b2b" : (model.out ? "#1f5e8a" : "#3a3a3a")
            opacity: model.pending ? 0.6 : 1
            anchors { right: model.out ? parent.right : undefined; left: model.out ? undefined : parent.left; margins: platformStyle.paddingMedium }

            MouseArea {
                anchors.fill: parent
                onPressAndHold: root.pressAndHold()
                onClicked: {
                    if (!isPhoto) return
                    if (model.mediaState == "ready") {
                        // Full-resolution size is downloaded - open it.
                        root.openImage(model.localPath, index)
                    } else if (!model.previewLoaded) {
                        // Thumbnail preview mode: the photo is still the blurred placeholder.
                        // First tap just loads the inline preview (no full download).
                        chat.loadPreview(index)
                    } else {
                        // Preview is loaded: open it instantly, and fetch the full size in the
                        // background (so it opens full-res next time and "Save" saves the full image).
                        if (model.mediaThumb != "") root.openImage(model.mediaThumb, index)
                        if (model.mediaState == "idle") chat.downloadMedia(index)
                    }
                }
            }

            Column {
                id: inner
                anchors { left: parent.left; top: parent.top; margins: platformStyle.paddingMedium }
                width: maxBubbleWidth - 2 * platformStyle.paddingMedium
                spacing: 3

                Label {
                    id: senderLabel
                    visible: model.sender != ""
                    text: model.sender
                    font.bold: true
                    font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale)
                    color: "#8fd1ff"
                    width: parent.width
                    horizontalAlignment: Text.AlignLeft
                    elide: Text.ElideRight
                }
                Label {
                    id: fwdLabel
                    visible: model.forwarded != ""
                    text: qsTr("Forwarded from %1").arg(model.forwarded)
                    font.italic: true
                    font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale)
                    // Shown in the link colour when the original sender can actually be opened.
                    // Someone who forwards with their account hidden gives only a name, and then
                    // there is nothing to tap.
                    color: model.forwardedKey != "" ? "#8fd1ff" : "#b8d8f0"
                    width: parent.width
                    horizontalAlignment: Text.AlignLeft
                    elide: Text.ElideRight

                    MouseArea {
                        anchors.fill: parent
                        enabled: model.forwardedKey != ""
                        onClicked: app.openPeer(model.forwardedKey)
                        // The bubble's own long-press menu must still work through this.
                        onPressAndHold: root.pressAndHold()
                    }
                }
                // The quoted message. Tapping it goes to the message itself - a Label alone let
                // the tap fall through to the bubble's MouseArea, which only ever cared about
                // photos, so the quote looked tappable and was not.
                Item {
                    id: replyBlock
                    visible: model.reply != ""
                    width: parent.width
                    height: visible ? replyLabel.height : 0
                    Rectangle {
                        // A quote bar, so it reads as a thing you can touch rather than a prefix.
                        anchors { left: parent.left; top: parent.top; bottom: parent.bottom }
                        width: 2
                        color: "#8ec6ff"
                        opacity: replyTap.pressed ? 1.0 : 0.6
                    }
                    Label {
                        id: replyLabel
                        text: model.reply
                        font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale)
                        color: replyTap.pressed ? "#ffffff" : "#b8d8f0"
                        anchors { left: parent.left; leftMargin: platformStyle.paddingSmall; right: parent.right }
                        horizontalAlignment: Text.AlignLeft
                        elide: Text.ElideRight
                    }
                    MouseArea {
                        id: replyTap
                        anchors.fill: parent
                        // A reply whose target id never arrived (an old update form) has nothing
                        // to jump to; leave the tap to the bubble rather than swallow it.
                        enabled: model.replyToId !== undefined && model.replyToId > 0
                        onClicked: chat.jumpToMessage(model.replyToId)
                        onPressAndHold: root.pressAndHold()
                    }
                }

                // -- a photo / sticker shown inline --
                Item {
                    id: photo
                    visible: isPhoto
                    property real maxW: maxBubbleWidth - 2 * platformStyle.paddingMedium
                    property real ar: (model.mediaWidth > 0 && model.mediaHeight > 0) ? (model.mediaHeight / model.mediaWidth) : 0.75
                    // Telegram's inline placeholder thumbnail can be only a couple of dozen pixels
                    // wide. Sizing the block to that collapsed it to a stamp and left the
                    // "Tap to load" chip hanging off both sides, clipped by the screen edge - so
                    // there is a floor as well as a ceiling.
                    property real minW: Math.min(maxW, 140)
                    // The block is sized from the dimensions the MESSAGE carries, never from the
                    // decoded image. Two reasons: the image on screen may still be the stripped
                    // placeholder, whose size says nothing about the photo; and sourceSize below
                    // caps the decode, so reading it back would only return that cap.
                    property real naturalWidth: model.mediaWidth > 0
                                              ? Math.min(maxW, model.mediaWidth, 260)
                                              : Math.min(maxW, 200)
                    property real shownWidth: Math.max(minW, naturalWidth)
                    width: shownWidth
                    height: shownWidth * ar
                    Rectangle { anchors.fill: parent; radius: 6; color: "#20000000"; visible: image.status != Image.Ready }
                    Image {
                        id: image
                        anchors.fill: parent
                        source: model.mediaThumb
                        // Decode at the size it is DRAWN, not the size it was sent. The inline
                        // size can be 400 pixels across - 640 KB decoded - to be painted into a
                        // 260-pixel bubble, and a scrolled channel keeps a dozen of those alive
                        // at once. Capping the decode here is most of the saving on this screen.
                        sourceSize.width: Math.round(photo.shownWidth)
                        sourceSize.height: Math.round(photo.height)
                        fillMode: Image.PreserveAspectCrop
                        clip: true
                        smooth: true
                        asynchronous: true
                    }
                    BusyIndicator {
                        anchors.centerIn: parent
                        running: model.mediaState == "loading" && image.status != Image.Ready
                        visible: running
                    }
                    // a "tap to load" chip while only the blurred placeholder is shown (Thumbnail mode)
                    Rectangle {
                        id: tapChip
                        anchors.centerIn: parent
                        visible: isPhoto && !model.previewLoaded && model.mediaState != "loading" && model.mediaState != "failed"
                        // Never wider than the block it sits on, so it cannot spill outside the
                        // bubble - at the largest font setting the text alone can exceed it.
                        width: Math.min(photo.width - platformStyle.paddingSmall,
                                        tapHint.implicitWidth + 2 * platformStyle.paddingMedium)
                        height: tapHint.implicitHeight + platformStyle.paddingSmall
                        radius: height / 2
                        color: "#99000000"
                        Label {
                            id: tapHint
                            anchors.centerIn: parent
                            width: Math.min(implicitWidth, tapChip.width - 2 * platformStyle.paddingMedium)
                            elide: Text.ElideRight
                            text: qsTr("Tap to load")
                            color: "white"
                            font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale)
                        }
                    }
                    Label {
                        anchors.centerIn: parent
                        visible: model.mediaState == "failed"
                        width: Math.min(implicitWidth, photo.width - platformStyle.paddingSmall)
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignHCenter
                        text: qsTr("Failed - tap to retry")
                        color: "#ff9b9b"
                        font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale)
                    }
                }

                // -- a file / video / voice row --
                Row {
                    id: fileRow
                    visible: hasFileRow
                    spacing: platformStyle.paddingMedium
                    Rectangle {
                        width: platformStyle.graphicSizeMedium
                        height: platformStyle.graphicSizeMedium
                        radius: 6
                        color: "#5a86b0"
                        anchors.verticalCenter: parent.verticalCenter
                        Label {
                            anchors.centerIn: parent
                            color: "white"
                            font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale)
                            text: model.mediaKind == "voice"
                                ? (model.voicePlaying ? "■" : "▶")
                                : (model.mediaKind == "audio"
                                   ? (chat.audioRow == index ? chat.audioBuffer + "%" : "▶")
                                   : (model.mediaState == "ready" ? "O"
                                   : (model.mediaState == "loading" ? model.mediaProgress + "%"
                                   : (model.mediaKind == "video" ? "▶" : "↓"))))
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: {
                                if (model.mediaKind == "voice") chat.playVoice(index)
                                else if (model.mediaKind == "audio") chat.streamAudio(index)
                                else if (model.mediaState == "ready") chat.openMedia(index)
                                else if (model.mediaState != "loading") chat.downloadMedia(index)
                            }
                        }
                    }
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        Label {
                            text: model.mediaKind == "voice" ? qsTr("Voice message")
                                : (model.mediaKind == "video" ? qsTr("Video") : model.mediaInfo)
                            color: "white"
                            font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale)
                            width: maxBubbleWidth - 2 * platformStyle.paddingMedium - platformStyle.graphicSizeMedium - platformStyle.paddingMedium
                            elide: Text.ElideMiddle
                        }
                        Label {
                            text: model.mediaKind == "voice"
                                ? (model.voicePlaying ? qsTr("playing... tap to stop")
                                   : (model.mediaState == "loading" ? qsTr("loading %1%").arg(model.mediaProgress) : qsTr("tap to play")))
                                : (model.mediaKind == "audio"
                                   ? (chat.audioRow == index ? qsTr("buffering %1%... opening player").arg(chat.audioBuffer) : qsTr("tap to play in player"))
                                   : (model.mediaState == "ready" ? qsTr("tap to open") : (model.mediaState == "loading" ? qsTr("downloading %1%").arg(model.mediaProgress) : (model.mediaKind == "video" ? model.mediaInfo : qsTr("tap to download")))))
                            color: "#c0d4e6"
                            font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale) * 0.85
                        }
                    }
                }

                // -- an animated GIF: not played on the phone, shown as an "unsupported" placeholder --
                Row {
                    id: gifRow
                    visible: isGif
                    spacing: platformStyle.paddingMedium
                    Rectangle {
                        width: platformStyle.graphicSizeMedium
                        height: platformStyle.graphicSizeMedium
                        radius: 6
                        color: "#6a6a6a"
                        anchors.verticalCenter: parent.verticalCenter
                        Label { anchors.centerIn: parent; text: "GIF"; color: "white"; font.bold: true; font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale) * 0.9 }
                    }
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        Label {
                            text: qsTr("GIF file")
                            color: "white"
                            font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale)
                            width: maxBubbleWidth - 2 * platformStyle.paddingMedium - platformStyle.graphicSizeMedium - platformStyle.paddingMedium
                            elide: Text.ElideRight
                        }
                        Label {
                            text: qsTr("not supported")
                            color: "#c0d4e6"
                            font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale) * 0.85
                        }
                    }
                }

                Label {
                    id: bodyLabel
                    width: parent.width
                    text: model.bodyHtml
                    visible: model.body != ""
                    wrapMode: Text.Wrap
                    font.pixelSize: platformStyle.fontSizeMedium * root.fontScale
                    // The label spans the max bubble width while the bubble shrinks to the painted
                    // text; Qt would auto-align RTL (Persian/Arabic/Hebrew) text to the far right of
                    // that full width - outside the shrunken bubble, so it looks empty. Pin it left
                    // so short RTL text stays inside the bubble (LTR is unchanged).
                    horizontalAlignment: Text.AlignLeft
                    color: "white"
                    // Qt 4.7 only hit-tests links (onLinkActivated) for RichText - StyledText is the
                    // faster path but knows nothing about anchors. So a message with SEVERAL links is
                    // laid out as RichText and Qt reports exactly which one was tapped; the common
                    // 0/1-link case keeps the cheap StyledText path.
                    // RichText whenever there is anything to tap: Qt 4.7 only hit-tests anchors
                    // in RichText, and with hidden links even a single-link message needs it.
                    // RichText is also the only format that lays out the <img> tags emoji are
                    // drawn with - StyledText drops them without a word, which showed a message
                    // made only of emoji as an empty bubble.
                    textFormat: (model.linkCount > 0 || model.hasEmoji) ? Text.RichText : Text.StyledText
                    // t.me/<name> opens that chat in Symbigram; anything else goes to the browser.
                    onLinkActivated: if (!app.openInternalLink(link)) Qt.openUrlExternally(link)
                    // Only for a message with nothing tappable: it exists so a long press on the
                    // text still reaches the context menu. With links present the tap must go to
                    // the Text itself, so Qt can say which anchor was hit.
                    MouseArea {
                        anchors.fill: parent
                        enabled: model.linkCount == 0
                        onPressAndHold: root.pressAndHold()
                    }
                }
                Label {
                    id: noteLabel
                    width: parent.width
                    visible: model.body == "" && !isPhoto && !hasFileRow && model.note != ""
                    text: "[" + model.note + "]"
                    horizontalAlignment: Text.AlignLeft
                    wrapMode: Text.Wrap
                    font.italic: true
                    color: "#d0d0d0"
                }

                // -- reactions: tap one to add it, tap your own again to take it back --
                Row {
                    id: reactionsRow
                    spacing: platformStyle.paddingSmall
                    visible: root.reactionList !== undefined && root.reactionList.length > 0
                    height: visible ? childrenRect.height : 0
                    Repeater {
                        model: root.reactionList
                        delegate: Rectangle {
                            width: chipRow.width + 12
                            height: chipRow.height + 6
                            radius: height / 2
                            color: modelData.chosen ? "#2f6ba8" : "#33000000"
                            Row {
                                id: chipRow
                                anchors.centerIn: parent
                                spacing: 3
                                Image {
                                    source: modelData.icon
                                    width: root.reactionIconSize
                                    height: root.reactionIconSize
                                    smooth: true
                                    anchors.verticalCenter: parent.verticalCenter
                                }
                                Label {
                                    text: modelData.count
                                    font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale) * 0.85
                                    color: "white"
                                    anchors.verticalCenter: parent.verticalCenter
                                }
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: chat.react(root.msgIndex, modelData.emoticon)
                                onPressAndHold: root.pressAndHold()
                            }
                        }
                    }
                }

                // -- comments: a channel post whose discussion group is open --
                //
                // Shown at 0 as well, because "no comments yet" is still an invitation: the row
                // is the ONLY way into the thread, the discussion group usually not being in the
                // chat list at all. Tapping asks the server where the thread lives, so there is a
                // short pause before the view changes.
                Item {
                    id: commentsRow
                    visible: model.commentCount !== undefined && model.commentCount >= 0
                    width: visible ? commentsInner.width + 2 * platformStyle.paddingMedium : 0
                    height: visible ? commentsInner.height + 2 * platformStyle.paddingSmall : 0

                    // No divider line above it: this row is only as wide as its own text, so a
                    // line anchored to it would stop short of the bubble edge, and one anchored to
                    // the bubble would be a binding loop - the bubble sizes itself from this row.
                    Row {
                        id: commentsInner
                        anchors { left: parent.left; verticalCenter: parent.verticalCenter }
                        spacing: platformStyle.paddingSmall
                        Label {
                            // Spelled out rather than qsTr("%n comment(s)"): with no translation
                            // loaded %n keeps the literal "(s)", and "3 comment(s)" is not text to
                            // put in front of a user.
                            text: model.commentCount <= 0 ? qsTr("Leave a comment")
                                  : (model.commentCount == 1 ? qsTr("1 comment")
                                                             : qsTr("%1 comments").arg(model.commentCount))
                            font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale)
                            font.bold: true
                            color: "#8ec6ff"
                            anchors.verticalCenter: parent.verticalCenter
                        }
                        Label {
                            // ">" from the font: the phone has no chevron glyph to borrow.
                            text: ">"
                            font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale)
                            color: "#8ec6ff"
                            anchors.verticalCenter: parent.verticalCenter
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        enabled: commentsRow.visible
                        onClicked: chat.openComments(root.msgIndex)
                        onPressAndHold: root.pressAndHold()
                    }
                }
            }

            Row {
                id: timeRow
                anchors { right: parent.right; bottom: parent.bottom; margins: platformStyle.paddingSmall }
                spacing: platformStyle.paddingSmall
                Rectangle {
                    // a small "burning" dot next to the self-destruct countdown
                    visible: model.secretBurn === true && model.secretRemaining >= 0
                    width: 8; height: 8; radius: 4
                    color: "#ffb14e"
                    anchors.verticalCenter: parent.verticalCenter
                }
                Label {
                    visible: model.secretBurn === true && model.secretRemaining >= 0
                    text: root.burnText(model.secretRemaining)
                    font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale) * 0.85
                    font.bold: true
                    color: "#ffb14e"
                }
                Label {
                    text: (model.edited ? qsTr("edited") + ", " : "") + model.timeText
                    font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale) * 0.85
                    color: "#c0c0c0"
                }
                // Delivery state. Drawn from bundled artwork: the check glyph (U+2713) is not in
                // the phone font, so as text it came out as an empty box.
                Label {
                    visible: model.out && (model.failed || model.pending)
                    text: model.failed ? "!" : "..."
                    font.pixelSize: (platformStyle.fontSizeSmall * root.fontScale) * 0.85
                    color: model.failed ? "#ff9b9b" : "#c0c0c0"
                }
                Image {
                    // one white tick = sent, two green ticks = read (all Telegram reports)
                    visible: model.out && !model.failed && !model.pending
                    source: model.read ? "qrc:/images/tick_read.png" : "qrc:/images/tick_sent.png"
                    height: (platformStyle.fontSizeSmall * root.fontScale) * 0.9
                    width: height * 1.5
                    smooth: true
                    anchors.verticalCenter: parent.verticalCenter
                }
            }
        }
    }
}
