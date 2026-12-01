// Symbigram - a Telegram client for Symbian Anna/Belle.
// Copyright (C) 2026 - GPL-3.0-or-later, see LICENSE.
#include "messagesmodel.h"

#include "savepaths.h"
#include "emojitext.h"

#include "textsafety.h"

#include <QRegExp>
#include "chatsmodel.h"
#include "mediacache.h"
#include "voiceplayer.h"
#include "telegramsession.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTime>
#include <QTimer>
#include <QUrl>
#include <QVector>

namespace
{
    const int HistoryPage = 30;

    // Opening a chat with unread messages fetches a window around the unread boundary instead of
    // the newest page: UnreadContext messages of already-read context above the mark, so the
    // first new message has something to sit under, and UnreadForward new ones below it. Without
    // this the jump-to-unread below can only find a boundary that happens to fall inside the
    // newest HistoryPage, so a chat with more unread than that silently opens at the end.
    const int UnreadContext = 10;
    const int UnreadForward = 50;
    const int TypingIdleMs = 5000;
    const int PeerTypingMs = 6000;
    int now() { return int(QDateTime::currentDateTime().toTime_t()); }

    // The phone font has no emoji glyphs, so reactions are drawn from bundled artwork. The
    // emoticon itself still travels over the wire, so other clients see a normal emoji.
    struct ReactionDef { const char *utf8; const char *icon; };
    const ReactionDef kReactions[] = {
        { "\xF0\x9F\x91\x8D", "qrc:/images/r_like.png" },
        { "\xF0\x9F\x91\x8E", "qrc:/images/r_dislike.png" },
        { "\xE2\x9D\xA4", "qrc:/images/r_heart.png" },
        { "\xF0\x9F\x94\xA5", "qrc:/images/r_fire.png" },
        { "\xF0\x9F\xA5\xB0", "qrc:/images/r_hearts.png" },
        { "\xF0\x9F\x91\x8F", "qrc:/images/r_clap.png" },
        { "\xF0\x9F\x98\x81", "qrc:/images/r_grin.png" },
        { "\xF0\x9F\xA4\x94", "qrc:/images/r_think.png" },
        { "\xF0\x9F\xA4\xAF", "qrc:/images/r_mindblown.png" },
        { "\xF0\x9F\x98\xB1", "qrc:/images/r_scream.png" },
        { "\xF0\x9F\x98\xA2", "qrc:/images/r_cry.png" },
        { "\xF0\x9F\x8E\x89", "qrc:/images/r_party.png" },
        { "\xF0\x9F\x99\x8F", "qrc:/images/r_pray.png" },
        { "\xF0\x9F\x91\x8C", "qrc:/images/r_ok.png" },
        { "\xF0\x9F\x98\x8D", "qrc:/images/r_hearteyes.png" },
        { "\xF0\x9F\x92\xAF", "qrc:/images/r_hundred.png" },
        { "\xF0\x9F\xA4\xA3", "qrc:/images/r_rofl.png" },
        { "\xE2\x9A\xA1", "qrc:/images/r_zap.png" },
        { "\xF0\x9F\x8F\x86", "qrc:/images/r_trophy.png" },
        { "\xF0\x9F\x92\x94", "qrc:/images/r_broken.png" },
        { "\xF0\x9F\x98\xAD", "qrc:/images/r_sob.png" },
        { "\xF0\x9F\x91\x80", "qrc:/images/r_eyes.png" },
        { "\xF0\x9F\x98\x87", "qrc:/images/r_halo.png" },
        { "\xF0\x9F\x98\x8E", "qrc:/images/r_cool.png" },
        { "\xF0\x9F\x98\xA1", "qrc:/images/r_rage.png" },
        { "\xF0\x9F\x92\xA9", "qrc:/images/r_poop.png" }
    };
    const int kReactionCount = int(sizeof(kReactions) / sizeof(kReactions[0]));

    /// Telegram sends the heart both with and without the emoji presentation selector.
    QString normalEmoticon(const QString &e)
    {
        QString s = e;
        s.remove(QChar(0xFE0F));
        s.remove(QChar(0xFE0E));
        return s;
    }

    QString reactionIcon(const QString &emoticon)
    {
        const QString key = normalEmoticon(emoticon);
        for (int i = 0; i < kReactionCount; ++i)
            if (key == QString::fromUtf8(kReactions[i].utf8)) return QLatin1String(kReactions[i].icon);
        return QString();
    }


    /// Copies `text`, keeping only the UTF-16 units marked in `keep`, and fills `map` so that
    /// map[i] is where original unit i has moved to. Every transformation below is expressed this
    /// way because message entities carry UTF-16 offsets into the ORIGINAL text: delete anything
    /// without recording where the rest went and every hidden link lands on the wrong words.
    QString applyKeep(const QString &text, const QVector<bool> &keep, QVector<int> *map)
    {
        QString out;
        map->resize(text.size() + 1);
        (*map)[0] = 0;
        for (int i = 0; i < text.size(); ++i) {
            if (keep.at(i)) out += text.at(i);
            (*map)[i + 1] = out.size();
        }
        return out;
    }

    /// Which units survive emoji removal. A surrogate pair is judged as one code point and both
    /// of its units go together. The test itself lives in EmojiText so that the code points this
    /// deletes and the ones the renderer draws can never disagree.
    ///
    /// When emoji are being SHOWN, nothing is removed: leaving them in place costs no offset
    /// remapping at all, and the HTML builder turns them into <img> tags further down. It also
    /// means the plain body - what Copy puts on the clipboard - carries the real emoji, skin
    /// tones and all, rather than a flattened version of them.
    QVector<bool> keepAfterEmoji(const QString &s, bool keepEmoji)
    {
        QVector<bool> keep(s.size(), true);
        if (keepEmoji) return keep;
        int i = 0;
        while (i < s.size()) {
            const int was = i;
            const uint cp = EmojiText::codePointAt(s, i);
            if (EmojiText::isEmoji(cp))
                for (int k = was; k < i; ++k) keep[k] = false;
        }
        return keep;
    }

    /// Which units survive blank-line collapsing. Removing emoji empties any line that held only
    /// one, so a post with an emoji bullet between paragraphs grows a run of blank lines that the
    /// author never wrote. Runs of more than one blank line are reduced to one; a single blank
    /// line is deliberate and is left alone.
    QVector<bool> keepAfterBlankLines(const QString &s)
    {
        QVector<bool> keep(s.size(), true);
        int i = 0;
        while (i < s.size()) {
            if (s.at(i) != QLatin1Char('\n')) { ++i; continue; }
            // Measure the run: newlines separated by nothing but spaces and tabs.
            int end = i;
            int newlines = 0;
            int j = i;
            while (j < s.size()) {
                const QChar c = s.at(j);
                if (c == QLatin1Char('\n')) { ++newlines; end = j; ++j; }
                else if (c == QLatin1Char(' ') || c == QLatin1Char('\t')) ++j;
                else break;
            }
            if (newlines > 2) {
                // Keep the first two newlines (one blank line); drop everything else in the run.
                int kept = 0;
                for (int k = i; k <= end; ++k) {
                    if (s.at(k) == QLatin1Char('\n') && kept < 2) { ++kept; continue; }
                    keep[k] = false;
                }
            }
            i = end + 1;
        }
        return keep;
    }

    /// Replaces characters that merely LOOK like ASCII with the ASCII itself. A CJK input method
    /// produces fullwidth punctuation - U+FF08 for "(", U+FF1A for ":" and so on - which this
    /// phone has no glyph for, so a line beginning with one opens with an empty box instead.
    /// Substitution, not deletion: one unit in, one unit out, so entity offsets are untouched.
    void foldLookalikes(QString &s)
    {
        for (int i = 0; i < s.size(); ++i) {
            const ushort c = s.at(i).unicode();
            if (c >= 0xFF01 && c <= 0xFF5E) s[i] = QChar(ushort(c - 0xFEE0));  // fullwidth ASCII
            else if (c == 0x3000) s[i] = QLatin1Char(' ');                     // ideographic space
            else if (c == 0x00A0) s[i] = QLatin1Char(' ');                     // no-break space
        }
    }
}

MessagesModel::MessagesModel(TelegramSession *session, MediaCache *media, QObject *parent)
    : QAbstractListModel(parent), m_session(session), m_media(media), m_loading(false), m_hasOlder(false), m_hasNewer(false), m_pendingNewer(false),
      m_readOutboxMaxId(0),
      m_typingSent(false), m_peerTypingUser(0), m_secretId(0), m_voiceRow(-1), m_pendingPlayRow(-1), m_pendingSaveRow(-1),
      m_audioRow(-1), m_audioBuffer(0), m_audioJobId(0), m_audioOpened(false), m_audioHeadStart(0), m_replyToId(0), m_editId(0),
      m_previewMode(0), m_emojiMode(0), m_emojiPixelSize(20), m_bodyGen(0),
      m_saveToGallery(false),
      m_openInboxMax(0), m_openUnread(0), m_initialLoad(false), m_jumpToId(0), m_topicId(0),
      m_returnMsgId(0)
{
    QHash<int, QByteArray> roles;
    roles[MsgIdRole] = "msgId";
    roles[BodyRole] = "body";
    roles[BodyHtmlRole] = "bodyHtml";
    roles[LinkCountRole] = "linkCount";
    roles[LinkTargetsRole] = "linkTargets";
    roles[HasEmojiRole] = "hasEmoji";
    roles[CommentCountRole] = "commentCount";
    roles[ReplyToIdRole] = "replyToId";
    roles[NoteRole] = "note";
    roles[OutRole] = "out";
    roles[SenderRole] = "sender";
    roles[TimeTextRole] = "timeText";
    roles[DateTextRole] = "dateText";
    roles[ShowDateRole] = "showDate";
    roles[PendingRole] = "pending";
    roles[FailedRole] = "failed";
    roles[ReadRole] = "read";
    roles[ServiceRole] = "service";
    roles[ForwardedRole] = "forwarded";
    roles[ForwardedKeyRole] = "forwardedKey";
    roles[ReplyRole] = "reply";
    roles[EditedRole] = "edited";
    roles[MediaKindRole] = "mediaKind";
    roles[MediaThumbRole] = "mediaThumb";
    roles[MediaStateRole] = "mediaState";
    roles[MediaProgressRole] = "mediaProgress";
    roles[MediaInfoRole] = "mediaInfo";
    roles[MediaWidthRole] = "mediaWidth";
    roles[MediaHeightRole] = "mediaHeight";
    roles[LocalPathRole] = "localPath";
    roles[SecretBurnRole] = "secretBurn";
    roles[SecretRemainingRole] = "secretRemaining";
    roles[VoicePlayingRole] = "voicePlaying";
    roles[PreviewLoadedRole] = "previewLoaded";
    roles[ReactionsRole] = "reactions";
    setRoleNames(roles);
    connect(media, SIGNAL(ready(QString,QString)), this, SLOT(onMediaReady(QString,QString)));
    connect(media, SIGNAL(failed(QString,QString)), this, SLOT(onMediaFailed(QString,QString)));
    connect(media, SIGNAL(progress(QString,int)), this, SLOT(onMediaProgress(QString,int)));

    connect(session, SIGNAL(historyLoaded(TgPeer,QList<TgMessage>,int,bool)), this, SLOT(onHistoryLoaded(TgPeer,QList<TgMessage>,int,bool)));
    connect(session, SIGNAL(historyFailed(TgPeer,QString)), this, SLOT(onHistoryFailed(TgPeer,QString)));
    connect(session, SIGNAL(messageReactionsChanged(TgPeer,int,QList<TgReaction>)),
            this, SLOT(onReactionsChanged(TgPeer,int,QList<TgReaction>)));
    connect(session, SIGNAL(messageReceived(TgMessage)), this, SLOT(onMessageReceived(TgMessage)));
    connect(session, SIGNAL(messageEdited(TgMessage)), this, SLOT(onMessageEdited(TgMessage)));
    connect(session, SIGNAL(messagesDeleted(TgPeer,QList<int>)), this, SLOT(onMessagesDeleted(TgPeer,QList<int>)));
    connect(session, SIGNAL(messageSent(TgPeer,qint64,TgMessage)), this, SLOT(onMessageSent(TgPeer,qint64,TgMessage)));
    connect(session, SIGNAL(messageFailed(TgPeer,qint64,QString)), this, SLOT(onMessageFailed(TgPeer,qint64,QString)));
    connect(session, SIGNAL(typing(TgPeer,qint64)), this, SLOT(onTyping(TgPeer,qint64)));
    connect(session, SIGNAL(peerChanged(TgPeer)), this, SLOT(onPeerChanged(TgPeer)));
    connect(session, SIGNAL(dialogChanged(TgPeer)), this, SLOT(onPeerChanged(TgPeer)));
    connect(session, SIGNAL(readOutbox(TgPeer,int)), this, SLOT(onReadOutbox(TgPeer,int)));
    connect(session, SIGNAL(stateChanged()), this, SIGNAL(peerChanged()));
    connect(session, SIGNAL(secretMessageReceived(int,qint64,QString,int,bool,int)), this, SLOT(onSecretMessage(int,qint64,QString,int,bool,int)));
    connect(session, SIGNAL(secretMessageExpired(int,qint64)), this, SLOT(onSecretExpired(int,qint64)));
    connect(session, SIGNAL(secretChatsChanged()), this, SLOT(onSecretChatsChanged()));
    connect(session, SIGNAL(commentsReady(TgPeer,int,TgPeer,int)), this, SLOT(onCommentsReady(TgPeer,int,TgPeer,int)));

    m_typingTimer = new QTimer(this);
    m_typingTimer->setSingleShot(true);
    m_typingTimer->setInterval(TypingIdleMs);
    connect(m_typingTimer, SIGNAL(timeout()), this, SLOT(onTypingIdle()));
    m_peerTypingTimer = new QTimer(this);
    m_peerTypingTimer->setSingleShot(true);
    m_peerTypingTimer->setInterval(PeerTypingMs);
    connect(m_peerTypingTimer, SIGNAL(timeout()), this, SLOT(onPeerTypingIdle()));

    m_burnTimer = new QTimer(this);
    m_burnTimer->setInterval(1000);
    connect(m_burnTimer, SIGNAL(timeout()), this, SLOT(onBurnTick()));

    connect(session, SIGNAL(downloadProgress(int,qint64,qint64)), this, SLOT(onAudioStreamProgress(int,qint64,qint64)));
    connect(session, SIGNAL(downloadFinished(int,QString)), this, SLOT(onAudioStreamFinished(int,QString)));
    connect(session, SIGNAL(downloadFailed(int,QString)), this, SLOT(onAudioStreamFailed(int,QString)));

    m_voice = new VoicePlayer(this);
    connect(m_voice, SIGNAL(stopped()), this, SLOT(onVoiceStopped()));
    connect(m_voice, SIGNAL(failed(QString)), this, SLOT(onVoiceStopped()));
    connect(m_voice, SIGNAL(failed(QString)), this, SIGNAL(sendFailed(QString)));
}

int MessagesModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_rows.size();
}

QString MessagesModel::timeText(int unixTime, bool withDate)
{
    const QDateTime t = QDateTime::fromTime_t(unixTime);
    if (!withDate) return t.toString(QLatin1String("HH:mm"));
    // In a group or a channel a message is usually read long after it was posted, and the day
    // separator it belongs under has often scrolled out of sight by then - so the time on its own
    // says nothing about when it was written. The year is only worth the width when it is not
    // this one. Month names come from the system locale, like the separators above.
    const QDate d = t.date();
    if (d.year() == QDate::currentDate().year())
        return t.toString(QLatin1String("d MMM, HH:mm"));
    return t.toString(QLatin1String("d MMM yyyy, HH:mm"));
}

QString MessagesModel::dateText(int unixTime)
{
    QDate d = QDateTime::fromTime_t(unixTime).date();
    QDate today = QDate::currentDate();
    if (d == today) return tr("Today");
    if (d == today.addDays(-1)) return tr("Yesterday");
    return d.toString(QLatin1String("d MMMM yyyy"));
}


namespace
{
    QString escapeHtml(const QString &text)
    {
        QString out = text;
        out.replace(QLatin1Char('&'), QLatin1String("&amp;"));
        out.replace(QLatin1Char('<'), QLatin1String("&lt;"));
        out.replace(QLatin1Char('>'), QLatin1String("&gt;"));
        // The body is handed to QML as rich text, where a newline is just whitespace and
        // collapses. Every line break in every message disappeared without this.
        out.replace(QLatin1Char('\n'), QLatin1String("<br>"));
        return out;
    }

    /// Escapes `text` and, when emojiPx is non-zero, swaps each emoji for the bundled artwork.
    /// Qt 4.7's QML Text does lay out <img> inside rich text (QDeclarativeText keeps a
    /// QTextDocument with its own image resource loader), which is the only way to show an emoji
    /// at all on a phone whose font has no glyph for one.
    ///
    /// An emoji with no artwork is dropped, exactly as before this existed: the alternative is
    /// handing it to the font, which draws an empty box. Modifiers - skin tones, joiners,
    /// variation selectors - are folded away, so a toned thumbs-up shows the plain one and the
    /// parts of a joined sequence show separately.
    QString escapeHtmlWithEmoji(const QString &text, int emojiPx)
    {
        if (emojiPx <= 0) return escapeHtml(text);
        QString out;
        int i = 0;
        int plainFrom = 0;
        while (i < text.size()) {
            const int was = i;
            const uint cp = EmojiText::codePointAt(text, i);
            if (!EmojiText::isEmoji(cp)) continue;
            out += escapeHtml(text.mid(plainFrom, was - plainFrom));
            plainFrom = i;
            if (EmojiText::isModifier(cp)) continue;
            const QString url = EmojiText::artworkUrl(cp);
            if (url.isEmpty()) continue;
            const QString n = QString::number(emojiPx);
            out += QLatin1String("<img src=") + QLatin1Char('"') + url + QLatin1Char('"')
                 + QLatin1String(" width=") + QLatin1Char('"') + n + QLatin1Char('"')
                 + QLatin1String(" height=") + QLatin1Char('"') + n + QLatin1Char('"')
                 + QLatin1Char('>');
        }
        out += escapeHtml(text.mid(plainFrom));
        return out;
    }

    QString anchor(const QString &href, const QString &shown)
    {
        return QLatin1String("<a href=") + QLatin1Char('\"') + escapeHtml(href) + QLatin1Char('\"')
             + QLatin1String("><font color=") + QLatin1Char('\"') + QLatin1String("#8fd1ff")
             + QLatin1Char('\"') + QLatin1Char('>') + shown + QLatin1String("</font></a>");
    }

    /// Anchors the plain URLs and @mentions inside one stretch of ordinary text. An @name becomes
    /// a t.me link so it goes through the same "open it inside Symbigram" path as a real link.
    QString linkifyPlain(const QString &text, QStringList *targets, int emojiPx = 0)
    {
        static QRegExp re(QLatin1String("(https?://|www\\.)[^\\s<]+|(^|[\\s(\\[])@([A-Za-z][A-Za-z0-9_]{4,31})"));
        QString out;
        int pos = 0;
        while (pos < text.size()) {
            const int at = re.indexIn(text, pos);
            if (at < 0) break;
            const QString whole = re.cap(0);
            const QString mention = re.cap(3);
            out += escapeHtmlWithEmoji(text.mid(pos, at - pos), emojiPx);
            if (!mention.isEmpty()) {
                // cap(2) is the single character before the @, which is not part of the link.
                out += escapeHtmlWithEmoji(re.cap(2), emojiPx);
                const QString href = QLatin1String("https://t.me/") + mention;
                out += anchor(href, escapeHtml(QLatin1Char('@') + mention));
                if (targets) *targets << href;
            } else {
                const QString href = whole.startsWith(QLatin1String("http"))
                                   ? whole : QLatin1String("http://") + whole;
                out += anchor(href, escapeHtmlWithEmoji(whole, emojiPx));
                if (targets) *targets << href;
            }
            pos = at + whole.size();
        }
        out += escapeHtmlWithEmoji(text.mid(pos), emojiPx);
        return out;
    }
}

QString MessagesModel::cleanBody(const QString &text, const QList<TgTextLink> &links,
                                 QList<TgTextLink> *outLinks, bool keepEmoji)
{
    if (outLinks) outLinks->clear();
    if (text.isEmpty()) return text;

    // Two passes, each recording where the text moved, then composed - so an entity offset taken
    // against the original still points at the same words afterwards.
    QVector<int> map1;
    const QString afterEmoji = applyKeep(text, keepAfterEmoji(text, keepEmoji), &map1);
    QVector<int> map2;
    QString out = applyKeep(afterEmoji, keepAfterBlankLines(afterEmoji), &map2);

    // Trailing whitespace goes; leading whitespace would shift every offset, so it is counted
    // rather than simply trimmed away.
    int lead = 0;
    while (lead < out.size() && out.at(lead).isSpace()) ++lead;
    int tail = out.size();
    while (tail > lead && out.at(tail - 1).isSpace()) --tail;

    // Same length in, same length out, so this happens before the offsets are remapped and
    // costs them nothing.
    foldLookalikes(out);

    // Stacked combining marks ("Zalgo") can wedge Symbian's font server, so a message body gets
    // the same cap as a name. This one CAN shorten the text, so it runs before the offsets are
    // remapped below - map2 is rebuilt against the result.
    const QString capped = TextSafety::limitCombiningMarks(out);
    if (capped.size() != out.size()) {
        QVector<bool> keep(out.size(), true);
        int wrote = 0;
        for (int i = 0, j = 0; i < out.size(); ++i) {
            if (j < capped.size() && out.at(i) == capped.at(j)) { ++j; ++wrote; }
            else keep[i] = false;
        }
        QVector<int> map3;
        out = applyKeep(out, keep, &map3);
        for (int i = 0; i < map2.size(); ++i) map2[i] = map3.value(map2.at(i), 0);
    }

    if (outLinks) {
        for (int i = 0; i < links.size(); ++i) {
            const TgTextLink &l = links.at(i);
            const int from = qBound(0, l.offset, text.size());
            const int to = qBound(from, l.offset + l.length, text.size());
            int a = map2.value(map1.value(from, 0), 0) - lead;
            int b = map2.value(map1.value(to, 0), 0) - lead;
            a = qBound(0, a, tail - lead);
            b = qBound(a, b, tail - lead);
            if (b <= a) continue;                       // the whole span was emoji; nothing to link
            TgTextLink moved;
            moved.offset = a;
            moved.length = b - a;
            moved.url = l.url;
            *outLinks << moved;
        }
    }
    return out.mid(lead, tail - lead);
}

QString MessagesModel::buildBodyHtml(const QString &text, const QList<TgTextLink> &links,
                                     QStringList *targets, int emojiPixelSize)
{
    if (links.isEmpty()) return linkifyPlain(text, targets, emojiPixelSize);

    // Entity offsets index the original text, so it is walked in order and only the stretches
    // between entities get the plain-URL treatment.
    QList<TgTextLink> sorted = links;
    for (int i = 1; i < sorted.size(); ++i)               // small lists; insertion sort is plenty
        for (int j = i; j > 0 && sorted.at(j).offset < sorted.at(j - 1).offset; --j)
            sorted.swap(j, j - 1);

    QString out;
    int pos = 0;
    for (int i = 0; i < sorted.size(); ++i) {
        const TgTextLink &l = sorted.at(i);
        if (l.offset < pos || l.offset > text.size()) continue;          // overlapping or past the end
        const int len = qMin(l.length, text.size() - l.offset);
        if (len <= 0) continue;
        out += linkifyPlain(text.mid(pos, l.offset - pos), targets, emojiPixelSize);
        out += anchor(l.url, escapeHtmlWithEmoji(text.mid(l.offset, len), emojiPixelSize));
        if (targets) *targets << l.url;
        pos = l.offset + len;
    }
    out += linkifyPlain(text.mid(pos), targets, emojiPixelSize);
    return out;
}

void MessagesModel::setEmojiMode(int mode)
{
    const int m = (mode >= 0 && mode <= 2) ? mode : 0;
    if (m == m_emojiMode) return;
    m_emojiMode = m;
    retireBodies();
}

void MessagesModel::setEmojiPixelSize(int px)
{
    const int p = (px >= 8 && px <= 64) ? px : 20;
    if (p == m_emojiPixelSize) return;
    m_emojiPixelSize = p;
    if (emojiShown()) retireBodies();      // nothing to redraw when none are being drawn
}

bool MessagesModel::emojiShown() const
{
    if (m_emojiMode == 2) return true;
    if (m_emojiMode != 1) return false;
    // "Private chats only" means a one-to-one conversation with a person: a user dialog, or a
    // secret chat, which is always with one person. A group, a supergroup and a channel are all
    // excluded - which is the point of the setting, since those are where emoji arrive in bulk.
    return m_secretId != 0 || m_peer.kind == TgPeer::User;
}

void MessagesModel::retireBodies()
{
    // Every cached body was rendered under the old settings. Bumping the generation retires them
    // all at once without touching a row, and dataChanged makes the views ask again.
    ++m_bodyGen;
    if (m_rows.isEmpty()) return;
    emit dataChanged(index(0), index(m_rows.size() - 1));
}

void MessagesModel::ensureBody(const Row &r) const
{
    if (r.bodyValid && r.bodyGen == m_bodyGen && r.bodySrc == r.m.text) return;
    const bool show = emojiShown();

    // A message of nothing but emoji loses its entire body when they are taken out, and used to
    // arrive as an empty bubble. Name them in words instead. The same applies when emoji ARE
    // being shown but not one of them has artwork - an uncommon emoji, or a flag, which this
    // client never draws - because the rendered body would come out just as empty.
    bool nameThem = false;
    if (EmojiText::isOnlyEmoji(r.m.text)) {
        nameThem = true;
        if (show) {
            int i = 0;
            while (i < r.m.text.size()) {
                if (EmojiText::hasArtwork(EmojiText::codePointAt(r.m.text, i))) {
                    nameThem = false;
                    break;
                }
            }
        }
    }

    r.bodyTargets.clear();
    if (nameThem) {
        r.bodyPlain = EmojiText::toNames(r.m.text);
        r.bodyHtml = buildBodyHtml(r.bodyPlain, QList<TgTextLink>(), &r.bodyTargets, 0);
    } else {
        QList<TgTextLink> links;
        r.bodyPlain = cleanBody(r.m.text, r.m.textLinks, &links, show);
        r.bodyHtml = buildBodyHtml(r.bodyPlain, links, &r.bodyTargets, show ? m_emojiPixelSize : 0);
    }
    // Qt 4.7 lays out <img> only in RichText; StyledText silently drops it, which showed an
    // emoji-only message as an empty bubble. The delegate takes the cheap StyledText path when
    // there is nothing to tap, so it has to be told when there is something to DRAW as well.
    r.bodyHasEmoji = r.bodyHtml.contains(QLatin1String("<img "));
    r.bodySrc = r.m.text;
    r.bodyGen = m_bodyGen;
    r.bodyValid = true;
}

QVariant MessagesModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_rows.size()) return QVariant();
    const Row &r = m_rows.at(index.row());
    const TgMessage &m = r.m;
    switch (role) {
    case MsgIdRole: return m.id;
    case BodyRole: ensureBody(r); return r.bodyPlain;
    case BodyHtmlRole: ensureBody(r); return r.bodyHtml;
    case LinkCountRole: ensureBody(r); return r.bodyTargets.size();
    case LinkTargetsRole: ensureBody(r); return r.bodyTargets;
    case HasEmojiRole: ensureBody(r); return r.bodyHasEmoji;
    case CommentCountRole: return r.m.hasComments() ? r.m.commentCount : -1;
    case ReplyToIdRole: return r.m.replyToId;
    case NoteRole: return cleanBody(m.note, QList<TgTextLink>(), 0);   // e.g. a poll's "poll: <question>" text
    case OutRole: return m.out;
    case SenderRole: return (m.out || !m_peer.isGroup() || m.service) ? QString() : m_session->peers().userName(m.fromId);
    // Groups and channels carry the date as well: see timeText. 1:1 and secret chats keep the
    // bare time, where the conversation is short enough for the separators to do the job.
    case TimeTextRole: return timeText(m.date, m_peer.isGroup());
    case DateTextRole: return dateText(m.date);
    case ShowDateRole: return index.row() == 0
        || QDateTime::fromTime_t(m_rows.at(index.row() - 1).m.date).date() != QDateTime::fromTime_t(m.date).date();
    case PendingRole: return r.pending;
    case FailedRole: return r.failed;
    case ReadRole: return m.out && !r.pending && m.id > 0 && m.id <= m_readOutboxMaxId;
    case ServiceRole: return m.service;
    case ForwardedKeyRole:
        // A key only when the sender is addressable. Someone who forwards with their account
        // hidden gives a bare name instead, and there is nothing to open.
        return m.forwardedFrom.contains(QLatin1Char(':')) ? m.forwardedFrom : QString();
    case ForwardedRole: {
        if (m.forwardedFrom.isEmpty()) return QString();
        if (m.forwardedFrom.contains(QLatin1Char(':'))) return m_session->peers().title(TgPeer::fromKey(m.forwardedFrom));
        return m.forwardedFrom;
    }
    case ReplyRole:
        return m.replyToId ? replySnippet(m.replyToId) : QString();
    case EditedRole: return m.editDate > 0;
    case MediaKindRole: return mediaKindName(m.media.kind);
    case MediaThumbRole: return r.thumbPath.isEmpty() ? QString() : QUrl::fromLocalFile(r.thumbPath).toString();
    case MediaStateRole:
        if (!m.media.isValid()) return QLatin1String("none");
        if (r.mediaFailed) return QLatin1String("failed");
        if (r.mediaLoading) return QLatin1String("loading");
        if (!r.fullPath.isEmpty()) return QLatin1String("ready");
        return QLatin1String("idle");
    case MediaProgressRole: return r.progress;
    case MediaInfoRole: return mediaInfoText(m.media);
    case ReactionsRole: {
        QVariantList out;
        for (int i = 0; i < m.reactions.size(); ++i) {
            const TgReaction &tr = m.reactions.at(i);
            const QString icon = reactionIcon(tr.emoticon);
            if (icon.isEmpty()) continue;   // no artwork for it, and the font cannot draw emoji
            QVariantMap e;
            e[QLatin1String("emoticon")] = tr.emoticon;
            e[QLatin1String("icon")] = icon;
            e[QLatin1String("count")] = tr.count;
            e[QLatin1String("chosen")] = tr.chosen;
            out.append(e);
        }
        return out;
    }
    case PreviewLoadedRole:
        // For non-photos this is irrelevant (return true so no "tap to load" hint); for a photo it
        // is true once the real inline image (not just the stripped blur) is in thumbPath.
        return (m.media.kind == TgMedia::Photo) ? r.showLoaded : true;
    case MediaWidthRole: return m.media.width;
    case MediaHeightRole: return m.media.height;
    case LocalPathRole: return r.fullPath;
    case SecretBurnRole: return r.ttl > 0;
    case SecretRemainingRole: return r.expiresAt > 0 ? qMax(0, r.expiresAt - now()) : -1;
    case VoicePlayingRole: return index.row() == m_voiceRow && m_voice->playing();
    default: return QVariant();
    }
}

QString MessagesModel::mediaKindName(TgMedia::Kind k)
{
    switch (k) {
    case TgMedia::Photo: return QLatin1String("photo");
    case TgMedia::Video: return QLatin1String("video");
    case TgMedia::Voice: return QLatin1String("voice");
    case TgMedia::Audio: return QLatin1String("audio");
    case TgMedia::Sticker: return QLatin1String("sticker");
    case TgMedia::Gif: return QLatin1String("gif");
    case TgMedia::Document: return QLatin1String("document");
    default: return QString();
    }
}

QString MessagesModel::mediaInfoText(const TgMedia &m) const
{
    QString size;
    qint64 b = m.fileSize;
    if (b >= 1048576) size = tr("%1 MB").arg(double(b) / 1048576.0, 0, 'f', 1);
    else if (b >= 1024) size = tr("%1 KB").arg(int(b / 1024));
    else if (b > 0) size = tr("%1 B").arg(b);
    QString dur;
    if (m.duration > 0) dur = QString::fromLatin1("%1:%2").arg(m.duration / 60).arg(m.duration % 60, 2, 10, QLatin1Char('0'));
    if (m.kind == TgMedia::Voice) return dur.isEmpty() ? size : dur;
    if (m.kind == TgMedia::Audio) return m.fileName + (dur.isEmpty() ? QString() : QLatin1String("  ") + dur);
    if (m.kind == TgMedia::Document) return m.fileName + (size.isEmpty() ? QString() : QLatin1String("  ") + size);
    if (m.kind == TgMedia::Video || m.kind == TgMedia::Gif) return dur.isEmpty() ? size : dur + QLatin1String("  ") + size;
    return size;
}

void MessagesModel::prepareMedia(Row &r)
{
    if (!r.m.media.isValid() || !m_media) return;
    TgMedia &m = r.m.media;
    if (m.kind == TgMedia::Photo || m.kind == TgMedia::Sticker) {
        // An instant blurred placeholder, then the small "show" size fetched automatically - it is
        // the inline thumbnail only.
        // "None" shows nothing until asked - not even the blurred placeholder that comes free
        // with the message, since decoding one per photo is work this phone would rather not do
        // in a busy channel.
        const bool showPlaceholder = (m_previewMode != 2);
        QString stripped = showPlaceholder ? m_media->strippedThumbFile(m) : QString();
        if (!stripped.isEmpty()) r.thumbPath = stripped;
        QString cached = m_media->cachedFile(m, m.sizeType);
        if (!cached.isEmpty()) {
            r.thumbPath = cached;
            r.showLoaded = true;
        } else if (m_previewMode == 1 || (m.kind == TgMedia::Sticker && m_previewMode != 2)) {
            // Full preview (or a sticker, which is normally always shown): fetch the "show" size
            // now. In Thumbnail mode a photo waits as the blurred placeholder until the user taps
            // (loadPreview); in None mode nothing is fetched at all, stickers included.
            r.awaitKey = m_media->fetch(m, m.sizeType);
            r.mediaLoading = true;
        }
        // fullPath is the FULL-resolution size (bigSizeType), used to open full-screen and to save.
        // It is fetched on demand, not automatically. For stickers (and any photo whose full size
        // equals the shown size) the shown file already is the full file.
        const bool bigDiffers = m.kind == TgMedia::Photo && !m.bigSizeType.isEmpty() && m.bigSizeType != m.sizeType;
        if (bigDiffers) {
            QString big = m_media->cachedFile(m, m.bigSizeType);
            if (!big.isEmpty()) r.fullPath = big;
        } else if (!cached.isEmpty()) {
            r.fullPath = cached;
        }
    } else {
        // Videos/documents carry a thumbnail; show it if there is one, but do not fetch
        // the (large) file until asked.
        //
        // A VIDEO's still is fetched only on demand. Scrolling a channel full of videos used to
        // pull a preview for every one of them in the background, and those stills are large
        // enough to dominate the traffic on a phone. Nothing is lost by waiting: the row carries
        // a play button that downloads the video itself, which is what someone who wants to watch
        // it taps anyway. GIFs are included because they are not rendered at all - their still
        // would be fetched only to sit behind a "not supported" placeholder.
        const bool previewOnDemand = (m.kind == TgMedia::Video || m.kind == TgMedia::Gif);
        if (!m.thumbSizeType.isEmpty()) {
            QString cached = m_media->cachedFile(m, m.thumbSizeType);
            if (!cached.isEmpty()) r.thumbPath = cached;        // already here: free to show
            else if (!previewOnDemand) m_media->fetch(m, m.thumbSizeType);
        }
        QString full = m_media->cachedFile(m, QString());
        if (!full.isEmpty()) r.fullPath = full;
    }
}

int MessagesModel::rowByKey(const QString &key) const
{
    for (int i = m_rows.size() - 1; i >= 0; --i) {
        const TgMedia &m = m_rows.at(i).m.media;
        if (!m.isValid()) continue;
        if (m_rows.at(i).awaitKey == key) return i;
        if (m_media && (m_media->keyFor(m, m.sizeType) == key || m_media->keyFor(m, QString()) == key || m_media->keyFor(m, m.thumbSizeType) == key)) return i;
    }
    return -1;
}

void MessagesModel::downloadMedia(int row)
{
    if (row < 0 || row >= m_rows.size() || !m_media) return;
    Row &r = m_rows[row];
    TgMedia &m = r.m.media;
    if (!m.isValid()) return;
    QString size = (m.kind == TgMedia::Photo) ? m.bigSizeType : QString();
    QString cached = m_media->cachedFile(m, size);
    if (!cached.isEmpty()) { r.fullPath = cached; r.mediaLoading = false; r.mediaFailed = false; emit dataChanged(index(row), index(row)); return; }
    r.awaitKey = m_media->fetch(m, size);
    r.mediaLoading = true;
    r.mediaFailed = false;
    r.progress = 0;
    emit dataChanged(index(row), index(row));
}

void MessagesModel::loadPreview(int row)
{
    // Fetch the inline "show" size of a photo whose preview was not auto-loaded (Thumbnail mode).
    // Once it lands, onMediaReady upgrades thumbPath from the blur to the real image.
    if (row < 0 || row >= m_rows.size() || !m_media) return;
    Row &r = m_rows[row];
    TgMedia &m = r.m.media;
    if (m.kind != TgMedia::Photo || r.showLoaded || r.mediaLoading || !r.fullPath.isEmpty()) return;
    QString cached = m_media->cachedFile(m, m.sizeType);
    if (!cached.isEmpty()) { r.thumbPath = cached; r.showLoaded = true; emit dataChanged(index(row), index(row)); return; }
    r.awaitKey = m_media->fetch(m, m.sizeType);
    r.mediaLoading = true;
    r.mediaFailed = false;
    emit dataChanged(index(row), index(row));
}

void MessagesModel::forwardTo(int row, const QString &toPeerKey)
{
    if (row < 0 || row >= m_rows.size() || toPeerKey.isEmpty()) return;
    if (m_secretId) return;                                   // can't forward out of a secret chat
    if (toPeerKey.startsWith(QLatin1String("secret:"))) { emit sendFailed(tr("Can't forward to a secret chat.")); return; }
    int msgId = m_rows.at(row).m.id;
    if (msgId <= 0) return;                                   // pending/local row, no server id yet
    TgPeer to = m_session->peers().withHash(TgPeer::fromKey(toPeerKey));
    m_session->forwardMessages(m_peer, QList<int>() << msgId, to);
    emit forwarded(m_session->peers().title(to));
}

QString MessagesModel::downloadDir()
{
#ifdef Q_OS_SYMBIAN
    // QDesktopServices on Symbian can hand back the app's private cage (invisible to the
    // file manager and Gallery), so choose an explicit, user-visible drive instead. Prefer
    // mass memory / a memory card (E:/F:), then phone memory (C:\Data).
    //
    // This used to take a `photo` flag and send photos to an Images folder "so the Gallery picks
    // them up". That branch could never run - AppController always sets the download folder, so
    // the fallback this function provides was never reached - and it is not what is wanted
    // either: a saved photo stays out of the Gallery unless the user asks for it. Where it goes
    // when they do ask is galleryDirFor()'s business, which works off the folder they chose
    // rather than guessing a drive again.
    QString drive;
    const char *const cands[] = { "E:", "F:", "C:" };
    for (int i = 0; i < 3; ++i) {
        QString d = QLatin1String(cands[i]);
        if (QDir(d + QLatin1String("/")).exists()) { drive = d; break; }
    }
    if (drive.isEmpty()) drive = QLatin1String("C:");
    QString root = (drive == QLatin1String("C:")) ? QLatin1String("C:/Data") : drive;
    return root + QLatin1String("/Symbigram");
#else
    QString base = QDesktopServices::storageLocation(QDesktopServices::DocumentsLocation);
    if (base.isEmpty()) base = QDir::homePath();
    return base + QLatin1String("/Symbigram");
#endif
}

QString MessagesModel::saveFolderFor(int row) const
{
    const QString base = m_downloadFolder.isEmpty() ? downloadDir() : m_downloadFolder;
    if (row < 0 || row >= m_rows.size()) return base;
    if (!m_saveToGallery) return base;
    if (m_rows.at(row).m.media.kind != TgMedia::Photo) return base;   // only pictures belong there
    const QString gallery = SavePaths::galleryDir(base);
    return gallery.isEmpty() ? base : gallery;
}

QString MessagesModel::sanitizeName(const QString &name)
{
    // Strip characters a FAT/Symbian filesystem rejects, keep the rest (incl. the extension).
    QString out;
    for (int i = 0; i < name.size(); ++i) {
        QChar c = name.at(i);
        if (c == QLatin1Char('\\') || c == QLatin1Char('/') || c == QLatin1Char(':') || c == QLatin1Char('*') ||
            c == QLatin1Char('?') || c == QLatin1Char('"') || c == QLatin1Char('<') || c == QLatin1Char('>') ||
            c == QLatin1Char('|')) out.append(QLatin1Char('_'));
        else out.append(c);
    }
    out = out.trimmed();
    return out.isEmpty() ? QLatin1String("file") : out;
}

QString MessagesModel::exportToPublic(int row, bool unique)
{
    if (row < 0 || row >= m_rows.size()) return QString();
    const Row &r = m_rows.at(row);
    if (r.fullPath.isEmpty()) return QString();
    QString base = saveFolderFor(row);
    // The saved download folder may carry a trailing separator; strip it (and normalise to forward
    // slashes) so we never build a doubled separator like "E:/Symbigram//file.sis". QFile tolerates
    // the double slash, but a native handler - the Software Installer especially - chokes on it and
    // shows a black screen instead of the install prompt.
    base = QDir::fromNativeSeparators(base);
    while (base.endsWith(QLatin1Char('/'))) base.chop(1);
    QDir().mkpath(base);
    QString name = sanitizeName(r.m.media.fileName.isEmpty() ? QFileInfo(r.fullPath).fileName() : r.m.media.fileName);
    QString target = base + QLatin1Char('/') + name;
    if (!unique) {
        // Reuse a copy that is already there (same size) so repeated opens don't pile up files.
        if (QFile::exists(target) && QFileInfo(target).size() == QFileInfo(r.fullPath).size()) return target;
    } else {
        for (int n = 1; QFile::exists(target); ++n) {
            QFileInfo fi(base + QLatin1Char('/') + name);
            target = QString::fromLatin1("%1/%2 (%3).%4").arg(base, fi.completeBaseName()).arg(n).arg(fi.suffix());
        }
    }
    return QFile::copy(r.fullPath, target) ? target : QString();
}

void MessagesModel::saveMedia(int row)
{
    if (row < 0 || row >= m_rows.size()) return;
    // Not downloaded yet (e.g. a photo whose full size hasn't been fetched): start the full-size
    // download and finish the save automatically when it lands (see onMediaReady).
    if (m_rows.at(row).fullPath.isEmpty()) { m_pendingSaveRow = row; downloadMedia(row); return; }
    QString base = saveFolderFor(row);
    QString target = exportToPublic(row, true);
    if (!target.isEmpty()) {
        QString shown = QDir::toNativeSeparators(target);
        qDebug("tg: saved attachment to %s", qPrintable(shown));
        emit mediaSaved(shown);
    } else {
        emit sendFailed(tr("Could not save the file to %1").arg(QDir::toNativeSeparators(base)));
    }
}

void MessagesModel::playVoice(int row)
{
    if (row < 0 || row >= m_rows.size()) return;
    Row &r = m_rows[row];
    if (r.m.media.kind != TgMedia::Voice && r.m.media.kind != TgMedia::Audio) return;
    if (m_voiceRow == row && m_voice->playing()) { m_voice->stop(); return; }   // tap again to stop
    m_voice->stop();
    if (r.fullPath.isEmpty()) { m_pendingPlayRow = row; downloadMedia(row); return; }
    startVoice(row);
}

void MessagesModel::startVoice(int row)
{
    m_pendingPlayRow = -1;
    if (row < 0 || row >= m_rows.size()) return;
    if (!m_voice->play(m_rows.at(row).fullPath, m_downloadFolder)) return;
    int prev = m_voiceRow;
    m_voiceRow = row;
    if (prev >= 0 && prev < m_rows.size()) emit dataChanged(index(prev), index(prev));
    emit dataChanged(index(row), index(row));
}

void MessagesModel::onVoiceStopped()
{
    int prev = m_voiceRow;
    m_voiceRow = -1;
    if (prev >= 0 && prev < m_rows.size()) emit dataChanged(index(prev), index(prev));
}

void MessagesModel::openMedia(int row)
{
    if (row < 0 || row >= m_rows.size()) return;
    const Row &r = m_rows.at(row);
    // Diagnostics for the "tap to open" flow (visible on the About page when Keep a log is on).
    qDebug("open: row=%d kind=%d name=[%s] mime=[%s] cache=[%s]", row, int(r.m.media.kind),
           qPrintable(r.m.media.fileName), qPrintable(r.m.media.mimeType), qPrintable(r.fullPath));
    if (r.fullPath.isEmpty()) { qDebug("open: not downloaded yet -> downloadMedia"); downloadMedia(row); return; }
#ifdef Q_OS_SYMBIAN
    // The download cache is the app's private folder, which the phone's audio player and other
    // handlers cannot read. Open a real-named copy in the public download folder instead.
    QString path = exportToPublic(row, false);
    if (path.isEmpty()) { qWarning("open: exportToPublic FAILED (row=%d)", row); emit sendFailed(tr("Could not open the file.")); return; }
    qDebug("open: exported -> [%s] exists=%d size=%lld cacheSize=%lld",
           qPrintable(QDir::toNativeSeparators(path)), int(QFile::exists(path)),
           qint64(QFileInfo(path).size()), qint64(QFileInfo(r.fullPath).size()));
#else
    QString path = m_rows.at(row).fullPath;
#endif
    const bool ok = QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    qDebug("open: openUrl returned %d for [%s]", int(ok), qPrintable(path));
}

namespace
{
    /// The folders our scratch can be in: the drive folder audioStreamPath() uses, and the one the
    /// user chose for downloads (often the same).
    QStringList scratchFolders(const QString &defaultFolder, const QString &chosenFolder)
    {
        QStringList dirs;
        dirs << defaultFolder;
        if (!chosenFolder.isEmpty() && !dirs.contains(chosenFolder)) dirs << chosenFolder;
        return dirs;
    }

    /// Only these names are ever considered ours.
    const char *const ScratchFiles[] = { "_rec.ogg", "_voice.wav", 0 };
}

qint64 MessagesModel::scratchBytes(const QString &chosenFolder)
{
    qint64 total = 0;
    QStringList dirs = scratchFolders(downloadDir(), chosenFolder);
    for (int i = 0; i < dirs.size(); ++i) {
        QFileInfoList audio = QDir(dirs.at(i) + QLatin1String("/.audio"))
                                  .entryInfoList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
        for (int k = 0; k < audio.size(); ++k) total += audio.at(k).size();
        for (int k = 0; ScratchFiles[k]; ++k) {
            QFileInfo fi(dirs.at(i) + QLatin1Char('/') + QLatin1String(ScratchFiles[k]));
            if (fi.exists()) total += fi.size();
        }
    }
    return total;
}

qint64 MessagesModel::clearScratch(const QString &chosenFolder)
{
    qint64 freed = 0;
    QStringList dirs = scratchFolders(downloadDir(), chosenFolder);
    for (int i = 0; i < dirs.size(); ++i) {
        // The hand-off folder is created by us and holds nothing but our copies, so it goes whole.
        const QString audioDir = dirs.at(i) + QLatin1String("/.audio");
        QDir audio(audioDir);
        QFileInfoList files = audio.entryInfoList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
        for (int k = 0; k < files.size(); ++k) {
            const qint64 sz = files.at(k).size();
            if (QFile::remove(files.at(k).absoluteFilePath())) freed += sz;
        }
        QDir().rmdir(audioDir);
        // The two fixed scratch names, and nothing else in this folder.
        for (int k = 0; ScratchFiles[k]; ++k) {
            const QString path = dirs.at(i) + QLatin1Char('/') + QLatin1String(ScratchFiles[k]);
            QFileInfo fi(path);
            if (!fi.exists()) continue;
            const qint64 sz = fi.size();
            if (QFile::remove(path)) freed += sz;
        }
    }
    return freed;
}

QString MessagesModel::audioStreamPath(const TgMedia &m) const
{
    // A PUBLIC file (the media-player process can't read our private cache) with the real
    // extension, one per track so a replay reuses it.
    QString dir = downloadDir() + QLatin1String("/.audio");
    QDir().mkpath(dir);
    QString ext = m.fileName.section(QLatin1Char('.'), -1).toLower();
    if (ext.isEmpty() || ext.size() > 5) ext = QLatin1String("mp3");
    return dir + QLatin1Char('/') + QString::number(quint64(m.id), 16) + QLatin1Char('.') + ext;
}

void MessagesModel::streamAudio(int row)
{
    if (row < 0 || row >= m_rows.size()) return;
    const TgMedia &m = m_rows.at(row).m.media;
    if (m.kind != TgMedia::Audio || !m.isValid()) return;
    m_voice->stop();
    QString path = audioStreamPath(m);
    // Already fully streamed once? Just open it.
    if (m.fileSize > 0 && QFileInfo(path).size() == m.fileSize) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::toNativeSeparators(path)));
        return;
    }
    if (m_audioJobId) m_session->cancelDownload(m_audioJobId);   // drop a previous stream
    // The external Media Player reads the file size once, when it opens, and does NOT follow the
    // file as it keeps downloading - so a partial hand-off plays only the buffered head (~1 min)
    // and stops. Wait for the WHOLE file to arrive before opening it (both mp3 and m4a).
    m_audioHeadStart = m.fileSize > 0 ? m.fileSize : (qint64(1) << 62);
    m_audioRow = row;
    m_audioBuffer = 0;
    m_audioOpened = false;
    m_audioPublicPath = path;
    m_audioJobId = m_session->streamFile(m, path);
    emit audioChanged();
    if (m_audioRow >= 0 && m_audioRow < m_rows.size()) emit dataChanged(index(m_audioRow), index(m_audioRow));
}

void MessagesModel::onAudioStreamProgress(int jobId, qint64 received, qint64 total)
{
    if (jobId != m_audioJobId) return;
    m_audioBuffer = total > 0 ? int(received * 100 / total) : 0;
    emit audioChanged();
    if (m_audioRow >= 0 && m_audioRow < m_rows.size()) emit dataChanged(index(m_audioRow), index(m_audioRow));
    // Hand the growing file to the Media Player once there is a head start (or it is complete).
    if (!m_audioOpened && (received >= m_audioHeadStart || (total > 0 && received >= total))) {
        m_audioOpened = true;
        QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::toNativeSeparators(m_audioPublicPath)));
    }
}

void MessagesModel::onAudioStreamFinished(int jobId, const QString &)
{
    if (jobId != m_audioJobId) return;
    if (!m_audioOpened) {
        m_audioOpened = true;
        QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::toNativeSeparators(m_audioPublicPath)));
    }
    m_audioJobId = 0;
    int r = m_audioRow;
    m_audioRow = -1;
    emit audioChanged();
    if (r >= 0 && r < m_rows.size()) emit dataChanged(index(r), index(r));
}

void MessagesModel::onAudioStreamFailed(int jobId, const QString &error)
{
    if (jobId != m_audioJobId) return;
    m_audioJobId = 0;
    int r = m_audioRow;
    m_audioRow = -1;
    emit audioChanged();
    if (r >= 0 && r < m_rows.size()) emit dataChanged(index(r), index(r));
    if (!m_audioOpened) emit sendFailed(tr("Could not play this audio: %1").arg(error));
}

bool MessagesModel::canDeleteForEveryone(int row) const
{
    if (row < 0 || row >= m_rows.size() || m_secretId) return false;
    // One-to-one chats and basic groups let anyone revoke; a channel post needs rights we
    // do not track, so it is offered only for our own posts there.
    if (m_peer.kind == TgPeer::User) return true;
    if (m_peer.kind == TgPeer::Chat) return true;
    return m_rows.at(row).m.out;
}

void MessagesModel::onMediaReady(const QString &key, const QString &path)
{
    int row = rowByKey(key);
    if (row < 0) return;
    Row &r = m_rows[row];
    const TgMedia &m = r.m.media;
    // A document/video with no thumbnail has thumbSizeType == "", and keyFor(m, "") is the SAME
    // as the full-file key - so guard the thumb test with a non-empty thumb size, or a finished
    // full download would be misread as a thumbnail and never mark the row ready.
    bool isThumb = m_media && ((!m.thumbSizeType.isEmpty() && m_media->keyFor(m, m.thumbSizeType) == key) ||
                               ((m.kind == TgMedia::Photo || m.kind == TgMedia::Sticker) && m_media->keyFor(m, m.sizeType) == key));
    const bool bigDiffers = m.kind == TgMedia::Photo && !m.bigSizeType.isEmpty() && m.bigSizeType != m.sizeType;
    if (isThumb) {
        // The small "show" size is the inline thumbnail. For a sticker (or a photo whose full size
        // equals the shown size) it is also the full file; for a normal photo it is NOT - the full
        // size (bigSizeType) is a separate on-demand download.
        r.thumbPath = path;
        r.mediaLoading = false;
        r.showLoaded = true;
        if (!bigDiffers && (m.kind == TgMedia::Photo || m.kind == TgMedia::Sticker)) r.fullPath = path;
    } else {
        r.fullPath = path;
        if (m.kind == TgMedia::Photo || m.kind == TgMedia::Sticker) { r.thumbPath = path; r.showLoaded = true; }
        r.mediaLoading = false;
    }
    r.awaitKey.clear();
    emit dataChanged(index(row), index(row));
    if (row == m_pendingPlayRow && !r.fullPath.isEmpty()) { m_pendingPlayRow = -1; startVoice(row); }
    if (row == m_pendingSaveRow && !r.fullPath.isEmpty()) { m_pendingSaveRow = -1; saveMedia(row); }
}

void MessagesModel::onMediaFailed(const QString &key, const QString &error)
{
    Q_UNUSED(error);
    int row = rowByKey(key);
    if (row < 0) return;
    m_rows[row].mediaLoading = false;
    m_rows[row].mediaFailed = true;
    m_rows[row].awaitKey.clear();
    emit dataChanged(index(row), index(row));
}

void MessagesModel::onMediaProgress(const QString &key, int percent)
{
    int row = rowByKey(key);
    if (row < 0) return;
    m_rows[row].progress = percent;
    emit dataChanged(index(row), index(row));
}

QVariantMap MessagesModel::get(int row) const
{
    QVariantMap m;
    if (row < 0 || row >= m_rows.size()) return m;
    QModelIndex idx = index(row);
    QHash<int, QByteArray> names = roleNames();
    for (QHash<int, QByteArray>::const_iterator it = names.begin(); it != names.end(); ++it)
        m.insert(QString::fromLatin1(it.value()), data(idx, it.key()));
    return m;
}

int MessagesModel::rowById(int id) const
{
    if (id <= 0) return -1;
    for (int i = m_rows.size() - 1; i >= 0; --i)
        if (m_rows.at(i).m.id == id) return i;
    return -1;
}

int MessagesModel::rowByRandomId(qint64 randomId) const
{
    for (int i = m_rows.size() - 1; i >= 0; --i)
        if (m_rows.at(i).randomId == randomId) return i;
    return -1;
}

// -- peer ---------------------------------------------------------------------------------------

QString MessagesModel::title() const
{
    if (m_topicId) return m_topicTitle;
    return m_peer.isNull() ? QString() : m_session->peers().title(m_peer);
}

bool MessagesModel::peerIsChannel() const
{
    return m_peer.kind == TgPeer::Channel && m_session->peers().info(m_peer).isBroadcast;
}

bool MessagesModel::canJoin() const
{
    // Only for a channel or supergroup we are reading without being a member. Secret chats and
    // 1:1 chats have nothing to join, and a basic group can only be joined by invite link, so
    // offering a button there would promise something joinChannel cannot do.
    if (m_secretId != 0 || m_peer.kind != TgPeer::Channel) return false;
    if (m_peer.accessHash == 0) return false;
    // A comment thread is the exception: commenting on a post does not require joining the
    // discussion group, and the Join button takes the composer's place - so offering it here
    // would say "join this group to comment", which is not true, and would put a group the
    // reader never chose into their chat list.
    if (canReturn()) return false;
    return m_session->peers().info(m_peer).isLeft;
}

void MessagesModel::join()
{
    if (!canJoin()) return;
    m_session->joinChannel(m_peer);
}

bool MessagesModel::canLeave() const
{
    // Groups and channels only, and only while we are still in them - otherwise the page would
    // offer Join and Leave at the same time.
    if (m_secretId != 0 || !m_peer.isGroup()) return false;
    return !m_session->peers().info(m_peer).isLeft;
}

void MessagesModel::leave()
{
    if (!canLeave()) return;
    m_session->leaveChat(m_peer);
}

bool MessagesModel::peerMuted() const
{
    return m_session->dialog(m_peer).isMuted(now());
}

QString MessagesModel::initials() const { return ChatsModel::initials(title()); }
QString MessagesModel::color() const { return ChatsModel::colorFor(m_peer); }

QString MessagesModel::avatar() const
{
    if (m_peer.isNull() || !m_media) return QString();
    TgPeerInfo info = m_session->peers().info(m_peer);
    if (info.photoId == 0) return QString();
    QString path = m_media->peerPhoto(m_peer, info);
    return path.isEmpty() ? QString() : QUrl::fromLocalFile(path).toString();
}

bool MessagesModel::peerTyping() const { return m_peerTypingTimer->isActive(); }

QString MessagesModel::lastSeenText(const TgPeerInfo &info) const
{
    switch (info.statusKind) {
    case 1: return tr("online");
    case 2: {
        QDateTime t = QDateTime::fromTime_t(info.lastSeen);
        QDate today = QDate::currentDate();
        if (t.date() == today) return tr("last seen at %1").arg(t.toString(QLatin1String("HH:mm")));
        if (t.date() == today.addDays(-1)) return tr("last seen yesterday at %1").arg(t.toString(QLatin1String("HH:mm")));
        return tr("last seen %1").arg(t.toString(QLatin1String("d MMM")));
    }
    case 3: return tr("last seen recently");
    case 4: return tr("last seen within a week");
    case 5: return tr("last seen within a month");
    case 6: return tr("last seen a long time ago");
    default: return QString();
    }
}

QString MessagesModel::peerUsername() const
{
    if (m_peer.isNull() || m_secretId) return QString();
    return m_session->peers().info(m_peer).username;
}

QString MessagesModel::subtitle() const
{
    if (m_secretId) {
        TgSecretChat sc = m_session->secretChat(m_secretId);
        if (sc.state == 1) return tr("wants to start a secret chat");
        if (sc.state == 0) return tr("waiting to be accepted...");
        if (sc.ttl > 0) return tr("end-to-end encrypted, self-destruct %1s").arg(sc.ttl);
        return tr("end-to-end encrypted");
    }
    if (m_peer.isNull()) return QString();
    // In a forum topic the header title is the topic; the subtitle names the group it lives in.
    if (m_topicId && !m_peerTypingTimer->isActive()) return m_session->peers().title(m_peer);
    if (m_peerTypingTimer->isActive()) {
        if (m_peer.isGroup()) return tr("%1 is typing...").arg(m_session->peers().userName(m_peerTypingUser));
        return tr("typing...");
    }
    TgPeerInfo info = m_session->peers().info(m_peer);
    if (m_peer.kind == TgPeer::User) {
        if (info.isBot) return tr("bot");
        if (info.isSelf) return tr("Saved Messages");
        return lastSeenText(info);
    }
    if (info.isBroadcast) return info.membersCount > 0 ? tr("channel, %1 subscribers").arg(info.membersCount) : tr("channel");
    return info.membersCount > 0 ? tr("%1 members").arg(info.membersCount) : tr("group");
}

void MessagesModel::onPeerChanged(const TgPeer &peer)
{
    if (peer == m_peer) emit peerChanged();
}

void MessagesModel::onTyping(const TgPeer &peer, qint64 userId)
{
    if (peer != m_peer || userId == m_session->selfId()) return;
    m_peerTypingUser = userId;
    m_peerTypingTimer->start();
    emit peerChanged();
}

void MessagesModel::onPeerTypingIdle() { emit peerChanged(); }

// -- open/close ------------------------------------------------------------------------------------

void MessagesModel::open(const QString &peerKey)
{
    if (peerKey.startsWith(QLatin1String("secret:"))) { openSecret(peerKey.mid(7).toInt()); return; }
    TgPeer p = TgPeer::fromKey(peerKey);
    if (p == m_peer && m_secretId == 0 && m_topicId == 0 && !m_rows.isEmpty()) return;
    close();
    beginResetModel();
    m_peer = m_session->peers().withHash(p);
    m_topicId = 0;
    m_topicTitle.clear();
    m_rows.clear();
    TgDialog od = m_session->dialog(m_peer);
    m_readOutboxMaxId = od.readOutboxMaxId;
    m_openInboxMax = od.readInboxMaxId;   // unread boundary captured before markRead() clears it
    m_openUnread = od.unreadCount;
    endResetModel();
    m_error.clear();
    m_loading = true;
    m_hasOlder = false;
    m_hasNewer = false;
    m_pendingNewer = false;
    m_initialLoad = true;
    m_jumpToId = 0;
    emit chatChanged();
    emit peerChanged();
    emit countChanged();
    emit loadingChanged();
    if (m_openUnread > 0 && m_openInboxMax > 0) {
        // A window around the last-read message. A negative add_offset is what makes getHistory
        // return messages NEWER than offset_id, so this spans UnreadForward above the boundary
        // down to UnreadContext below it; the first unread message is the one just above it.
        m_session->loadHistory(m_peer, m_openInboxMax, UnreadContext + 1 + UnreadForward,
                               -UnreadForward);
    } else {
        m_session->loadHistory(m_peer, 0, HistoryPage);   // all read: the newest page, as before
    }
}

void MessagesModel::openAt(const QString &peerKey, int msgId)
{
    if (msgId <= 0 || peerKey.startsWith(QLatin1String("secret:"))) { open(peerKey); return; }
    close();
    TgPeer p = TgPeer::fromKey(peerKey);
    beginResetModel();
    m_peer = m_session->peers().withHash(p);
    m_secretId = 0;
    m_topicId = 0;            // a link jump shows the plain stream, even in a forum
    m_topicTitle.clear();
    m_rows.clear();
    TgDialog od = m_session->dialog(m_peer);
    m_readOutboxMaxId = od.readOutboxMaxId;
    m_openInboxMax = 0;       // we are jumping to a specific message, not to the unread mark
    m_openUnread = 0;
    m_hasNewer = false;
    m_pendingNewer = false;
    endResetModel();
    m_error.clear();
    m_loading = true;
    m_hasOlder = false;
    m_initialLoad = true;
    m_jumpToId = msgId;
    emit chatChanged();
    emit peerChanged();
    emit countChanged();
    emit loadingChanged();
    // A negative add_offset also brings in the messages after it, so the target sits mid-page.
    m_session->loadHistory(m_peer, msgId, HistoryPage, -(HistoryPage / 2));
}

void MessagesModel::openTopic(const QString &peerKey, int topicId, const QString &topicTitle)
{
    close();
    TgPeer p = TgPeer::fromKey(peerKey);
    beginResetModel();
    m_peer = m_session->peers().withHash(p);
    m_secretId = 0;
    m_topicId = topicId;
    m_topicTitle = topicTitle;
    m_rows.clear();
    m_readOutboxMaxId = m_session->dialog(m_peer).readOutboxMaxId;
    m_openInboxMax = 0;                // per-topic unread isn't tracked in this first version
    m_openUnread = 0;
    m_hasNewer = false;
    m_pendingNewer = false;
    endResetModel();
    m_error.clear();
    m_loading = true;
    m_hasOlder = false;
    m_initialLoad = true;
    m_jumpToId = 0;
    emit chatChanged();
    emit peerChanged();
    emit countChanged();
    emit loadingChanged();
    m_session->loadTopicHistory(m_peer, topicId, 0, HistoryPage);
}

void MessagesModel::openComments(int row)
{
    if (row < 0 || row >= m_rows.size()) return;
    const TgMessage &m = m_rows.at(row).m;
    if (!m.hasComments()) return;
    // Nothing changes here yet. The discussion group's access hash is not in the channel's
    // history, so where the thread lives is a question for the server; the view switches in
    // onCommentsReady, and a failure leaves the post on screen with a notice.
    m_session->openComments(m_peer, m.id);
}

void MessagesModel::onCommentsReady(const TgPeer &channel, int msgId, const TgPeer &group, int rootId)
{
    if (!(channel == m_peer) || group.isNull() || rootId <= 0) return;

    // A comment thread IS a topic: messages.getReplies pages it, replies route into it, and
    // reading it marks it read, all through the forum-topic path that already exists. The only
    // differences are the peer it runs against and the way back.
    const QString back = channel.key();
    openTopic(group.key(), rootId, tr("Comments"));
    m_returnPeerKey = back;          // after openTopic: it calls close(), which clears these
    m_returnMsgId = msgId;
    // openTopic already emitted this, but with the return point still empty - and canJoin reads
    // it, so without a second emit the thread would show a Join button that never goes away.
    emit chatChanged();
}

void MessagesModel::returnFromComments()
{
    if (m_returnPeerKey.isEmpty()) return;
    const QString key = m_returnPeerKey;
    const int id = m_returnMsgId;
    m_returnPeerKey.clear();
    m_returnMsgId = 0;
    openAt(key, id);
}

void MessagesModel::openSecret(int id)
{
    if (m_secretId == id && !m_rows.isEmpty()) return;
    close();
    TgSecretChat sc = m_session->secretChat(id);
    beginResetModel();
    m_secretId = id;
    m_topicId = 0;
    // Borrow the peer for the header (name, avatar, presence).
    TgPeer u; u.kind = TgPeer::User; u.id = sc.peerUserId;
    m_peer = m_session->peers().withHash(u);
    m_rows.clear();
    QList<TgSecretMsg> hist = m_session->secretHistory(id);
    for (int i = 0; i < hist.size(); ++i) {
        const TgSecretMsg &sm = hist.at(i);
        Row r;
        r.m.text = sm.text; r.m.out = sm.out; r.m.date = sm.date; r.m.fromId = sm.fromId;
        r.randomId = sm.randomId; r.ttl = sm.ttl; r.expiresAt = sm.expiresAt;
        // An incoming self-destructing message whose timer has not started is now on screen.
        if (r.ttl > 0 && !r.m.out && r.expiresAt == 0) {
            r.expiresAt = now() + r.ttl;
            m_session->startSecretExpiry(id, r.randomId);
        }
        m_rows.append(r);
    }
    endResetModel();
    if (anyBurning()) m_burnTimer->start();
    m_error.clear();
    m_loading = false;
    m_hasOlder = false;
    emit chatChanged();
    emit peerChanged();
    emit countChanged();
    emit loadingChanged();
}

void MessagesModel::close()
{
    if (m_peer.isNull()) return;
    if (m_typingSent) { m_session->setTyping(m_peer, false); m_typingSent = false; }
    m_typingTimer->stop();
    m_peerTypingTimer->stop();
    m_burnTimer->stop();
    m_voice->stop();
    m_pendingPlayRow = -1;
    beginResetModel();
    m_peer = TgPeer();
    m_secretId = 0;
    m_rows.clear();
    endResetModel();
    m_loading = false;
    m_hasNewer = false;
    m_pendingNewer = false;
    if (m_replyToId) { m_replyToId = 0; emit replyChanged(); }
    if (m_editId) { m_editId = 0; emit editChanged(); }
    m_returnPeerKey.clear();
    m_returnMsgId = 0;
    emit chatChanged();
    emit peerChanged();
    emit countChanged();
    emit loadingChanged();
}

int MessagesModel::newestLoadedId() const
{
    for (int i = m_rows.size() - 1; i >= 0; --i)
        if (m_rows.at(i).m.id > 0) return m_rows.at(i).m.id;
    return 0;
}

void MessagesModel::updateHasNewer()
{
    // Judged against the dialog's newest message rather than against the page size: a short page
    // from the server does not mean we have reached the end of the chat.
    bool newer = false;
    if (!m_peer.isNull() && !m_topicId && !m_secretId && !m_rows.isEmpty()) {
        const int newest = newestLoadedId();
        const TgDialog d = m_session->dialog(m_peer);
        newer = newest > 0 && d.topMessageId > newest;
    }
    if (newer == m_hasNewer) return;
    m_hasNewer = newer;
    emit loadingChanged();
}

void MessagesModel::jumpToMessage(int msgId)
{
    if (msgId <= 0 || m_peer.isNull()) return;

    // Already on screen (or just off it): the usual case, since a reply normally quotes something
    // a few messages back. No fetch, no reset - just move the view.
    const int row = rowById(msgId);
    if (row >= 0) { emit jumpToRow(row); return; }

    // A secret chat numbers its messages locally and has no history on the server to page, so
    // there is nowhere to jump to and nothing to ask for.
    if (m_secretId) { emit sendFailed(tr("That message is not loaded.")); return; }

    // Older than the loaded window. Fetch a page centred on it WITHOUT going through openAt(),
    // which resets the chat: that would drop a forum topic back to the plain stream and lose the
    // way back out of a comment thread. Only the rows are thrown away here; the peer, the topic
    // and the return point all stay as they are.
    beginResetModel();
    m_rows.clear();
    endResetModel();
    m_error.clear();
    m_loading = true;
    m_hasOlder = false;
    m_initialLoad = true;
    m_hasNewer = false;
    m_pendingNewer = false;
    m_jumpToId = msgId;
    emit countChanged();
    emit loadingChanged();
    // A negative add_offset brings in the messages after it too, so the target is not stranded at
    // the very top of the page with nothing below it.
    if (m_topicId) m_session->loadTopicHistory(m_peer, m_topicId, msgId, HistoryPage, -(HistoryPage / 2));
    else m_session->loadHistory(m_peer, msgId, HistoryPage, -(HistoryPage / 2));
}

void MessagesModel::jumpToEnd()
{
    if (m_peer.isNull() || m_secretId || m_topicId || !m_hasNewer) return;
    beginResetModel();
    m_rows.clear();
    endResetModel();
    m_openUnread = 0;        // the end is what was asked for, not the unread mark
    m_openInboxMax = 0;
    m_hasOlder = false;
    m_hasNewer = false;
    m_pendingNewer = false;
    m_initialLoad = true;
    m_jumpToId = 0;
    m_loading = true;
    emit countChanged();
    emit loadingChanged();
    m_session->loadHistory(m_peer, 0, HistoryPage);
}

void MessagesModel::loadNewer()
{
    if (m_peer.isNull() || m_loading || !m_hasNewer || m_rows.isEmpty()) return;
    const int newest = newestLoadedId();
    if (!newest) return;
    m_loading = true;
    m_pendingNewer = true;
    emit loadingChanged();
    // offset_id with add_offset = -limit asks for exactly the page ABOVE `newest` and nothing
    // below it, so the page lands next to what is already loaded with no gap and no overlap.
    m_session->loadHistory(m_peer, newest, UnreadForward, -UnreadForward);
}

void MessagesModel::loadOlder()
{
    if (m_peer.isNull() || m_loading || !m_hasOlder || m_rows.isEmpty()) return;
    int oldest = 0;
    for (int i = 0; i < m_rows.size(); ++i)
        if (m_rows.at(i).m.id > 0) { oldest = m_rows.at(i).m.id; break; }
    if (!oldest) return;
    m_loading = true;
    emit loadingChanged();
    if (m_topicId) m_session->loadTopicHistory(m_peer, m_topicId, oldest, HistoryPage);
    else m_session->loadHistory(m_peer, oldest, HistoryPage);
}

void MessagesModel::onHistoryLoaded(const TgPeer &peer, const QList<TgMessage> &messages, int offsetId, bool more)
{
    if (peer != m_peer) return;
    const bool initial = m_initialLoad;
    const bool forward = m_pendingNewer;
    m_initialLoad = false;
    m_pendingNewer = false;
    m_loading = false;
    // `more` reports whether the server had more to give going BACKWARDS, so a forward page says
    // nothing about older messages and must not overwrite what we already know.
    if (!forward) m_hasOlder = more;
    // The server sends newest first; the model keeps oldest first. New rows go before
    // whatever is already there (an older page) or replace the empty start.
    QList<Row> rows;
    for (int i = messages.size() - 1; i >= 0; --i) {
        if (rowById(messages.at(i).id) >= 0) continue;
        Row r;
        r.m = messages.at(i);
        prepareMedia(r);
        rows.append(r);
    }
    if (!rows.isEmpty()) {
        if (forward) {
            // A forward page belongs after what is loaded, in the same oldest-first order.
            beginInsertRows(QModelIndex(), m_rows.size(), m_rows.size() + rows.size() - 1);
            for (int i = 0; i < rows.size(); ++i) m_rows.append(rows.at(i));
        } else {
            beginInsertRows(QModelIndex(), 0, rows.size() - 1);
            for (int i = rows.size() - 1; i >= 0; --i) m_rows.prepend(rows.at(i));
        }
        endInsertRows();
        emit countChanged();
    }
    // Before any of the signals below: the view positions itself on initialLoaded, and the
    // "Newer messages" footer has to exist by then or the jump lands a footer's height out.
    // Also runs when a forward page came back empty, which is how the footer goes away.
    updateHasNewer();
    if (!rows.isEmpty()) {
        if (forward) {
            emit newerAppended(rows.size());
        } else if (initial) {
            // First page: go to the linked message if we came from one, else to the first unread.
            int target = -1;
            const int wanted = m_jumpToId;
            if (m_jumpToId > 0) { target = rowById(m_jumpToId); m_jumpToId = 0; }
            // Asked for a particular message and the page came back without it: deleted, or never
            // visible to us. Worth saying, because otherwise the chat silently reloads somewhere
            // else entirely and the tap looks like it did nothing.
            if (wanted > 0 && target < 0) emit sendFailed(tr("That message is no longer there."));
            if (target < 0 && m_openUnread > 0 && m_openInboxMax > 0) {
                for (int i = 0; i < m_rows.size(); ++i) {
                    const TgMessage &mm = m_rows.at(i).m;
                    if (mm.id > m_openInboxMax && !mm.out) { target = i; break; }
                }
            }
            emit initialLoaded(target);
        } else {
            emit olderPrepended(rows.size());
        }
    }
    emit loadingChanged();
    if (initial) markRead();
}

void MessagesModel::onHistoryFailed(const TgPeer &peer, const QString &error)
{
    if (peer != m_peer) return;
    m_loading = false;
    m_error = error;
    emit loadingChanged();
}

void MessagesModel::markRead()
{
    if (m_peer.isNull() || m_secretId) return;
    int maxId = newestLoadedId();
    if (maxId <= 0) return;
    if (m_topicId) { m_session->markTopicRead(m_peer, m_topicId, maxId); return; }
    TgDialog d = m_session->dialog(m_peer);
    // The loaded window can stop well short of the newest message now that a chat opens on its
    // unread boundary. Entering a chat still clears it, so mark up to the dialog's top message
    // rather than up to whatever happens to be on screen - otherwise the badge would survive the
    // visit and bring the user straight back to the same place.
    if (d.topMessageId > maxId) maxId = d.topMessageId;
    if (d.unreadCount > 0 || maxId > d.readInboxMaxId) m_session->markRead(m_peer, maxId);
}

// -- incoming --------------------------------------------------------------------------------------

void MessagesModel::onMessageReceived(const TgMessage &m)
{
    if (m.peer != m_peer) return;
    // In a forum topic, only show messages that belong to it. The "General" topic (id 1) also
    // catches messages that carry no topic marker at all.
    if (m_topicId) {
        // A direct comment on a channel post carries reply_to_msg_id = the thread root and no
        // reply_to_top_id at all (only a reply to a reply has one), so it arrives with
        // topicId 0 and would otherwise be dropped from the thread it plainly belongs to.
        const bool inTopic = m.topicId == m_topicId || (m_topicId == 1 && m.topicId == 0)
                          || m.replyToId == m_topicId;
        if (!inTopic) return;
    }
    if (rowById(m.id) >= 0) return;
    // While the window still stops short of the newest message, an arrival must not be appended:
    // it would sit directly under a much older message, and the next forward page would then land
    // after it, out of order. The "Newer messages" footer already says there is more to come, and
    // walking forward - or sending, which jumps to the end first - closes the gap.
    if (m_hasNewer) return;
    // Our own send echoed back through updates while its result is pending: tie it to
    // the pending row by text rather than showing it twice.
    if (m.out) {
        for (int i = m_rows.size() - 1; i >= 0; --i) {
            if (m_rows.at(i).pending && m_rows.at(i).m.text == m.text) {
                m_rows[i].m = m;
                m_rows[i].pending = false;
                emit dataChanged(index(i), index(i));
                return;
            }
        }
    }
    Row r;
    r.m = m;
    prepareMedia(r);
    beginInsertRows(QModelIndex(), m_rows.size(), m_rows.size());
    m_rows.append(r);
    endInsertRows();
    emit countChanged();
    emit messageAppended();
    if (!m.out) m_peerTypingTimer->stop();
}

void MessagesModel::onMessageEdited(const TgMessage &m)
{
    if (m.peer != m_peer) return;
    int row = rowById(m.id);
    if (row < 0) return;
    m_rows[row].m = m;
    prepareMedia(m_rows[row]);
    emit dataChanged(index(row), index(row));
}

void MessagesModel::onMessagesDeleted(const TgPeer &peer, const QList<int> &ids)
{
    if (!peer.isNull() && peer != m_peer) return;
    bool removed = false;
    for (int i = 0; i < ids.size(); ++i) {
        int row = rowById(ids.at(i));
        if (row < 0) continue;
        beginRemoveRows(QModelIndex(), row, row);
        m_rows.removeAt(row);
        endRemoveRows();
        removed = true;
    }
    if (!removed) return;
    emit countChanged();
    // The window reached the end of the chat before this, and it still does - a message leaving
    // does not put anything above it - so the newest row left is now the newest message there is.
    // Saying so stops the dialog's top message id from going on naming the deleted one: that id
    // is what updateHasNewer() measures against, and it would raise the "Newer messages" footer
    // over messages that do not exist the moment anything reloads here.
    if (!m_hasNewer && !m_topicId && !m_secretId && !m_peer.isNull()) {
        // Only with a surviving message in hand: an empty window proves nothing, because older
        // messages we never loaded may well still be there.
        const int newestId = newestLoadedId();
        const int row = newestId > 0 ? rowById(newestId) : -1;
        if (row >= 0) m_session->noteNewest(m_peer, m_rows.at(row).m);
    }
}

void MessagesModel::onReadOutbox(const TgPeer &peer, int maxId)
{
    if (peer != m_peer) return;
    m_readOutboxMaxId = qMax(m_readOutboxMaxId, maxId);
    if (!m_rows.isEmpty()) emit dataChanged(index(0), index(m_rows.size() - 1));
}

// -- sending ------------------------------------------------------------------------------------------

void MessagesModel::send(const QString &raw)
{
    // A shortcode from the emoji picker becomes the real character here, on the way out,
    // so the message other clients receive is an ordinary emoji. See EmojiText.
    const QString text = EmojiText::fromShortcodes(raw);
    QString t = text.trimmed();
    if (t.isEmpty()) return;
    // A sent message is appended to the end, so the end has to be loaded: without this it would
    // drop into the gap below the window and sit next to a much older message.
    if (m_hasNewer) jumpToEnd();
    if (m_secretId) { m_session->sendSecretText(m_secretId, t); return; }  // the echo appends the row
    if (m_peer.isNull()) return;
    if (m_typingSent) { m_typingSent = false; m_typingTimer->stop(); }
    Row r;
    r.m.peer = m_peer;
    r.m.text = t;
    r.m.out = true;
    r.m.date = now();
    r.m.fromId = m_session->selfId();
    r.m.replyToId = m_replyToId;      // carried into sendRow and shown as the reply preview
    r.pending = true;
    beginInsertRows(QModelIndex(), m_rows.size(), m_rows.size());
    m_rows.append(r);
    endInsertRows();
    if (m_replyToId) { m_replyToId = 0; emit replyChanged(); }
    emit countChanged();
    emit messageAppended();
    sendRow(m_rows.size() - 1);
}

void MessagesModel::startReply(int row)
{
    if (row < 0 || row >= m_rows.size()) return;
    int id = m_rows.at(row).m.id;
    if (id <= 0) return;              // a pending/unsent message has no server id to reply to yet
    m_replyToId = id;
    emit replyChanged();
}

void MessagesModel::cancelReply()
{
    if (!m_replyToId) return;
    m_replyToId = 0;
    emit replyChanged();
}

QString MessagesModel::replyToText() const
{
    return m_replyToId ? replySnippet(m_replyToId) : QString();
}

bool MessagesModel::canEdit(int row) const
{
    if (row < 0 || row >= m_rows.size() || m_secretId) return false;   // secret chats can't edit
    const Row &r = m_rows.at(row);
    return r.m.out && !r.pending && !r.failed && !r.m.service && r.m.id > 0;
}

void MessagesModel::startEdit(int row)
{
    if (!canEdit(row)) return;
    cancelReply();                      // editing and replying are mutually exclusive
    m_editId = m_rows.at(row).m.id;
    emit editChanged();
}

void MessagesModel::cancelEdit()
{
    if (!m_editId) return;
    m_editId = 0;
    emit editChanged();
}

void MessagesModel::commitEdit(const QString &raw)
{
    const QString text = EmojiText::fromShortcodes(raw);
    if (!m_editId || m_peer.isNull()) return;
    QString t = text.trimmed();
    int id = m_editId;
    m_editId = 0;
    emit editChanged();
    if (t.isEmpty()) return;            // empty edit: just leave the message as it was
    m_session->editMessage(m_peer, id, t);
}

void MessagesModel::react(int row, const QString &emoticon)
{
    if (row < 0 || row >= m_rows.size() || m_secretId || emoticon.isEmpty()) return;
    const TgMessage &m = m_rows.at(row).m;
    if (m.id <= 0) return;
    // Tapping the reaction we already chose takes it back.
    QString send = emoticon;
    const QString key = normalEmoticon(emoticon);
    for (int i = 0; i < m.reactions.size(); ++i)
        if (m.reactions.at(i).chosen && normalEmoticon(m.reactions.at(i).emoticon) == key) { send.clear(); break; }
    m_session->sendReaction(m_peer, m.id, send);
}

QVariantList MessagesModel::availableReactions() const
{
    QVariantList out;
    for (int i = 0; i < kReactionCount; ++i) {
        QVariantMap e;
        e[QLatin1String("emoticon")] = QString::fromUtf8(kReactions[i].utf8);
        e[QLatin1String("icon")] = QLatin1String(kReactions[i].icon);
        out.append(e);
    }
    return out;
}

void MessagesModel::onReactionsChanged(const TgPeer &peer, int msgId, const QList<TgReaction> &reactions)
{
    if (peer != m_peer) return;
    const int row = rowById(msgId);
    if (row < 0) return;
    m_rows[row].m.reactions = reactions;
    emit dataChanged(index(row), index(row));
}

QString MessagesModel::messageLink(int row) const
{
    if (row < 0 || row >= m_rows.size() || m_secretId) return QString();
    const TgMessage &m = m_rows.at(row).m;
    if (m.id <= 0 || m_peer.kind != TgPeer::Channel) return QString();   // only channels/supergroups
    const QString user = m_session->peers().info(m_peer).username;
    const QString topic = m_topicId ? (QString::number(m_topicId) + QLatin1Char('/')) : QString();
    if (!user.isEmpty())
        return QLatin1String("https://t.me/") + user + QLatin1Char('/') + topic + QString::number(m.id);
    // A private channel has no username: the /c/<id>/<msg> form addresses it instead.
    return QLatin1String("https://t.me/c/") + QString::number(m_peer.id) + QLatin1Char('/')
           + topic + QString::number(m.id);
}

QString MessagesModel::replySnippet(int msgId) const
{
    int row = rowById(msgId);
    if (row < 0) return tr("reply");
    const TgMessage &to = m_rows.at(row).m;
    QString who = to.out ? tr("You") : m_session->peers().userName(to.fromId);
    QString text = to.text.isEmpty() ? to.note : cleanBody(to.text, QList<TgTextLink>(), 0);
    return who + QLatin1String(": ") + text.simplified().left(60);
}

void MessagesModel::sendRow(int row)
{
    if (!m_session->isOnline()) {
        m_rows[row].pending = false;
        m_rows[row].failed = true;
        emit dataChanged(index(row), index(row));
        emit sendFailed(tr("Not connected."));
        return;
    }
    m_rows[row].randomId = m_session->sendText(m_peer, m_rows.at(row).m.text, m_rows.at(row).m.replyToId, m_topicId);
    m_rows[row].pending = true;
    m_rows[row].failed = false;
    emit dataChanged(index(row), index(row));
}

void MessagesModel::retry(int row)
{
    if (row < 0 || row >= m_rows.size() || !m_rows.at(row).failed) return;
    m_rows[row].m.date = now();
    sendRow(row);
}

void MessagesModel::onMessageSent(const TgPeer &peer, qint64 randomId, const TgMessage &message)
{
    if (peer != m_peer) return;
    int row = rowByRandomId(randomId);
    if (row < 0) {
        // A media send started elsewhere (the attach button) with no placeholder row.
        if (message.id <= 0 || rowById(message.id) >= 0) return;
        Row r;
        r.m = message;
        r.m.peer = m_peer;
        prepareMedia(r);
        beginInsertRows(QModelIndex(), m_rows.size(), m_rows.size());
        m_rows.append(r);
        endInsertRows();
        emit countChanged();
        emit messageAppended();
        return;
    }
    Row &r = m_rows[row];
    r.pending = false;
    r.failed = false;
    r.m.id = message.id;
    if (message.date) r.m.date = message.date;
    // An uploaded attachment now has server media (id/reference); keep the local file as
    // its own thumbnail so it need not be downloaded again.
    if (message.media.isValid()) {
        QString localThumb = r.thumbPath;
        QString localFull = r.fullPath;
        r.m.media = message.media;
        r.m.note = message.note;
        r.thumbPath = localThumb;
        r.fullPath = localFull;
        if (r.thumbPath.isEmpty()) prepareMedia(r);
    }
    emit dataChanged(index(row), index(row));
}

int MessagesModel::takeReplyTo()
{
    const int id = m_replyToId;
    if (m_replyToId) { m_replyToId = 0; emit replyChanged(); }
    return id;
}

void MessagesModel::sendAttachment(const QString &path, bool asPhoto, const QString &rawCaption)
{
    const QString caption = EmojiText::fromShortcodes(rawCaption);
    if (m_peer.isNull() || path.isEmpty()) return;
    if (m_hasNewer) jumpToEnd();   // same as send(): the pending row goes at the end
    // Taken before the upload starts and carried by it: the upload outlives the composer, and by
    // the time its last part is in, the reply bar has been closed - by the user or by this call.
    const int replyToId = takeReplyTo();
    const qint64 randomId = m_session->sendFile(m_peer, path, asPhoto, caption, replyToId, m_topicId);
    Row r;
    r.m.peer = m_peer;
    r.m.out = true;
    r.m.date = now();
    r.m.fromId = m_session->selfId();
    r.m.text = caption;              // show the caption straight away, under the attachment
    r.m.replyToId = replyToId;       // so the pending row shows the reply preview too
    r.randomId = randomId;
    r.pending = true;
    // Show the file being sent straight away, from the local copy.
    r.m.media.kind = asPhoto ? TgMedia::Photo : TgMedia::Document;
    r.m.media.fileName = QFileInfo(path).fileName();
    if (asPhoto) r.thumbPath = path;
    else r.fullPath = path;
    r.m.note = asPhoto ? tr("photo") : r.m.media.fileName;
    beginInsertRows(QModelIndex(), m_rows.size(), m_rows.size());
    m_rows.append(r);
    endInsertRows();
    emit countChanged();
    emit messageAppended();
}

void MessagesModel::onMessageFailed(const TgPeer &peer, qint64 randomId, const QString &error)
{
    if (peer != m_peer) return;
    int row = rowByRandomId(randomId);
    if (row < 0) return;
    m_rows[row].pending = false;
    m_rows[row].failed = true;
    emit dataChanged(index(row), index(row));
    emit sendFailed(tr("The message was not sent: %1").arg(error));
}

void MessagesModel::composing(const QString &text)
{
    if (m_peer.isNull() || peerIsChannel()) return;
    if (text.isEmpty()) {
        if (m_typingSent) { m_session->setTyping(m_peer, false); m_typingSent = false; }
        m_typingTimer->stop();
        return;
    }
    // Telegram shows "typing" for about six seconds per notification, so it is repeated
    // while the text keeps changing.
    if (!m_typingSent || m_typingSentAt.elapsed() > 4000) {
        m_session->setTyping(m_peer, true);
        m_typingSent = true;
        m_typingSentAt.restart();
    }
    m_typingTimer->start();
}

void MessagesModel::onTypingIdle()
{
    if (m_typingSent) { m_session->setTyping(m_peer, false); m_typingSent = false; }
}

void MessagesModel::setMuted(bool muted)
{
    if (!m_peer.isNull()) m_session->setMuted(m_peer, muted);
}

void MessagesModel::deleteMessage(int row, bool forEveryone)
{
    if (row < 0 || row >= m_rows.size()) return;
    int id = m_rows.at(row).m.id;
    if (id > 0) m_session->deleteMessages(m_peer, QList<int>() << id, forEveryone);
    beginRemoveRows(QModelIndex(), row, row);
    m_rows.removeAt(row);
    endRemoveRows();
    emit countChanged();
}

// -- secret (end-to-end) chats ---------------------------------------------------------------------

int MessagesModel::secretState() const
{
    return m_secretId ? m_session->secretChat(m_secretId).state : -1;
}

int MessagesModel::secretTtl() const
{
    return m_secretId ? m_session->secretChat(m_secretId).ttl : 0;
}

QString MessagesModel::secretKeyHex() const
{
    if (!m_secretId) return QString();
    QByteArray h = m_session->secretKeyHash(m_secretId);
    QString out;
    for (int i = 0; i < h.size(); ++i) {
        out += QString::fromLatin1("%1").arg(uchar(h.at(i)), 2, 16, QLatin1Char('0'));
        if (i % 2 == 1 && i + 1 < h.size()) out += QLatin1Char(' ');
    }
    return out.toUpper();
}

void MessagesModel::acceptSecret()
{
    if (m_secretId) m_session->acceptSecretChat(m_secretId);
}

void MessagesModel::discardSecret()
{
    if (m_secretId) m_session->discardSecretChat(m_secretId);
}

void MessagesModel::setSecretTtl(int seconds)
{
    if (m_secretId) m_session->setSecretTtl(m_secretId, seconds);
}

void MessagesModel::onSecretMessage(int id, qint64 randomId, const QString &text, int date, bool out, int ttl)
{
    if (id != m_secretId) return;
    Row r;
    r.m.text = text;
    r.m.out = out;
    r.m.date = date;
    r.m.fromId = out ? m_session->selfId() : m_peer.id;
    r.randomId = randomId;
    r.ttl = ttl;
    if (ttl > 0) {
        // Outgoing already started on send (session set it); an incoming one starts now that
        // it is on screen (the open chat).
        r.expiresAt = now() + ttl;
        if (!out) m_session->startSecretExpiry(id, randomId);
        m_burnTimer->start();
    }
    beginInsertRows(QModelIndex(), m_rows.size(), m_rows.size());
    m_rows.append(r);
    endInsertRows();
    emit countChanged();
    emit messageAppended();
}

void MessagesModel::onSecretExpired(int id, qint64 randomId)
{
    if (id != m_secretId) return;
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).randomId == randomId && m_rows.at(i).ttl > 0) {
            beginRemoveRows(QModelIndex(), i, i);
            m_rows.removeAt(i);
            endRemoveRows();
            emit countChanged();
            break;
        }
    }
    if (!anyBurning()) m_burnTimer->stop();
}

void MessagesModel::onBurnTick()
{
    bool any = false;
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).expiresAt > 0) {
            any = true;
            emit dataChanged(index(i), index(i));
        }
    }
    if (!any) m_burnTimer->stop();
}

bool MessagesModel::anyBurning() const
{
    for (int i = 0; i < m_rows.size(); ++i) if (m_rows.at(i).expiresAt > 0) return true;
    return false;
}

void MessagesModel::onSecretChatsChanged()
{
    if (m_secretId) emit peerChanged();   // state/ttl may have changed (accept/ready/ttl)
}
