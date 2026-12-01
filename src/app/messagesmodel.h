// Symbigram - a Telegram client for Symbian Anna/Belle.
// Copyright (C) 2026 - GPL-3.0-or-later, see LICENSE.
//
// The open chat for QML: its history oldest-first (loaded from the server as the chat
// opens, older pages on request), sending with delivery and read marks, typing in both
// directions, and the peer's presence for the header.
#ifndef MESSAGESMODEL_H
#define MESSAGESMODEL_H

#include "tgtypes.h"

class MediaCache;
class VoicePlayer;

#include <QAbstractListModel>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTime>
#include <QVariantMap>

class TelegramSession;
class QTimer;

class MessagesModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(QString peerKey READ peerKey NOTIFY chatChanged)
    Q_PROPERTY(QString title READ title NOTIFY peerChanged)
    Q_PROPERTY(QString subtitle READ subtitle NOTIFY peerChanged)
    Q_PROPERTY(bool peerTyping READ peerTyping NOTIFY peerChanged)
    Q_PROPERTY(bool peerIsGroup READ peerIsGroup NOTIFY chatChanged)
    Q_PROPERTY(bool peerIsChannel READ peerIsChannel NOTIFY chatChanged)
    // A public channel or supergroup can be read before joining; this says the Join bar
    // belongs at the bottom of the page instead of the composer.
    Q_PROPERTY(bool canJoin READ canJoin NOTIFY peerChanged)
    // The other direction: a group or channel we are a member of can be left.
    Q_PROPERTY(bool canLeave READ canLeave NOTIFY peerChanged)
    Q_PROPERTY(bool peerMuted READ peerMuted NOTIFY peerChanged)
    Q_PROPERTY(QString initials READ initials NOTIFY peerChanged)
    Q_PROPERTY(QString peerUsername READ peerUsername NOTIFY peerChanged)
    Q_PROPERTY(QString color READ color NOTIFY chatChanged)
    Q_PROPERTY(QString avatar READ avatar NOTIFY peerChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(bool hasOlder READ hasOlder NOTIFY loadingChanged)
    Q_PROPERTY(bool hasNewer READ hasNewer NOTIFY loadingChanged)
    Q_PROPERTY(QString error READ error NOTIFY loadingChanged)
    Q_PROPERTY(bool isSecret READ isSecret NOTIFY chatChanged)
    Q_PROPERTY(int secretState READ secretState NOTIFY peerChanged)      // 0 by-me, 1 to-me, 2 ready
    Q_PROPERTY(int secretTtl READ secretTtl NOTIFY peerChanged)
    Q_PROPERTY(int replyToId READ replyToId NOTIFY replyChanged)         // message being replied to (0 = none)
    Q_PROPERTY(QString replyToText READ replyToText NOTIFY replyChanged) // preview for the reply bar
    Q_PROPERTY(bool editing READ editing NOTIFY editChanged)             // an own message is being edited
    Q_PROPERTY(int audioRow READ audioRow NOTIFY audioChanged)           // row buffering for the player (-1 = none)
    Q_PROPERTY(int audioBuffer READ audioBuffer NOTIFY audioChanged)     // percent buffered before hand-off
public:
    enum Roles {
        MsgIdRole = Qt::UserRole + 1,
        BodyRole,
        NoteRole,
        OutRole,
        SenderRole,
        TimeTextRole,
        DateTextRole,
        ShowDateRole,
        PendingRole,
        FailedRole,
        ReadRole,
        ServiceRole,
        ForwardedRole,
        ForwardedKeyRole,   // the original sender as a peer key, when it is addressable
        ReplyRole,
        EditedRole,
        MediaKindRole,      // "", "photo", "video", "voice", "audio", "sticker", "gif", "document"
        MediaThumbRole,     // file:// url of a thumbnail/image to show, or ""
        MediaStateRole,     // "none", "idle", "loading", "ready", "failed"
        MediaProgressRole,  // 0..100
        MediaInfoRole,      // "1.2 MB", "0:12", "video 0:30" - the caption line for non-photos
        MediaWidthRole,
        MediaHeightRole,
        LocalPathRole,      // the full downloaded file, once it exists
        SecretBurnRole,     // true if this message self-destructs
        SecretRemainingRole,// seconds left before it self-destructs (-1 = none)
        VoicePlayingRole,   // true while this voice message is playing
        PreviewLoadedRole,  // photo: the inline image (not just the blurred placeholder) is loaded
        ReactionsRole,      // [{ emoticon, icon, count, chosen }] for the reaction chips
        BodyHtmlRole,       // the body as rich text, with every tappable target already anchored
        LinkCountRole,      // how many of them there are
        LinkTargetsRole,    // those targets as plain URLs, in order
        HasEmojiRole,       // the body holds emoji artwork, so it needs RichText
        CommentCountRole,   // channel post with comments open: how many (-1 = not one)
        ReplyToIdRole       // the message this one replies to (0 = none), to jump to it
    };

    MessagesModel(TelegramSession *session, MediaCache *media, QObject *parent = 0);

    int rowCount(const QModelIndex &parent = QModelIndex()) const;
    QVariant data(const QModelIndex &index, int role) const;

    QString peerKey() const { return m_secretId ? (QLatin1String("secret:") + QString::number(m_secretId)) : (m_peer.isNull() ? QString() : m_peer.key()); }
    bool isSecret() const { return m_secretId != 0; }
    int secretState() const;
    int secretTtl() const;
    TgPeer peer() const { return m_peer; }
    QString title() const;
    QString subtitle() const;
    bool peerTyping() const;
    bool peerIsGroup() const { return m_peer.isGroup(); }
    bool peerIsChannel() const;
    bool canJoin() const;
    bool canLeave() const;
    bool peerMuted() const;
    QString initials() const;
    QString peerUsername() const;   // public @name, or "" when there is none
    QString color() const;
    QString avatar() const;
    bool loading() const { return m_loading; }
    bool hasOlder() const { return m_hasOlder; }
    /// True when the loaded window stops short of the newest message - the normal state after
    /// opening a chat on its unread boundary.
    bool hasNewer() const { return m_hasNewer; }
    QString error() const { return m_error; }

    Q_INVOKABLE void open(const QString &peerKey);
    /// Opens the chat on a particular message (a t.me link): the history page is fetched centred
    /// on it and the view jumps straight there.
    Q_INVOKABLE void openAt(const QString &peerKey, int msgId);
    /// A t.me link to this message, or "" when the chat has no public form (1:1 chats, basic
    /// groups and secret chats have none).
    Q_INVOKABLE QString messageLink(int row) const;
    /// Adds our reaction to this message, or takes it back when it is the one already chosen.
    Q_INVOKABLE void react(int row, const QString &emoticon);
    /// The reactions we ship artwork for: [{ emoticon, icon }].
    Q_INVOKABLE QVariantList availableReactions() const;
    /// Symbigram's own scratch files that are forced to live in a PUBLIC folder, because the
    /// media-player and installer processes cannot read our private cage: the per-track hand-off
    /// copies in ".audio", the recording buffer and the voice WAV. These are ours, so the cache
    /// figure counts them and clearing the cache removes them. Files the user saved or opened
    /// ("Save to phone", "Open") sit in the same folder under their real names and are NEVER
    /// touched - only these fixed, app-made names are.
    /// The message body as rich text: HTML-escaped, with anchors around plain URLs, @mentions
    /// and - the reason this lives in C++ rather than QML - the hidden links carried as message
    /// entities. Entity offsets index the ORIGINAL text, so escaping first (as the QML version
    /// did) shifts every one of them; this does both in a single pass. `targets` receives each
    /// anchor's URL in order. Public so it can be tested directly.
    /// The message text as it should be shown: emoji removed (this phone has no glyphs for
    /// them) and the extra blank lines that removal leaves behind collapsed. `outLinks` receives
    /// the hidden-link entities with their offsets moved to match - they index the ORIGINAL text,
    /// so anything that shortens it must carry them along or the anchors land on the wrong words.
    static QString cleanBody(const QString &text, const QList<TgTextLink> &links,
                             QList<TgTextLink> *outLinks, bool keepEmoji = false);

    static QString buildBodyHtml(const QString &text, const QList<TgTextLink> &links,
                                 QStringList *targets, int emojiPixelSize = 0);

    static qint64 scratchBytes(const QString &chosenFolder);
    static qint64 clearScratch(const QString &chosenFolder);
    /// Opens one topic of a forum supergroup: its messages (via getReplies) with sending routed
    /// into the topic. topicTitle is shown in the header; the group name becomes the subtitle.
    Q_INVOKABLE void openTopic(const QString &peerKey, int topicId, const QString &topicTitle);
    /// Opens the comment thread of the channel post in this row. The thread lives in the
    /// linked discussion group, whose identity the channel's own history does not carry, so
    /// this asks the server first and the view changes only once the answer arrives.
    Q_INVOKABLE void openComments(int row);
    /// True while a comment thread is open over a post we can go back to. The chat's back
    /// button returns to the post instead of leaving the chat, which is the only way back:
    /// one MessagesModel shows one chat, so the post is not still sitting on the page stack.
    Q_INVOKABLE bool canReturn() const { return !m_returnPeerKey.isEmpty(); }
    Q_INVOKABLE void returnFromComments();
    Q_INVOKABLE void close();
    Q_INVOKABLE void send(const QString &text);
    /// Compose a reply to the message in this row; cancelReply() clears the target.
    Q_INVOKABLE void startReply(int row);
    Q_INVOKABLE void cancelReply();
    int replyToId() const { return m_replyToId; }
    QString replyToText() const;
    /// Editing one of our own messages: startEdit prefills, commitEdit sends the change.
    Q_INVOKABLE bool canEdit(int row) const;
    Q_INVOKABLE void startEdit(int row);
    Q_INVOKABLE void cancelEdit();
    Q_INVOKABLE void commitEdit(const QString &text);
    bool editing() const { return m_editId != 0; }
    Q_INVOKABLE void retry(int row);
    Q_INVOKABLE void loadOlder();
    /// The next page forward, towards the newest message. The counterpart of loadOlder, needed
    /// because the chat no longer always opens at the end.
    Q_INVOKABLE void loadNewer();
    /// Throws the loaded window away and reloads the newest page. The way out of a chat opened
    /// on its unread boundary, and what sending a message does first - a sent message has to be
    /// visible, and it can only be appended once the end is actually loaded.
    Q_INVOKABLE void jumpToEnd();
    /// Shows the message with this id: scrolls to it when it is already loaded, otherwise
    /// fetches a page around it. Stays in the chat, topic or comment thread it is called
    /// from - this is what tapping a reply quote does, and the quote always points inside
    /// the same conversation.
    Q_INVOKABLE void jumpToMessage(int msgId);
    Q_INVOKABLE void markRead();
    Q_INVOKABLE QVariantMap get(int row) const;
    /// Called by the composer as the text changes: drives the typing notification.
    Q_INVOKABLE void composing(const QString &text);
    Q_INVOKABLE void setMuted(bool muted);
    Q_INVOKABLE void join();
    Q_INVOKABLE void leave();
    /// Secret chats: accept an incoming request, close/discard, change TTL, and the
    /// key fingerprint (SHA-256 of the shared key) as spaced hex for the verify screen.
    Q_INVOKABLE void acceptSecret();
    Q_INVOKABLE void discardSecret();
    Q_INVOKABLE void setSecretTtl(int seconds);
    Q_INVOKABLE QString secretKeyHex() const;
    Q_INVOKABLE void deleteMessage(int row, bool forEveryone);
    /// Forwards the message in this row to another chat (peerKey). Secret chats are not allowed.
    Q_INVOKABLE void forwardTo(int row, const QString &toPeerKey);
    /// Loads the inline preview (the "show" size) of a photo row that has not been fetched yet -
    /// used when Image Preview is set to Thumbnail (photos then load on tap, not automatically).
    Q_INVOKABLE void loadPreview(int row);
    /// Image Preview setting: true = fetch and show photo previews automatically (Full), false =
    /// show only the blurred placeholder until tapped (Thumbnail). Does not affect Save/Open.
    /// 0 = Thumbnail (the blurred placeholder that rides along with the message, no fetch),
    /// 1 = Full (fetch the shown size up front), 2 = None (nothing at all until tapped).
    void setPreviewMode(int mode) { m_previewMode = mode; }

    /// Enable emojis: 0 Off, 1 private (1:1) chats only, 2 everywhere. Changing either of these
    /// invalidates every cached body, which is what m_bodyGen is for.
    void setEmojiMode(int mode);
    /// The size to draw emoji at, following the font-size setting.
    void setEmojiPixelSize(int px);
    /// True when emoji are drawn in THIS chat: everywhere, or a 1:1 chat when so configured.
    /// A group, supergroup or channel is not a private chat; a secret chat is.
    bool emojiShown() const;
    /// Photos: fetch the size to save and copy it out. Documents/video/etc.: fetch the
    /// whole file. Drives MediaStateRole/MediaProgressRole for the row.
    Q_INVOKABLE void downloadMedia(int row);
    /// Copies the (downloaded) attachment to a user-visible folder; notice() reports where.
    Q_INVOKABLE void saveMedia(int row);
    /// Opens the downloaded attachment with the phone's handler for its type.
    Q_INVOKABLE void openMedia(int row);
    /// Play or pause a voice message (downloads it first if needed).
    Q_INVOKABLE void playVoice(int row);
    /// Play an MP3/M4A in the phone's Media Player, starting it while the file is still
    /// downloading (streams to a public file, hands off once enough is buffered).
    Q_INVOKABLE void streamAudio(int row);
    int audioRow() const { return m_audioRow; }
    int audioBuffer() const { return m_audioBuffer; }
    Q_INVOKABLE bool canDeleteForEveryone(int row) const;
    /// Uploads and sends a staged file as the current chat's next message, with the reply bar's
    /// target and the open topic, and adds the optimistic row for it.
    void sendAttachment(const QString &path, bool asPhoto, const QString &caption);
    /// The pending reply target, cleared as it is handed over - so the bar closes exactly when
    /// the message that uses it is on its way, and nothing else can claim the same reply.
    int takeReplyTo();
    int topicId() const { return m_topicId; }
    /// AppController sets this to the user-chosen drive folder; empty = platform default.
    void setDownloadFolder(const QString &dir) { m_downloadFolder = dir; }
    /// Whether a saved PHOTO goes into the phone's Images folder, where the Gallery shows
    /// it, instead of the Symbigram folder beside saved documents. Off by default.
    void setSaveToGallery(bool on) { m_saveToGallery = on; }

signals:
    void chatChanged();
    void peerChanged();
    void countChanged();
    void loadingChanged();
    void messageAppended();
    void olderPrepended(int count);
    void newerAppended(int count);
    void sendFailed(const QString &error);
    /// Scroll to this row: the message asked for was already in the loaded window, so no
    /// page had to be fetched and initialLoaded will not fire.
    void jumpToRow(int row);
    void mediaSaved(const QString &path);   // a file was copied out; path is where
    void replyChanged();
    void editChanged();
    void audioChanged();
    void initialLoaded(int firstUnreadRow);  // the first page is in; jump here (-1 = go to the end)
    void forwarded(const QString &toTitle);  // a message was forwarded to this chat

private slots:
    void onCommentsReady(const TgPeer &channel, int msgId, const TgPeer &group, int rootId);
    void onAudioStreamProgress(int jobId, qint64 received, qint64 total);
    void onAudioStreamFinished(int jobId, const QString &path);
    void onAudioStreamFailed(int jobId, const QString &error);
    void onHistoryLoaded(const TgPeer &peer, const QList<TgMessage> &messages, int offsetId, bool more);
    void onHistoryFailed(const TgPeer &peer, const QString &error);
    void onMessageReceived(const TgMessage &m);
    void onMessageEdited(const TgMessage &m);
    void onMessagesDeleted(const TgPeer &peer, const QList<int> &ids);
    void onMessageSent(const TgPeer &peer, qint64 randomId, const TgMessage &message);
    void onMessageFailed(const TgPeer &peer, qint64 randomId, const QString &error);
    void onTyping(const TgPeer &peer, qint64 userId);
    void onTypingIdle();
    void onPeerTypingIdle();
    void onPeerChanged(const TgPeer &peer);
    void onReadOutbox(const TgPeer &peer, int maxId);
    void onSecretMessage(int id, qint64 randomId, const QString &text, int date, bool out, int ttl);
    void onSecretExpired(int id, qint64 randomId);
    void onBurnTick();
    void onSecretChatsChanged();
    void onReactionsChanged(const TgPeer &peer, int msgId, const QList<TgReaction> &reactions);
    void onMediaReady(const QString &key, const QString &path);
    void onMediaFailed(const QString &key, const QString &error);
    void onMediaProgress(const QString &key, int percent);
    void onVoiceStopped();

private:
    struct Row
    {
        Row() : randomId(0), pending(false), failed(false), mediaLoading(false), mediaFailed(false), showLoaded(false), progress(0), ttl(0), expiresAt(0), bodyValid(false), bodyGen(-1), bodyHasEmoji(false) {}
        TgMessage m;
        qint64 randomId;      // outgoing: for matching the send result
        bool pending;
        bool failed;
        bool showLoaded;      // the real inline photo (not just the stripped blur) is in thumbPath
        QString thumbPath;    // a small image to show (stripped preview, then the fetched size)
        QString fullPath;     // the whole file, once downloaded
        QString awaitKey;     // the cache key this row is currently waiting on
        bool mediaLoading;
        bool mediaFailed;
        int progress;
        int ttl;              // secret self-destruct seconds (0 = none)
        int expiresAt;        // unix time it self-destructs (0 = not started)

        // The rendered body, kept so it is built once per message instead of once per binding.
        // The delegate reads bodyHtml, linkCount and linkTargets, and QML re-evaluates those on
        // every dataChanged - so each of them used to re-run cleanBody AND buildBodyHtml, three
        // regex passes and four vector allocations per message, every time. A slower phone
        // (Nokia 700) froze on a chat full of links where a faster one (808) coped.
        //
        // Keyed on the text it was built from: a row's message is reassigned in a dozen places
        // and none of them has to remember to invalidate this.
        mutable bool bodyValid;
        mutable int bodyGen;          // the model's m_bodyGen when this was built
        mutable bool bodyHasEmoji;    // the html carries <img> artwork, so it needs RichText
        mutable QString bodySrc;
        mutable QString bodyPlain;
        mutable QString bodyHtml;
        mutable QStringList bodyTargets;
    };

    /// Throws away every cached rendered body, after a setting that changes how they look.
    void retireBodies();

    /// Fills a row's rendered-body cache if it is missing or stale.
    void ensureBody(const Row &r) const;
    /// The id of the newest message in the loaded window, 0 when it holds none yet. Rows that
    /// are still being sent have no id, so this is not simply the last row.
    int newestLoadedId() const;
    /// Recomputes hasNewer from the dialog's newest message id.
    void updateHasNewer();
    void prepareMedia(Row &r);
    void openSecret(int id);
    void startVoice(int row);
    bool anyBurning() const;   // any visible message counting down?
    /// The user-visible folder saved files go to (drive-aware on Symbian).
    static QString downloadDir();
    /// Copies a downloaded attachment out to a public, real-named file (external apps - e.g. the
    /// built-in audio player - can't read the app's private cache). unique=true never overwrites
    /// (adds " (n)"); unique=false reuses an identical existing copy. Returns the path, or empty.
    QString exportToPublic(int row, bool unique);
    QString saveFolderFor(int row) const;
    static QString sanitizeName(const QString &name);
    int rowByKey(const QString &key) const;
    static QString mediaKindName(TgMedia::Kind k);
    QString mediaInfoText(const TgMedia &m) const;
    int rowById(int id) const;
    int rowByRandomId(qint64 randomId) const;
    QString replySnippet(int msgId) const;   // "Name: text" preview of the replied-to message
    void sendRow(int row);
    static QString timeText(int unixTime, bool withDate = false);
    static QString dateText(int unixTime);
    QString lastSeenText(const TgPeerInfo &info) const;

    TelegramSession *m_session;
    MediaCache *m_media;
    VoicePlayer *m_voice;
    int m_voiceRow;        // the row currently playing, or -1
    int m_pendingPlayRow;  // a voice row to play as soon as its download finishes
    int m_pendingSaveRow;  // a photo row to save once its full-size download finishes
    int m_audioRow;        // row being streamed to the media player, or -1
    int m_audioBuffer;     // percent buffered before the hand-off
    int m_audioJobId;      // the streaming download job
    bool m_audioOpened;    // the media player has already been launched for it
    qint64 m_audioHeadStart;   // bytes to buffer before hand-off (whole file for M4A: moov-at-end)
    QString m_audioPublicPath;
    QString audioStreamPath(const TgMedia &m) const;   // public file the media player can read
    TgPeer m_peer;
    int m_secretId;
    QString m_downloadFolder;   // where "Save" copies files (chosen in Settings)          // non-zero when the open chat is a secret (end-to-end) chat
    QList<Row> m_rows;
    bool m_loading;
    bool m_hasOlder;
    bool m_hasNewer;                        // the window stops short of the newest message
    bool m_pendingNewer;                    // the page in flight is a forward one (append, not prepend)
    QString m_error;
    int m_readOutboxMaxId;
    QTimer *m_typingTimer;
    QTimer *m_peerTypingTimer;
    QTimer *m_burnTimer;                    // ticks the self-destruct countdowns while a secret chat is open
    bool m_typingSent;
    QTime m_typingSentAt;
    qint64 m_peerTypingUser;
    int m_replyToId;                        // message id the composer will reply to (0 = none)
    int m_editId;                           // message id being edited (0 = not editing)
    bool m_initialLoad;                     // the next history page is the first one of this chat
    int m_jumpToId;                         // message to position at once that page arrives (0 = none)
    bool m_saveToGallery;                   // saved photos go to the Images folder
    int m_topicId;                          // forum topic being viewed (0 = whole chat / not a forum)
    QString m_returnPeerKey;                // the channel to go back to from a comment thread
    int m_returnMsgId;                      // and the post in it
    QString m_topicTitle;                   // the open topic's title (header)
    int m_previewMode;                      // Image preview: 0 Thumbnail, 1 Full, 2 None
    int m_emojiMode;                        // Enable emojis: 0 Off, 1 private only, 2 everywhere
    int m_emojiPixelSize;                   // how big to draw them, from the font-size setting
    int m_bodyGen;                          // bumped to retire every cached body at once
    int m_openInboxMax;                     // readInboxMaxId captured when the chat opened (for unread)
    int m_openUnread;                       // unreadCount captured when the chat opened
};

#endif // MESSAGESMODEL_H
