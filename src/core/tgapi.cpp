// Symbigram - a Telegram client for Symbian Anna/Belle.
// Copyright (C) 2026 - GPL-3.0-or-later, see LICENSE.
#include "tgapi.h"
#include "textsafety.h"
#include "tlconstructors.h"
#include "tlwriter.h"

#include <QDateTime>
#include <QStringList>
#include <QtGlobal>

// -- TgPeer -------------------------------------------------------------------------------------------------

QString TgPeer::key() const
{
    const char *k = kind == User ? "user" : (kind == Chat ? "chat" : "channel");
    return QLatin1String(k) + QLatin1Char(':') + QString::number(id);
}

bool TgFolder::contains(const TgDialog &d, const TgPeerInfo &info, int now) const
{
    QString key = d.peer.key();
    // Named chats win over categories in both directions.
    if (exclude.contains(key)) return false;
    if (pinned.contains(key)) return true;
    if (include.contains(key)) return true;
    if (listedOnly) return false;                 // a shared folder is only what it names
    if (excludeArchived && d.archived) return false;
    if (excludeMuted && d.isMuted(now)) return false;
    if (excludeRead && d.unreadCount == 0) return false;
    // Category membership. Supergroups and channels are both "channel" on the wire and
    // cannot be told apart without the megagroup flag, so a folder asking for either takes
    // both rather than dropping chats the user sees elsewhere.
    if (d.peer.kind == TgPeer::Chat) return groups;
    if (d.peer.kind == TgPeer::Channel) return broadcasts || groups;
    if (info.isBot) return bots;
    if (info.isContact) return contacts;
    return nonContacts;
}

TgPeer TgPeer::fromKey(const QString &key)
{
    TgPeer p;
    int colon = key.indexOf(QLatin1Char(':'));
    if (colon < 0) return p;
    QString k = key.left(colon);
    p.kind = k == QLatin1String("chat") ? Chat : (k == QLatin1String("channel") ? Channel : User);
    p.id = key.mid(colon + 1).toLongLong();
    return p;
}

// -- TgPeerCache ---------------------------------------------------------------------------------------------

TgPeer TgPeerCache::withHash(const TgPeer &p) const
{
    if (p.accessHash != 0 || p.kind == TgPeer::Chat) return p;
    TgPeer r = p;
    if (m_infos.contains(p.key())) r.accessHash = m_infos.value(p.key()).peer.accessHash;
    return r;
}

QString TgPeerCache::title(const TgPeer &p) const
{
    // Capped here as well as where names are absorbed: a cache persisted by an older build still
    // holds whatever arrived then, and one stacked-mark name is enough to wedge the font server.
    // The check short-circuits on the first pass for names without marks, which is nearly all.
    if (m_infos.contains(p.key()))
        return TextSafety::limitCombiningMarks(m_infos.value(p.key()).title);
    return (p.kind == TgPeer::User ? TgApi::tr("user %1") : TgApi::tr("chat %1")).arg(p.id);
}

void TgPeerCache::absorb(const TlObject &response)
{
    if (response.isNull()) return;
    QVariantList users = response.vec("users");
    for (int i = 0; i < users.size(); ++i) absorbUser(TlSchema::toObject(users.at(i)));
    QVariantList chats = response.vec("chats");
    for (int i = 0; i < chats.size(); ++i) absorbChat(TlSchema::toObject(chats.at(i)));
}

void TgPeerCache::absorbUser(const TlObject &u)
{
    if (u.isNull() || !u.has("id")) return;
    qint64 id = u.longOr("id");
    TgPeerInfo info = m_infos.value(TgPeer(TgPeer::User, id).key());
    // A "min" user (flags.20) has a context-only access_hash; don't let it overwrite a real one.
    qint64 uhash = u.longOr("access_hash", info.peer.accessHash);
    if (u.flag("flags", 20) && info.peer.accessHash != 0) uhash = info.peer.accessHash;
    info.peer = TgPeer(TgPeer::User, id, uhash);
    if (u.ctor() == Tl::UserEmpty) {
        info.title = TgApi::tr("deleted account");
        info.isDeleted = true;
        insert(info.peer.key(), info);
        return;
    }
    // A "min" user (flags.20) carries incomplete fields; keep what a full one gave us.
    bool min = u.flag("flags", 20);
    // Capped here, at the one point every name enters the app: a display name may carry
    // unlimited combining marks, and stacking dozens of them can take down Symbian's
    // shared font server - the whole phone, not just us. See textsafety.h.
    if (u.has("first_name") || !min) info.firstName = TextSafety::limitCombiningMarks(u.str("first_name"));
    if (u.has("last_name") || !min) info.lastName = TextSafety::limitCombiningMarks(u.str("last_name"));
    if (u.has("username")) info.username = u.str("username");
    if (u.has("phone")) info.phone = u.str("phone");
    info.isSelf = u.flag("flags", 10);
    info.isContact = u.flag("flags", 11);
    info.isDeleted = u.flag("flags", 13);
    info.isBot = u.flag("flags", 14);
    QString name = (info.firstName + QLatin1Char(' ') + info.lastName).trimmed();
    if (name.isEmpty()) name = info.username;
    if (name.isEmpty()) name = info.isDeleted ? TgApi::tr("deleted account") : TgApi::tr("user %1").arg(id);
    info.title = name;
    if (u.has("status")) setUserStatusInfo(info, u.obj("status"));
    if (u.has("photo")) {
        TlObject photo = u.obj("photo");
        info.photoId = photo.ctor() == Tl::UserProfilePhoto ? photo.longOr("photo_id") : 0;
        info.photoDcId = photo.intOr("dc_id");
    } else if (!min) {
        info.photoId = 0;
    }
    insert(info.peer.key(), info);
}

void TgPeerCache::absorbChat(const TlObject &c)
{
    if (c.isNull() || !c.has("id")) return;
    qint64 id = c.longOr("id");
    bool channel = c.ctor() == Tl::Channel || c.ctor() == Tl::ChannelForbidden;
    TgPeer peer(channel ? TgPeer::Channel : TgPeer::Chat, id, c.longOr("access_hash"));
    TgPeerInfo info = m_infos.value(peer.key());
    // A "min" channel (flags.12) carries an access_hash that is valid only in the context it
    // arrived in (e.g. a forward or a mention from a chat you are not in); using it for getHistory
    // fails with CHANNEL_INVALID. Never let a min channel - or a hash-less object - overwrite a real
    // access_hash we already hold (from the dialog list). This is per-user, so only some users hit it.
    bool min = channel && c.flag("flags", 12);
    if (peer.accessHash == 0 || (min && info.peer.accessHash != 0)) peer.accessHash = info.peer.accessHash;
    info.peer = peer;
    QString title = c.str("title");
    info.title = title.isEmpty() ? TgApi::tr("chat %1").arg(id)
                                 : TextSafety::limitCombiningMarks(title);
    info.username = c.str("username");
    info.membersCount = c.intOr("participants_count", info.membersCount);
    info.isBroadcast = channel && c.flag("flags", 5) && !c.flag("flags", 8);
    info.isForum = channel && c.flag("flags", 30);   // organised into topics
    // flags.2 is "left" on both channel# and chat#. A min object (a forward or a mention from a
    // chat we are not in) carries only context-valid fields, so it must not overwrite what a full
    // object said - the same reasoning as the access_hash above. channelForbidden has no such bit
    // and cannot be joined anyway, so it leaves the value alone.
    if (!min && c.ctor() != Tl::ChannelForbidden) info.isLeft = c.flag("flags", 2);
    if (c.has("photo")) {
        TlObject photo = c.obj("photo");
        info.photoId = photo.ctor() == Tl::ChatPhoto ? photo.longOr("photo_id") : 0;
        info.photoDcId = photo.intOr("dc_id");
    }
    insert(peer.key(), info);
}

void TgPeerCache::protectOnly(const QSet<QString> &keys)
{
    // Anything that WAS protected and no longer is - a chat left, a channel deleted - was never
    // put in the eviction queue, because protected peers skip it on the way in. Queue it now, so
    // that every entry in the cache is either protected or evictable and there is no third state
    // that quietly accumulates.
    for (QSet<QString>::const_iterator it = m_protected.constBegin(); it != m_protected.constEnd(); ++it)
        if (!keys.contains(*it) && m_infos.contains(*it)) m_order.append(*it);
    m_protected = keys;
    evictIfNeeded();
}

void TgPeerCache::insert(const QString &key, const TgPeerInfo &info)
{
    // A peer we have not seen before, and that nothing is protecting, joins the back of the
    // eviction queue. Re-absorbing one that is already here only refreshes its fields: it must
    // NOT be queued twice, or the queue would outgrow the cache it is meant to bound.
    if (!m_infos.contains(key) && !m_protected.contains(key)) m_order.append(key);
    m_infos.insert(key, info);
    evictIfNeeded();
}

void TgPeerCache::evictIfNeeded()
{
    while (m_order.size() > KTransientLimit) {
        const QString key = m_order.takeFirst();
        // Leaving a key out of the queue without erasing it is how an entry graduates to
        // protected: it became a dialog, or turned out to be a contact or ourselves.
        if (m_protected.contains(key)) continue;
        QHash<QString, TgPeerInfo>::iterator it = m_infos.find(key);
        if (it == m_infos.end()) continue;
        if (it.value().isSelf || it.value().isContact) continue;
        m_infos.erase(it);
    }
}

void TgPeerCache::setUserStatusInfo(TgPeerInfo &info, const TlObject &status)
{
    switch (status.ctor()) {
    case Tl::UserStatusOnline: info.online = true; info.statusKind = 1; info.lastSeen = status.intOr("expires"); break;
    case Tl::UserStatusOffline: info.online = false; info.statusKind = 2; info.lastSeen = status.intOr("was_online"); break;
    case Tl::UserStatusRecently: info.online = false; info.statusKind = 3; break;
    case Tl::UserStatusLastWeek: info.online = false; info.statusKind = 4; break;
    case Tl::UserStatusLastMonth: info.online = false; info.statusKind = 5; break;
    case Tl::UserStatusEmpty: info.online = false; info.statusKind = 6; break;
    default: break;
    }
}

void TgPeerCache::setLeft(const TgPeer &p, bool left)
{
    const QString key = p.key();
    if (!m_infos.contains(key)) return;
    TgPeerInfo info = m_infos.value(key);
    if (info.isLeft == left) return;
    info.isLeft = left;
    insert(key, info);
}

void TgPeerCache::setUserStatus(qint64 userId, const TlObject &status)
{
    QString key = TgPeer(TgPeer::User, userId).key();
    if (!m_infos.contains(key)) return;
    TgPeerInfo info = m_infos.value(key);
    setUserStatusInfo(info, status);
    insert(key, info);
}

// -- TgQrLoginStep -------------------------------------------------------------------------------------------

QString TgQrLoginStep::url() const
{
    return token.isEmpty() ? QString() : QLatin1String("tg://login?token=") + TgApi::base64Url(token);
}

QString TgApi::base64Url(const QByteArray &data)
{
    QString s = QString::fromLatin1(data.toBase64());
    s.replace(QLatin1Char('+'), QLatin1Char('-'));
    s.replace(QLatin1Char('/'), QLatin1Char('_'));
    while (s.endsWith(QLatin1Char('='))) s.chop(1);
    return s;
}

// -- builders ------------------------------------------------------------------------------------------------

QByteArray TgApi::inputPeer(const TgPeer &p)
{
    TlWriter w(20);
    if (p.kind == TgPeer::Chat) w.writeConstructor(Tl::InputPeerChat).writeLong(p.id);
    else if (p.kind == TgPeer::Channel) w.writeConstructor(Tl::InputPeerChannel).writeLong(p.id).writeLong(p.accessHash);
    else w.writeConstructor(Tl::InputPeerUser).writeLong(p.id).writeLong(p.accessHash);
    return w.toByteArray();
}

QByteArray TgApi::inputPeerSelf() { TlWriter w(4); w.writeConstructor(Tl::InputPeerSelf); return w.toByteArray(); }
QByteArray TgApi::inputPeerEmpty() { TlWriter w(4); w.writeConstructor(Tl::InputPeerEmpty); return w.toByteArray(); }

QByteArray TgApi::inputChannel(const TgPeer &p)
{
    TlWriter w(20);
    w.writeConstructor(Tl::InputChannel).writeLong(p.id).writeLong(p.accessHash);
    return w.toByteArray();
}

QByteArray TgApi::helpGetNearestDc() { TlWriter w(4); w.writeConstructor(Tl::HelpGetNearestDc); return w.toByteArray(); }

QByteArray TgApi::exportLoginToken(int apiId, const QString &apiHash)
{
    TlWriter w(64);
    w.writeConstructor(Tl::AuthExportLoginToken).writeInt(apiId).writeString(apiHash).writeConstructor(Tl::Vector).writeInt(0);
    return w.toByteArray();
}

QByteArray TgApi::importLoginToken(const QByteArray &token)
{
    TlWriter w(token.size() + 16);
    w.writeConstructor(Tl::AuthImportLoginToken).writeBytes(token);
    return w.toByteArray();
}

QByteArray TgApi::authSendCode(const QString &phone, int apiId, const QString &apiHash)
{
    // codeSettings with flags=0: a plain SMS/app code, no flash-call or firebase tricks.
    TlWriter w(96);
    w.writeConstructor(Tl::AuthSendCode).writeString(phone).writeInt(apiId).writeString(apiHash)
     .writeConstructor(Tl::CodeSettings).writeInt(0);
    return w.toByteArray();
}

QByteArray TgApi::authSignIn(const QString &phone, const QString &phoneCodeHash, const QString &code)
{
    // flags bit 0 = phone_code is present (we always send the typed code).
    TlWriter w(96);
    w.writeConstructor(Tl::AuthSignIn).writeInt(1).writeString(phone).writeString(phoneCodeHash).writeString(code);
    return w.toByteArray();
}

QByteArray TgApi::authResendCode(const QString &phone, const QString &phoneCodeHash)
{
    // flags=0: no reason string.
    TlWriter w(64);
    w.writeConstructor(Tl::AuthResendCode).writeInt(0).writeString(phone).writeString(phoneCodeHash);
    return w.toByteArray();
}

QByteArray TgApi::accountGetPassword() { TlWriter w(4); w.writeConstructor(Tl::AccountGetPassword); return w.toByteArray(); }

QByteArray TgApi::authCheckPassword(qint64 srpId, const QByteArray &a, const QByteArray &m1)
{
    TlWriter w(600);
    w.writeConstructor(Tl::AuthCheckPassword).writeConstructor(Tl::InputCheckPasswordSrp).writeLong(srpId).writeBytes(a).writeBytes(m1);
    return w.toByteArray();
}

QByteArray TgApi::authLogOut() { TlWriter w(4); w.writeConstructor(Tl::AuthLogOut); return w.toByteArray(); }

QByteArray TgApi::usersGetSelf()
{
    TlWriter w(16);
    w.writeConstructor(Tl::UsersGetUsers).writeConstructor(Tl::Vector).writeInt(1).writeConstructor(Tl::InputUserSelf);
    return w.toByteArray();
}

QByteArray TgApi::usersGetUser(const TgPeer &user)
{
    TlWriter w(32);
    w.writeConstructor(Tl::UsersGetUsers).writeConstructor(Tl::Vector).writeInt(1)
     .writeConstructor(Tl::InputUser).writeLong(user.id).writeLong(user.accessHash);
    return w.toByteArray();
}

QByteArray TgApi::getDialogs(int offsetDate, int offsetId, const TgPeer &offsetPeer, int limit, int folderId)
{
    // folder_id is always sent (bit 1): 0 is the main list (excludes the Archive), 1 is the
    // Archive. Leaving it out asks for every folder at once and mixes the archived chats in.
    TlWriter w(64);
    w.writeConstructor(Tl::MessagesGetDialogs).writeInt(1 << 1).writeInt(folderId)
     .writeInt(offsetDate).writeInt(offsetId)
     .writeRaw(offsetPeer.isNull() ? inputPeerEmpty() : inputPeer(offsetPeer))
     .writeInt(limit).writeLong(0);
    return w.toByteArray();
}

QByteArray TgApi::getDialogFilters()
{
    TlWriter w(4);
    w.writeConstructor(Tl::MessagesGetDialogFilters);
    return w.toByteArray();
}

QByteArray TgApi::getHistory(const TgPeer &peer, int offsetId, int limit, int addOffset)
{
    // A negative add_offset returns messages NEWER than offset_id as well, which is how a page
    // centred on one message (jumping to a t.me link) is fetched.
    TlWriter w(64);
    w.writeConstructor(Tl::MessagesGetHistory).writeRaw(inputPeer(peer))
     .writeInt(offsetId).writeInt(0).writeInt(addOffset).writeInt(limit).writeInt(0).writeInt(0).writeLong(0);
    return w.toByteArray();
}

/// The inputReplyToMessage both sendMessage and sendMedia carry, or nothing when there is no
/// reply and no topic. reply_to is flags.0 in sendMessage AND in sendMedia, so the same bytes and
/// the same flag serve both - which is the point of having one writer: a reply that works for
/// text and silently vanishes for a photo is exactly the bug this replaced.
static QByteArray inputReplyTo(int replyToId, int topMsgId)
{
    if (!replyToId && !topMsgId) return QByteArray();
    // reply_to_msg_id is always written; top_msg_id (flags.0) places the message in a forum
    // topic. Posting to a topic with no specific reply targets the topic root.
    const int replyMsg = replyToId ? replyToId : topMsgId;
    TlWriter w(16);
    w.writeConstructor(Tl::InputReplyToMessage).writeInt(topMsgId ? 1 : 0).writeInt(replyMsg);
    if (topMsgId) w.writeInt(topMsgId);
    return w.toByteArray();
}

QByteArray TgApi::sendMessage(const TgPeer &peer, const QString &text, qint64 randomId, int replyToId, int topMsgId)
{
    const QByteArray replyTo = inputReplyTo(replyToId, topMsgId);
    TlWriter w(text.size() * 3 + 64);
    w.writeConstructor(Tl::MessagesSendMessage).writeInt(replyTo.isEmpty() ? 0 : 1).writeRaw(inputPeer(peer));
    if (!replyTo.isEmpty()) w.writeRaw(replyTo);
    w.writeString(text).writeLong(randomId);
    return w.toByteArray();
}

QByteArray TgApi::getForumTopics(const TgPeer &peer, int offsetDate, int offsetId, int offsetTopic, int limit)
{
    // messages.getForumTopics#3ba47bff flags=# peer q:flags.0?string offset_date offset_id offset_topic limit
    TlWriter w(64);
    w.writeConstructor(Tl::MessagesGetForumTopics).writeInt(0).writeRaw(inputPeer(peer))
     .writeInt(offsetDate).writeInt(offsetId).writeInt(offsetTopic).writeInt(limit);
    return w.toByteArray();
}

QByteArray TgApi::getReplies(const TgPeer &peer, int topicId, int offsetId, int limit, int addOffset)
{
    // messages.getReplies#22ddd30c peer msg_id offset_id offset_date add_offset limit max_id min_id hash
    TlWriter w(64);
    w.writeConstructor(Tl::MessagesGetReplies).writeRaw(inputPeer(peer)).writeInt(topicId)
     .writeInt(offsetId).writeInt(0).writeInt(addOffset).writeInt(limit).writeInt(0).writeInt(0).writeLong(0);
    return w.toByteArray();
}

QByteArray TgApi::getDiscussionMessage(const TgPeer &peer, int msgId)
{
    // messages.getDiscussionMessage#446972fd peer:InputPeer msg_id:int = messages.DiscussionMessage
    TlWriter w(48);
    w.writeConstructor(Tl::MessagesGetDiscussionMessage).writeRaw(inputPeer(peer)).writeInt(msgId);
    return w.toByteArray();
}

bool TgApi::readDiscussionMessage(const TlObject &o, TgPeer *group, int *rootId)
{
    // messages.discussionMessage#a6341782 flags messages:Vector<Message> ... chats users
    //
    // The vector holds the thread's root as it exists in the DISCUSSION GROUP, not in the
    // channel, so both the peer to open and the id to page from come from the message itself.
    // (There can be more than one when a post was forwarded into several threads; the first is
    // the one the server considers the answer.)
    const QVariantList msgs = o.vec("messages");
    for (int i = 0; i < msgs.size(); ++i) {
        const TlObject m = TlSchema::toObject(msgs.at(i));
        if (!m.has("peer_id")) continue;
        const TgPeer p = readPeer(m.obj("peer_id"));
        const int id = m.intOr("id");
        if (p.isNull() || id <= 0) continue;
        if (group) *group = p;
        if (rootId) *rootId = id;
        return true;
    }
    return false;
}

QByteArray TgApi::readDiscussion(const TgPeer &peer, int topicId, int readMaxId)
{
    // messages.readDiscussion#f731a9f4 peer msg_id(=topic root) read_max_id
    TlWriter w(48);
    w.writeConstructor(Tl::MessagesReadDiscussion).writeRaw(inputPeer(peer)).writeInt(topicId).writeInt(readMaxId);
    return w.toByteArray();
}

QByteArray TgApi::blockUser(const TgPeer &peer)
{
    // contacts.block#2e2e8734 flags=# my_stories_from:flags.0?true id:InputPeer
    TlWriter w(48);
    w.writeConstructor(Tl::ContactsBlock).writeInt(0).writeRaw(inputPeer(peer));
    return w.toByteArray();
}

QByteArray TgApi::sendReaction(const TgPeer &peer, int msgId, const QString &emoticon)
{
    // messages.sendReaction#d30d78d4 flags big:1 add_to_recent:2 peer msg_id reaction:flags.0?Vector<Reaction>
    // Leaving the reaction vector out clears whatever we had chosen.
    const bool has = !emoticon.isEmpty();
    TlWriter w(64 + emoticon.size() * 3);
    w.writeConstructor(Tl::MessagesSendReaction).writeInt(has ? ((1 << 0) | (1 << 2)) : 0)
     .writeRaw(inputPeer(peer)).writeInt(msgId);
    if (has)
        w.writeConstructor(Tl::Vector).writeInt(1)
         .writeConstructor(Tl::ReactionEmoji).writeString(emoticon);
    return w.toByteArray();
}

QList<TgReaction> TgApi::readReactions(const TlObject &o)
{
    QList<TgReaction> out;
    QVariantList list = o.vec("results");
    for (int i = 0; i < list.size(); ++i) {
        TlObject rc = TlSchema::toObject(list.at(i));
        TlObject r = rc.obj("reaction");
        if (r.ctor() != Tl::ReactionEmoji) continue;   // custom-emoji reactions cannot be drawn here
        TgReaction tr;
        tr.emoticon = r.str("emoticon");
        tr.count = rc.intOr("count");
        tr.chosen = rc.has("chosen_order");
        if (!tr.emoticon.isEmpty() && tr.count > 0) out.append(tr);
    }
    return out;
}

QList<TgForumTopic> TgApi::readForumTopics(const TlObject &o)
{
    QList<TgForumTopic> topics;
    QVariantList list = o.vec("topics");
    for (int i = 0; i < list.size(); ++i) {
        TlObject t = TlSchema::toObject(list.at(i));
        if (t.ctor() != Tl::ForumTopic) continue;    // skip forumTopicDeleted
        TgForumTopic ft;
        ft.id = t.intOr("id");
        ft.title = t.str("title");
        ft.iconColor = t.intOr("icon_color");
        ft.iconEmojiId = t.longOr("icon_emoji_id");
        ft.topMessage = t.intOr("top_message");
        ft.unreadCount = t.intOr("unread_count");
        ft.closed = t.flag("flags", 2);
        ft.pinned = t.flag("flags", 3);
        ft.hidden = t.flag("flags", 6);
        if (t.has("notify_settings")) {
            int mu = t.obj("notify_settings").intOr("mute_until");
            ft.muted = mu > int(QDateTime::currentDateTime().toTime_t());
        }
        topics.append(ft);
    }
    return topics;
}

QByteArray TgApi::editMessage(const TgPeer &peer, int msgId, const QString &text)
{
    // flags bit 11 = the message text is present (we only ever change the text/caption).
    TlWriter w(text.size() * 3 + 64);
    w.writeConstructor(Tl::MessagesEditMessage).writeInt(1 << 11).writeRaw(inputPeer(peer)).writeInt(msgId).writeString(text);
    return w.toByteArray();
}

QByteArray TgApi::forwardMessages(const TgPeer &fromPeer, const QList<qint32> &ids,
                                  const QList<qint64> &randomIds, const TgPeer &toPeer)
{
    // messages.forwardMessages#13704a7c flags=# from_peer id:Vector<int> random_id:Vector<long>
    // to_peer ...  Every extra (silent, drop_author, reply_to, schedule_date, ...) is flag-gated,
    // so a plain forward is just the four required fields with flags = 0.
    TlWriter w(64 + ids.size() * 4 + randomIds.size() * 8);
    w.writeConstructor(Tl::MessagesForwardMessages).writeInt(0).writeRaw(inputPeer(fromPeer))
     .writeVectorOfInt(ids).writeVectorOfLong(randomIds).writeRaw(inputPeer(toPeer));
    return w.toByteArray();
}

QByteArray TgApi::readHistory(const TgPeer &peer, int maxId)
{
    TlWriter w(32);
    if (peer.kind == TgPeer::Channel) w.writeConstructor(Tl::ChannelsReadHistory).writeRaw(inputChannel(peer)).writeInt(maxId);
    else w.writeConstructor(Tl::MessagesReadHistory).writeRaw(inputPeer(peer)).writeInt(maxId);
    return w.toByteArray();
}

QByteArray TgApi::setTyping(const TgPeer &peer, bool typing)
{
    TlWriter w(32);
    w.writeConstructor(Tl::MessagesSetTyping).writeInt(0).writeRaw(inputPeer(peer))
     .writeConstructor(typing ? Tl::SendMessageTypingAction : Tl::SendMessageCancelAction);
    return w.toByteArray();
}

QByteArray TgApi::updateStatus(bool online)
{
    TlWriter w(8);
    w.writeConstructor(Tl::AccountUpdateStatus).writeBool(!online);      // the field is "offline"
    return w.toByteArray();
}

QByteArray TgApi::updatesGetState() { TlWriter w(4); w.writeConstructor(Tl::UpdatesGetState); return w.toByteArray(); }

QByteArray TgApi::updatesGetDifference(const TgUpdateState &state)
{
    TlWriter w(24);
    w.writeConstructor(Tl::UpdatesGetDifference).writeInt(0).writeInt(state.pts).writeInt(state.date).writeInt(state.qts);
    return w.toByteArray();
}

QByteArray TgApi::resolveUsername(const QString &username)
{
    TlWriter w(64);
    w.writeConstructor(Tl::ContactsResolveUsername).writeInt(0).writeString(username);
    return w.toByteArray();
}

QByteArray TgApi::resolvePhone(const QString &phone)
{
    TlWriter w(32);
    w.writeConstructor(Tl::ContactsResolvePhone).writeString(phone);
    return w.toByteArray();
}

QByteArray TgApi::contactsSearch(const QString &query, int limit)
{
    TlWriter w(64);
    w.writeConstructor(Tl::ContactsSearch).writeInt(0).writeString(query).writeInt(limit);
    return w.toByteArray();
}

QByteArray TgApi::contactsGetContacts()
{
    TlWriter w(16);
    w.writeConstructor(Tl::ContactsGetContacts).writeLong(0);
    return w.toByteArray();
}

QByteArray TgApi::deleteHistory(const TgPeer &peer, bool justClear, bool revoke)
{
    TlWriter w(32);
    int flags = (justClear ? 1 : 0) | (revoke ? 2 : 0);
    w.writeConstructor(Tl::MessagesDeleteHistory).writeInt(flags).writeRaw(inputPeer(peer)).writeInt(0);
    return w.toByteArray();
}

QByteArray TgApi::deleteChatUser(qint64 chatId, bool revoke)
{
    TlWriter w(24);
    w.writeConstructor(Tl::MessagesDeleteChatUser).writeInt(revoke ? 1 : 0).writeLong(chatId)
     .writeConstructor(Tl::InputUserSelf);
    return w.toByteArray();
}

QByteArray TgApi::leaveChannel(const TgPeer &channel)
{
    TlWriter w(24);
    w.writeConstructor(Tl::ChannelsLeaveChannel).writeRaw(inputChannel(channel));
    return w.toByteArray();
}

// channels.joinChannel#24b524c5, messages.checkChatInvite#3eadb1bb and
// messages.importChatInvite#6c50051c. The first and last are absent from the generated schema
// table, so their ids were recomputed from the TL signature (a constructor id is the CRC32 of the
// normalised line) and the method was validated against ids the table does carry - leaveChannel,
// checkChatInvite, getFullChannel, deleteChannel, chatInviteAlready and chatInvitePeek all come
// out exactly as generated. Writing a request needs only the id; the replies are Updates and
// ChatInvite, both of which the table does describe.
QByteArray TgApi::joinChannel(const TgPeer &channel)
{
    TlWriter w(24);
    w.writeConstructor(Tl::ChannelsJoinChannel).writeRaw(inputChannel(channel));
    return w.toByteArray();
}

QByteArray TgApi::checkChatInvite(const QString &inviteHash)
{
    TlWriter w(40);
    w.writeConstructor(Tl::MessagesCheckChatInvite).writeString(inviteHash);
    return w.toByteArray();
}

QByteArray TgApi::importChatInvite(const QString &inviteHash)
{
    TlWriter w(40);
    w.writeConstructor(Tl::MessagesImportChatInvite).writeString(inviteHash);
    return w.toByteArray();
}

QByteArray TgApi::editPeerFolders(const TgPeer &peer, int folderId)
{
    TlWriter fp(32);
    fp.writeConstructor(Tl::InputFolderPeer).writeRaw(inputPeer(peer)).writeInt(folderId);
    TlWriter w(48);
    w.writeConstructor(Tl::FoldersEditPeerFolders).writeConstructor(Tl::Vector).writeInt(1).writeRaw(fp.toByteArray());
    return w.toByteArray();
}

QByteArray TgApi::updateDialogFilter(const QByteArray &filter, int id)
{
    TlWriter w(filter.size() + 16);
    // flags.0 set: the filter is present (an absent filter would delete it).
    w.writeConstructor(Tl::MessagesUpdateDialogFilter).writeInt(1).writeInt(id).writeRaw(filter);
    return w.toByteArray();
}

QByteArray TgApi::deleteMessages(const TgPeer &peer, const QList<int> &ids, bool revoke)
{
    TlWriter w(32 + ids.size() * 4);
    if (peer.kind == TgPeer::Channel) w.writeConstructor(Tl::ChannelsDeleteMessages).writeRaw(inputChannel(peer));
    else w.writeConstructor(Tl::MessagesDeleteMessages).writeInt(revoke ? 1 : 0);
    w.writeVectorOfInt(ids);
    return w.toByteArray();
}

QByteArray TgApi::updateNotifySettings(const TgPeer &peer, bool muted, int topicId)
{
    TlWriter w(64);
    w.writeConstructor(Tl::AccountUpdateNotifySettings);
    // A whole peer, or one forum topic of it.
    if (topicId) w.writeConstructor(Tl::InputNotifyForumTopic).writeRaw(inputPeer(peer)).writeInt(topicId);
    else w.writeConstructor(Tl::InputNotifyPeer).writeRaw(inputPeer(peer));
    w.writeConstructor(Tl::InputPeerNotifySettings).writeInt(1 << 2).writeInt(muted ? 0x7fffffff : 0);
    return w.toByteArray();
}

QByteArray TgApi::getFile(const QByteArray &location, qint64 offset, int limit)
{
    TlWriter w(location.size() + 24);
    w.writeConstructor(Tl::UploadGetFile).writeInt(0).writeRaw(location).writeLong(offset).writeInt(limit);
    return w.toByteArray();
}

QByteArray TgApi::fileLocation(const TgMedia &media, const QString &sizeType)
{
    TlWriter w(64);
    w.writeConstructor(media.kind == TgMedia::Photo ? Tl::InputPhotoFileLocation : Tl::InputDocumentFileLocation)
     .writeLong(media.id).writeLong(media.accessHash).writeBytes(media.fileReference).writeString(sizeType);
    return w.toByteArray();
}

QByteArray TgApi::peerPhotoLocation(const TgPeer &peer, qint64 photoId)
{
    TlWriter w(48);
    w.writeConstructor(Tl::InputPeerPhotoFileLocation).writeInt(0).writeRaw(inputPeer(peer)).writeLong(photoId);
    return w.toByteArray();
}

QByteArray TgApi::saveFilePart(qint64 fileId, int part, int totalParts, bool big, const QByteArray &bytes)
{
    TlWriter w(bytes.size() + 32);
    if (big) w.writeConstructor(Tl::UploadSaveBigFilePart).writeLong(fileId).writeInt(part).writeInt(totalParts).writeBytes(bytes);
    else w.writeConstructor(Tl::UploadSaveFilePart).writeLong(fileId).writeInt(part).writeBytes(bytes);
    return w.toByteArray();
}

QByteArray TgApi::sendUploadedVoice(const TgPeer &peer, qint64 fileId, int parts, bool big, const QString &fileName,
                                    int durationSec, const QByteArray &waveform, qint64 randomId,
                                    int replyToId, int topMsgId)
{
    TlWriter file(64);
    if (big) file.writeConstructor(Tl::InputFileBig).writeLong(fileId).writeInt(parts).writeString(fileName);
    else file.writeConstructor(Tl::InputFile).writeLong(fileId).writeInt(parts).writeString(fileName).writeString(QString());

    // documentAttributeAudio with the voice flag (10) and the waveform (flag 2).
    TlWriter attr(waveform.size() + 32);
    attr.writeConstructor(Tl::DocumentAttributeAudio).writeInt((1 << 10) | (1 << 2)).writeInt(durationSec).writeBytes(waveform);

    TlWriter media(attr.length() + 64);
    media.writeConstructor(Tl::InputMediaUploadedDocument).writeInt(0)
         .writeRaw(file.toByteArray()).writeString(QLatin1String("audio/ogg"))
         .writeConstructor(Tl::Vector).writeInt(1).writeRaw(attr.toByteArray());

    const QByteArray replyTo = inputReplyTo(replyToId, topMsgId);
    TlWriter w(media.length() + 96);
    w.writeConstructor(Tl::MessagesSendMedia).writeInt(replyTo.isEmpty() ? 0 : 1).writeRaw(inputPeer(peer));
    if (!replyTo.isEmpty()) w.writeRaw(replyTo);
    w.writeRaw(media.toByteArray()).writeString(QString()).writeLong(randomId);
    return w.toByteArray();
}

QByteArray TgApi::sendUploadedMedia(const TgPeer &peer, qint64 fileId, int parts, bool big, const QString &fileName,
                                    bool asPhoto, const QString &mimeType, const QString &caption, qint64 randomId,
                                    int replyToId, int topMsgId)
{
    TlWriter file(64);
    if (big) file.writeConstructor(Tl::InputFileBig).writeLong(fileId).writeInt(parts).writeString(fileName);
    else file.writeConstructor(Tl::InputFile).writeLong(fileId).writeInt(parts).writeString(fileName).writeString(QString());

    TlWriter media(160);
    if (asPhoto) {
        media.writeConstructor(Tl::InputMediaUploadedPhoto).writeInt(0).writeRaw(file.toByteArray());
    } else {
        media.writeConstructor(Tl::InputMediaUploadedDocument).writeInt(1 << 4)      // force_file
             .writeRaw(file.toByteArray()).writeString(mimeType)
             .writeConstructor(Tl::Vector).writeInt(1)
             .writeConstructor(Tl::DocumentAttributeFilename).writeString(fileName);
    }
    const QByteArray replyTo = inputReplyTo(replyToId, topMsgId);
    TlWriter w(media.length() + 96);
    w.writeConstructor(Tl::MessagesSendMedia).writeInt(replyTo.isEmpty() ? 0 : 1).writeRaw(inputPeer(peer));
    if (!replyTo.isEmpty()) w.writeRaw(replyTo);
    w.writeRaw(media.toByteArray()).writeString(caption).writeLong(randomId);
    return w.toByteArray();
}

QByteArray TgApi::inputUser(const TgPeer &user)
{
    TlWriter w(20);
    w.writeConstructor(Tl::InputUser).writeLong(user.id).writeLong(user.accessHash);
    return w.toByteArray();
}

QByteArray TgApi::getDhConfig(int version, int randomLength)
{
    TlWriter w(12);
    w.writeConstructor(Tl::MessagesGetDhConfig).writeInt(version).writeInt(randomLength);
    return w.toByteArray();
}

QByteArray TgApi::requestEncryption(const TgPeer &user, int randomId, const QByteArray &gA)
{
    TlWriter w(gA.size() + 32);
    w.writeConstructor(Tl::MessagesRequestEncryption).writeRaw(inputUser(user)).writeInt(randomId).writeBytes(gA);
    return w.toByteArray();
}

namespace
{
    QByteArray inputEncryptedChat(int chatId, qint64 accessHash)
    {
        TlWriter w(16);
        w.writeConstructor(Tl::InputEncryptedChat).writeInt(chatId).writeLong(accessHash);
        return w.toByteArray();
    }
}

QByteArray TgApi::acceptEncryption(int chatId, qint64 accessHash, const QByteArray &gB, qint64 fingerprint)
{
    TlWriter w(gB.size() + 32);
    w.writeConstructor(Tl::MessagesAcceptEncryption).writeRaw(inputEncryptedChat(chatId, accessHash)).writeBytes(gB).writeLong(fingerprint);
    return w.toByteArray();
}

QByteArray TgApi::sendEncrypted(int chatId, qint64 accessHash, qint64 randomId, const QByteArray &data)
{
    TlWriter w(data.size() + 32);
    w.writeConstructor(Tl::MessagesSendEncrypted).writeInt(0).writeRaw(inputEncryptedChat(chatId, accessHash)).writeLong(randomId).writeBytes(data);
    return w.toByteArray();
}

QByteArray TgApi::sendEncryptedService(int chatId, qint64 accessHash, qint64 randomId, const QByteArray &data)
{
    TlWriter w(data.size() + 32);
    w.writeConstructor(Tl::MessagesSendEncryptedService).writeRaw(inputEncryptedChat(chatId, accessHash)).writeLong(randomId).writeBytes(data);
    return w.toByteArray();
}

QByteArray TgApi::discardEncryption(int chatId)
{
    TlWriter w(12);
    w.writeConstructor(Tl::MessagesDiscardEncryption).writeInt(0).writeInt(chatId);
    return w.toByteArray();
}

QByteArray TgApi::readEncryptedHistory(int chatId, qint64 accessHash, int maxDate)
{
    TlWriter w(24);
    w.writeConstructor(Tl::MessagesReadEncryptedHistory).writeRaw(inputEncryptedChat(chatId, accessHash)).writeInt(maxDate);
    return w.toByteArray();
}

QByteArray TgApi::exportAuthorization(int dcId)
{
    TlWriter w(8);
    w.writeConstructor(Tl::AuthExportAuthorization).writeInt(dcId);
    return w.toByteArray();
}

QByteArray TgApi::importAuthorization(qint64 id, const QByteArray &bytes)
{
    TlWriter w(bytes.size() + 16);
    w.writeConstructor(Tl::AuthImportAuthorization).writeLong(id).writeBytes(bytes);
    return w.toByteArray();
}

QString TgApi::mimeTypeFor(const QString &fileName)
{
    QString ext = fileName.section(QLatin1Char('.'), -1).toLower();
    if (ext == QLatin1String("jpg") || ext == QLatin1String("jpeg")) return QLatin1String("image/jpeg");
    if (ext == QLatin1String("png")) return QLatin1String("image/png");
    if (ext == QLatin1String("gif")) return QLatin1String("image/gif");
    if (ext == QLatin1String("bmp")) return QLatin1String("image/bmp");
    if (ext == QLatin1String("mp4")) return QLatin1String("video/mp4");
    if (ext == QLatin1String("3gp")) return QLatin1String("video/3gpp");
    if (ext == QLatin1String("mp3")) return QLatin1String("audio/mpeg");
    if (ext == QLatin1String("aac")) return QLatin1String("audio/aac");
    if (ext == QLatin1String("amr")) return QLatin1String("audio/amr");
    if (ext == QLatin1String("txt")) return QLatin1String("text/plain");
    if (ext == QLatin1String("pdf")) return QLatin1String("application/pdf");
    if (ext == QLatin1String("zip")) return QLatin1String("application/zip");
    if (ext == QLatin1String("sis") || ext == QLatin1String("sisx")) return QLatin1String("x-epoc/x-sisx-app");
    return QLatin1String("application/octet-stream");
}

// -- readers -------------------------------------------------------------------------------------------------

TgQrLoginStep TgApi::readLoginToken(const TlObject &o)
{
    TgQrLoginStep step;
    if (o.ctor() == Tl::AuthLoginToken) {
        step.status = TgQrLoginStep::ShowToken;
        step.token = o.bytes("token");
        step.expires = o.intOr("expires");
    } else if (o.ctor() == Tl::AuthLoginTokenMigrateTo) {
        step.status = TgQrLoginStep::Migrate;
        step.dcId = o.intOr("dc_id");
        step.token = o.bytes("token");
    } else if (o.ctor() == Tl::AuthLoginTokenSuccess) {
        step.status = TgQrLoginStep::Success;
    } else {
        throw TlException(QString::fromLatin1("unexpected auth.LoginToken 0x%1").arg(o.ctor(), 8, 16, QLatin1Char('0')));
    }
    return step;
}

TgUpdateState TgApi::readState(const TlObject &o)
{
    TgUpdateState s;
    s.pts = o.intOr("pts");
    s.qts = o.intOr("qts");
    s.date = o.intOr("date");
    s.seq = o.intOr("seq");
    return s;
}

TgPeer TgApi::readPeer(const TlObject &peer)
{
    if (peer.ctor() == Tl::PeerUser) return TgPeer(TgPeer::User, peer.longOr("user_id"));
    if (peer.ctor() == Tl::PeerChat) return TgPeer(TgPeer::Chat, peer.longOr("chat_id"));
    if (peer.ctor() == Tl::PeerChannel) return TgPeer(TgPeer::Channel, peer.longOr("channel_id"));
    return TgPeer();
}

namespace
{
    QString clock(int seconds)
    {
        return QString::fromLatin1("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
    }
}

QString TgApi::describeMedia(const TlObject &media)
{
    switch (media.ctor()) {
    case Tl::MessageMediaPhoto: return media.has("video") ? tr("video") : tr("photo");
    case Tl::MessageMediaGeo:
    case Tl::MessageMediaGeoLive: {
        TlObject g = media.obj("geo");
        if (g.ctor() == Tl::GeoPoint)
            return tr("location %1, %2").arg(g.doubleOr("lat"), 0, 'f', 5).arg(g.doubleOr("long"), 0, 'f', 5);
        return tr("location");
    }
    case Tl::MessageMediaVenue: return tr("location: %1").arg(media.str("title"));
    case Tl::MessageMediaContact: return tr("contact: %1 %2 %3").arg(media.str("first_name"), media.str("last_name"), media.str("phone_number")).simplified();
    case Tl::MessageMediaWebPage: return QString();          // a link preview: the text itself carries the link
    case Tl::MessageMediaPoll: {
        TlObject poll = media.obj("poll");
        TlObject q = poll.obj("question");
        return tr("poll: %1").arg(q.str("text"));
    }
    case Tl::MessageMediaDice: return tr("dice: %1").arg(media.intOr("value"));
    case Tl::MessageMediaGame: return tr("game");
    case Tl::MessageMediaInvoice: return tr("invoice");
    case Tl::MessageMediaStory: return tr("story");
    case Tl::MessageMediaDocument: {
        TlObject doc = media.obj("document");
        if (doc.isNull() || doc.ctor() != Tl::Document) return tr("file");
        QString fileName, sticker;
        int duration = 0;
        bool voice = false, video = false, round = false, animated = false, audio = false, image = false;
        QVariantList attrs = doc.vec("attributes");
        for (int i = 0; i < attrs.size(); ++i) {
            TlObject a = TlSchema::toObject(attrs.at(i));
            if (a.ctor() == Tl::DocumentAttributeFilename) fileName = a.str("file_name");
            else if (a.ctor() == Tl::DocumentAttributeSticker) sticker = a.str("alt");
            else if (a.ctor() == Tl::DocumentAttributeAnimated) animated = true;
            else if (a.ctor() == Tl::DocumentAttributeImageSize) image = true;
            else if (a.ctor() == Tl::DocumentAttributeVideo) { video = true; duration = int(a.doubleOr("duration")); round = a.flag("flags", 0); }
            else if (a.ctor() == Tl::DocumentAttributeAudio) { audio = true; duration = a.intOr("duration"); voice = a.flag("flags", 10); }
        }
        if (!sticker.isEmpty() || doc.str("mime_type") == QLatin1String("image/webp") || doc.str("mime_type") == QLatin1String("application/x-tgsticker"))
            return sticker.isEmpty() ? tr("sticker") : tr("sticker %1").arg(sticker);
        if (voice) return duration ? tr("voice message %1").arg(clock(duration)) : tr("voice message");
        if (round) return duration ? tr("video message %1").arg(clock(duration)) : tr("video message");
        if (animated) return tr("GIF");
        if (video) return duration ? tr("video %1").arg(clock(duration)) : tr("video");
        if (audio) return duration ? tr("audio %1").arg(clock(duration)) : tr("audio");
        if (image && fileName.isEmpty()) return tr("image");
        qint64 size = doc.longOr("size");
        QString sizeText = size >= 1048576 ? tr("%1 MB").arg(double(size) / 1048576.0, 0, 'f', 1)
                         : (size >= 1024 ? tr("%1 KB").arg(int(size / 1024)) : tr("%1 B").arg(size));
        return tr("file: %1 (%2)").arg(fileName.isEmpty() ? doc.str("mime_type") : fileName, sizeText);
    }
    case Tl::MessageMediaPaidMedia: {
        // A post whose pictures are behind a Stars paywall. The thumbnails come as
        // messageExtendedMediaPreview until it is bought, which is not something this client can
        // do, so the price and the count are the whole of what there is to say.
        const int n = media.vec("extended_media").size();
        const qint64 stars = media.longOr("stars_amount");
        if (n > 1) return tr("paid post: %1 items, %2 stars").arg(n).arg(stars);
        return tr("paid post: %1 stars").arg(stars);
    }
    case Tl::MessageMediaGiveaway: {
        // A prize draw. quantity is how many prizes; months (Premium) or stars says what they
        // are, and prize_description is the channel's own wording when it set one.
        const QString extra = media.str("prize_description");
        const int quantity = media.intOr("quantity");
        QString what;
        if (media.has("stars")) what = tr("%1 stars").arg(media.longOr("stars"));
        else if (media.has("months")) what = tr("%1 months of Premium").arg(media.intOr("months"));
        else if (!extra.isEmpty()) what = extra;
        if (what.isEmpty()) return tr("giveaway: %1 prizes").arg(quantity);
        return tr("giveaway: %1 x %2").arg(quantity).arg(what);
    }
    case Tl::MessageMediaGiveawayResults: {
        const int winners = media.intOr("winners_count");
        const int unclaimed = media.intOr("unclaimed_count");
        if (unclaimed > 0) return tr("giveaway results: %1 winners, %2 unclaimed").arg(winners).arg(unclaimed);
        return tr("giveaway results: %1 winners").arg(winners);
    }
    case Tl::MessageMediaToDo: {
        // A checklist. The title is a TextWithEntities, like a poll's question.
        const TlObject todo = media.obj("todo");
        const QString title = todo.obj("title").str("text");
        const int items = todo.vec("list").size();
        const int done = media.vec("completions").size();
        QString head = title.isEmpty() ? tr("checklist") : tr("checklist: %1").arg(title);
        if (items > 0) head += tr(" (%1 of %2 done)").arg(done).arg(items);
        return head;
    }
    case Tl::MessageMediaUnsupported:
        // The SERVER sends this when the media is newer than the layer we asked for. Worth
        // telling apart from the case below, which is media this client simply has no words for.
        return tr("attachment this version cannot show");
    default:
        // Name it in the log. Everything above was added by finding out which constructor was
        // arriving; without this the next new post kind is another round of guessing from the
        // outside, and the bubble says the same "attachment" either way.
        qWarning("tg: unhandled media constructor 0x%08x - shown as \"attachment\"", media.ctor());
        return tr("attachment");
    }
}

namespace
{
    /// Picks the photo size to show and the one to save: the largest that fits a bubble
    /// (up to 400 pixels) for display, the largest of all for saving.
    void chooseSizes(const QVariantList &sizes, TgMedia &m)
    {
        int bestShow = -1, bestBig = -1;
        for (int i = 0; i < sizes.size(); ++i) {
            TlObject sz = TlSchema::toObject(sizes.at(i));
            if (sz.ctor() == Tl::PhotoStrippedSize) { m.strippedThumb = sz.bytes("bytes"); continue; }
            if (sz.ctor() != Tl::PhotoSize && sz.ctor() != Tl::PhotoSizeProgressive && sz.ctor() != Tl::PhotoCachedSize) continue;
            int largest = qMax(sz.intOr("w"), sz.intOr("h"));
            if (largest <= 0) continue;
            if (largest <= 400 && largest > bestShow) {
                bestShow = largest;
                m.sizeType = sz.str("type");
                m.width = sz.intOr("w");
                m.height = sz.intOr("h");
            }
            if (largest > bestBig) {
                bestBig = largest;
                m.bigSizeType = sz.str("type");
                if (sz.ctor() == Tl::PhotoSize) m.fileSize = sz.intOr("size");
                else if (sz.ctor() == Tl::PhotoSizeProgressive) {
                    QVariantList l = sz.vec("sizes");
                    if (!l.isEmpty()) m.fileSize = l.last().toInt();
                }
            }
        }
        if (m.sizeType.isEmpty()) m.sizeType = m.bigSizeType;
    }

    QString smallestThumb(const QVariantList &thumbs)
    {
        QString best;
        int bestArea = 0x7fffffff;
        for (int i = 0; i < thumbs.size(); ++i) {
            TlObject sz = TlSchema::toObject(thumbs.at(i));
            if (sz.ctor() != Tl::PhotoSize && sz.ctor() != Tl::PhotoSizeProgressive) continue;
            int area = sz.intOr("w") * sz.intOr("h");
            if (area <= 0 || area >= bestArea) continue;
            bestArea = area;
            best = sz.str("type");
        }
        return best;
    }
}

TgMedia TgApi::readMedia(const TlObject &media)
{
    TgMedia m;
    if (media.ctor() == Tl::MessageMediaPhoto && media.has("photo")) {
        TlObject photo = media.obj("photo");
        if (photo.ctor() != Tl::Photo) return m;
        m.kind = TgMedia::Photo;
        m.id = photo.longOr("id");
        m.accessHash = photo.longOr("access_hash");
        m.fileReference = photo.bytes("file_reference");
        m.dcId = photo.intOr("dc_id");
        chooseSizes(photo.vec("sizes"), m);
        return m;
    }
    if (media.ctor() == Tl::MessageMediaDocument && media.has("document")) {
        TlObject doc = media.obj("document");
        if (doc.ctor() != Tl::Document) return m;
        m.kind = TgMedia::Document;
        m.id = doc.longOr("id");
        m.accessHash = doc.longOr("access_hash");
        m.fileReference = doc.bytes("file_reference");
        m.dcId = doc.intOr("dc_id");
        m.mimeType = doc.str("mime_type");
        m.fileSize = doc.longOr("size");
        if (doc.has("thumbs")) m.thumbSizeType = smallestThumb(doc.vec("thumbs"));
        QString audioTitle, audioPerformer;
        QVariantList attrs = doc.vec("attributes");
        for (int i = 0; i < attrs.size(); ++i) {
            TlObject a = TlSchema::toObject(attrs.at(i));
            if (a.ctor() == Tl::DocumentAttributeFilename) m.fileName = a.str("file_name");
            else if (a.ctor() == Tl::DocumentAttributeSticker) m.kind = TgMedia::Sticker;
            else if (a.ctor() == Tl::DocumentAttributeAnimated) m.kind = TgMedia::Gif;
            else if (a.ctor() == Tl::DocumentAttributeImageSize) { m.width = a.intOr("w"); m.height = a.intOr("h"); }
            else if (a.ctor() == Tl::DocumentAttributeVideo) {
                if (m.kind == TgMedia::Document) m.kind = TgMedia::Video;
                m.duration = int(a.doubleOr("duration"));
                m.width = a.intOr("w");
                m.height = a.intOr("h");
            }
            else if (a.ctor() == Tl::DocumentAttributeAudio) {
                m.kind = a.flag("flags", 10) ? TgMedia::Voice : TgMedia::Audio;
                m.duration = a.intOr("duration");
                audioTitle = a.str("title");
                audioPerformer = a.str("performer");
            }
        }
        if (m.mimeType == QLatin1String("image/webp") || m.mimeType == QLatin1String("application/x-tgsticker")) m.kind = TgMedia::Sticker;
        // Any GIF (animated MPEG4 already caught above, plus real image/gif files) - not played here.
        if (m.mimeType == QLatin1String("image/gif") || m.fileName.endsWith(QLatin1String(".gif"), Qt::CaseInsensitive)) m.kind = TgMedia::Gif;
        // Name music (audio) from its tags the way Telegram's clients do: "<title>_<performer>.<ext>"
        // (performer = the "Contributing Artists" tag). Tags win over any file-name attribute for
        // audio; other files keep their file name, falling back to a generic name when there is none.
        if (m.kind == TgMedia::Audio && !(audioTitle.isEmpty() && audioPerformer.isEmpty())) {
            QString ext = m.fileName.section(QLatin1Char('.'), -1).toLower();          // prefer the real extension
            if (ext.isEmpty() || ext.size() > 5) {
                ext = m.mimeType.section(QLatin1Char('/'), -1).toLower();
                if (ext == QLatin1String("mpeg") || ext == QLatin1String("mpeg3") || m.mimeType == QLatin1String("audio/mpeg")) ext = QLatin1String("mp3");
                else if (ext == QLatin1String("mp4") || ext == QLatin1String("x-m4a") || m.mimeType == QLatin1String("audio/mp4") || m.mimeType == QLatin1String("audio/x-m4a")) ext = QLatin1String("m4a");
            }
            if (ext.isEmpty()) ext = QLatin1String("mp3");
            QString base = audioTitle.isEmpty() ? audioPerformer
                         : (audioPerformer.isEmpty() ? audioTitle : audioTitle + QLatin1Char('_') + audioPerformer);
            m.fileName = base + QLatin1Char('.') + ext;
        } else if (m.fileName.isEmpty()) {
            QString ext = m.mimeType.section(QLatin1Char('/'), -1).toLower();
            m.fileName = QString::fromLatin1("file_%1.%2").arg(quint64(m.id), 0, 16).arg(ext.isEmpty() ? QLatin1String("bin") : ext);
        }
        return m;
    }
    return m;
}

QList<TgMessage> TgApi::messagesIn(const TlObject &updates)
{
    QList<TgMessage> out;
    if (updates.isNull()) return out;
    QVariantList list = updates.vec("updates");
    if (updates.has("update")) list.append(QVariant::fromValue(updates.obj("update")));
    for (int i = 0; i < list.size(); ++i) {
        TlObject u = TlSchema::toObject(list.at(i));
        if ((u.ctor() == Tl::UpdateNewMessage || u.ctor() == Tl::UpdateNewChannelMessage) && u.has("message"))
            out.append(readMessage(u.obj("message")));
    }
    return out;
}

QString TgApi::describeAction(const TlObject &action, const TgPeerCache &cache)
{
    switch (action.ctor()) {
    case Tl::MessageActionChatCreate: return tr("created the group \"%1\"").arg(action.str("title"));
    case Tl::MessageActionChannelCreate: return tr("created the channel \"%1\"").arg(action.str("title"));
    case Tl::MessageActionChatAddUser: {
        QStringList names;
        QVariantList users = action.vec("users");
        for (int i = 0; i < users.size(); ++i) names.append(cache.userName(users.at(i).toLongLong()));
        return tr("added %1").arg(names.join(QLatin1String(", ")));
    }
    case Tl::MessageActionChatDeleteUser: return tr("removed %1").arg(cache.userName(action.longOr("user_id")));
    case Tl::MessageActionChatJoinedByLink: return tr("joined by invite link");
    case Tl::MessageActionPinMessage: return tr("pinned a message");
    case Tl::MessageActionContactSignUp: return tr("joined Telegram");
    case Tl::MessageActionHistoryClear: return tr("cleared the history");
    default: return tr("service message");
    }
}

TgMessage TgApi::readMessage(const TlObject &m)
{
    TgMessage t;
    t.id = m.intOr("id");
    if (m.ctor() == Tl::MessageEmpty) { t.service = true; t.note = tr("empty message"); return t; }
    t.date = m.intOr("date");
    t.out = m.flag("flags", 1);
    t.mentioned = m.flag("flags", 4);
    if (m.has("from_id")) t.fromId = readPeer(m.obj("from_id")).id;
    if (m.has("peer_id")) t.peer = readPeer(m.obj("peer_id"));
    if (m.ctor() == Tl::MessageService) {
        t.service = true;
        t.note = QString();                 // filled by the caller, which has the peer cache
        return t;
    }
    t.text = m.str("message");

    // Hidden links: the visible text is words, the entity carries the URL. This is how a channel
    // post publishes a link behind prose, so without it such a link does not exist as far as the
    // reader is concerned. Other entity kinds (bold, code, mentions) are not needed here.
    const QVariantList entities = m.vec("entities");
    for (int i = 0; i < entities.size(); ++i) {
        const TlObject e = TlSchema::toObject(entities.at(i));
        if (e.ctor() != Tl::MessageEntityTextUrl) continue;
        TgTextLink link;
        link.offset = e.intOr("offset");
        link.length = e.intOr("length");
        link.url = e.str("url");
        if (link.length > 0 && link.offset >= 0 && !link.url.isEmpty()) t.textLinks << link;
    }

    t.editDate = m.intOr("edit_date");
    t.viaBot = m.has("via_bot_id");
    if (m.has("media")) {
        t.note = describeMedia(m.obj("media"));
        t.media = readMedia(m.obj("media"));
    }
    if (m.has("fwd_from")) {
        TlObject fwd = m.obj("fwd_from");
        t.forwardedFrom = fwd.str("from_name");
        if (t.forwardedFrom.isEmpty() && fwd.has("from_id")) t.forwardedFrom = readPeer(fwd.obj("from_id")).key();
        if (t.forwardedFrom.isEmpty()) t.forwardedFrom = QLatin1String("?");
    }
    if (m.has("reply_to")) {
        TlObject rt = m.obj("reply_to");
        t.replyToId = rt.intOr("reply_to_msg_id");
        // Forum topic: reply_to_top_id is the topic's root id; a top-level topic message instead
        // carries forum_topic + reply_to_msg_id = the topic root.
        if (rt.has("reply_to_top_id")) t.topicId = rt.intOr("reply_to_top_id");
        else if (rt.flag("flags", 3)) t.topicId = t.replyToId;
    }
    if (m.has("reactions")) t.reactions = readReactions(m.obj("reactions"));

    // messageReplies carries two different things under one name. On a channel post with
    // comments enabled, flags.0 is set and channel_id names the linked discussion group; on an
    // ordinary group message it is just a reply count with no group, and there is nothing to
    // link to. Only the first kind gets the comments link, which is why the group id is required
    // here and not merely recorded.
    if (m.has("replies")) {
        const TlObject rep = m.obj("replies");
        if (rep.flag("flags", 0) && rep.has("channel_id")) {
            t.commentGroupId = rep.longOr("channel_id");
            t.commentCount = rep.intOr("replies");   // 0 is legitimate: open, but nobody yet
            if (t.commentGroupId == 0) t.commentCount = -1;
        }
    }
    return t;
}

TgMessage TgApi::readShortMessage(const TlObject &u, qint64 selfId)
{
    TgMessage m;
    m.id = u.intOr("id");
    m.date = u.intOr("date");
    m.out = u.flag("flags", 1);
    m.mentioned = u.flag("flags", 4);
    m.text = u.str("message");

    // The same hidden links, for the lightweight 1:1 / small-group update form.
    const QVariantList shortEntities = u.vec("entities");
    for (int i = 0; i < shortEntities.size(); ++i) {
        const TlObject e = TlSchema::toObject(shortEntities.at(i));
        if (e.ctor() != Tl::MessageEntityTextUrl) continue;
        TgTextLink link;
        link.offset = e.intOr("offset");
        link.length = e.intOr("length");
        link.url = e.str("url");
        if (link.length > 0 && link.offset >= 0 && !link.url.isEmpty()) m.textLinks << link;
    }

    m.viaBot = u.has("via_bot_id");
    if (u.ctor() == Tl::UpdateShortChatMessage) {
        m.fromId = u.longOr("from_id");
        m.peer = TgPeer(TgPeer::Chat, u.longOr("chat_id"));
    } else {
        // updateShortMessage: user_id is the other party; the sender is us when out is set.
        qint64 other = u.longOr("user_id");
        m.peer = TgPeer(TgPeer::User, other);
        m.fromId = m.out ? selfId : other;
    }
    if (u.has("fwd_from")) {
        TlObject fwd = u.obj("fwd_from");
        m.forwardedFrom = fwd.str("from_name");
        if (m.forwardedFrom.isEmpty() && fwd.has("from_id")) m.forwardedFrom = readPeer(fwd.obj("from_id")).key();
        if (m.forwardedFrom.isEmpty()) m.forwardedFrom = QLatin1String("?");
    }
    if (u.has("reply_to")) m.replyToId = u.obj("reply_to").intOr("reply_to_msg_id");
    return m;
}

TgDialogPage TgApi::readDialogs(const TlObject &response, TgPeerCache &cache, bool archived)
{
    TgDialogPage page;
    cache.absorb(response);

    // The newest message of each chat rides along in "messages", keyed by peer.
    QHash<QString, TlObject> lastMessages;
    QVariantList messages = response.vec("messages");
    for (int i = 0; i < messages.size(); ++i) {
        TlObject m = TlSchema::toObject(messages.at(i));
        if (!m.has("peer_id")) continue;
        lastMessages.insert(readPeer(m.obj("peer_id")).key(), m);
    }

    QVariantList dialogs = response.vec("dialogs");
    for (int i = 0; i < dialogs.size(); ++i) {
        TlObject d = TlSchema::toObject(dialogs.at(i));
        if (d.ctor() != Tl::Dialog || !d.has("peer")) continue;
        TgDialog entry;
        entry.peer = cache.withHash(readPeer(d.obj("peer")));
        entry.topMessageId = d.intOr("top_message");
        entry.unreadCount = d.intOr("unread_count");
        entry.readInboxMaxId = d.intOr("read_inbox_max_id");
        entry.readOutboxMaxId = d.intOr("read_outbox_max_id");
        entry.pinned = d.flag("flags", 2);
        entry.archived = archived;
        if (d.has("notify_settings")) entry.mutedUntil = d.obj("notify_settings").intOr("mute_until");
        TlObject last = lastMessages.value(entry.peer.key());
        if (!last.isNull()) {
            TgMessage m = readMessage(last);
            if (m.service && last.has("action")) m.note = describeAction(last.obj("action"), cache);
            entry.topMessageDate = m.date;
            entry.lastText = m.text.isEmpty() ? m.note : m.text;
            entry.lastOut = m.out;
            entry.lastFromId = m.fromId;
        }
        page.dialogs.append(entry);
    }
    page.hasMore = response.ctor() == Tl::MessagesDialogsSlice && !page.dialogs.isEmpty();
    return page;
}

int TgApi::provenNewestId(int offsetId, int addOffset, const QList<TgMessage> &page)
{
    // messageEmpty is a deleted message's headstone: an id and nothing else, not even a date.
    // Nobody can read it, so it cannot be the newest message in a chat - and skipping it is what
    // lets a page that returns one in place of a deleted post still prove where the chat ends.
    int newest = 0;
    for (int i = 0; i < page.size(); ++i) {
        const TgMessage &m = page.at(i);
        if (m.id > newest && m.date > 0) newest = m.id;
    }
    if (offsetId == 0 && addOffset == 0) {
        // "The newest page, please": whatever came back begins at the newest message there is,
        // and an answer with nothing readable in it means the chat holds no messages at all.
        return newest;
    }
    if (offsetId > 0 && addOffset < 0) {
        // A window reaching above offset_id: -add_offset messages NEWER than it were asked for,
        // and the server returns a contiguous run. Fewer than that came back only because the
        // chat ends inside this page.
        int above = 0;
        for (int i = 0; i < page.size(); ++i)
            if (page.at(i).id > offsetId && page.at(i).date > 0) ++above;
        if (above >= -addOffset) return -1;      // the page came back full: there may well be more
        return above ? newest : offsetId;        // nothing above it leaves offset_id itself newest
    }
    // Anything else - a plain older page, or a window reaching downwards - says nothing about
    // where the chat ends, and must not be mistaken for saying it does.
    return -1;
}

TgHistoryPage TgApi::readHistory(const TlObject &response, TgPeerCache &cache)
{
    TgHistoryPage page;
    cache.absorb(response);
    QVariantList messages = response.vec("messages");
    for (int i = 0; i < messages.size(); ++i) {
        TlObject o = TlSchema::toObject(messages.at(i));
        TgMessage m = readMessage(o);
        if (m.service && o.has("action")) m.note = describeAction(o.obj("action"), cache);
        page.messages.append(m);
    }
    return page;
}

int TgApi::sentMessageId(const TlObject &updates)
{
    if (updates.isNull()) return 0;
    if (updates.ctor() == Tl::UpdateShortSentMessage || updates.ctor() == Tl::UpdateMessageID) return updates.intOr("id");
    if (updates.has("update")) {
        int id = sentMessageId(updates.obj("update"));
        if (id) return id;
    }
    QVariantList list = updates.vec("updates");
    for (int i = 0; i < list.size(); ++i) {
        int id = sentMessageId(TlSchema::toObject(list.at(i)));
        if (id) return id;
    }
    return 0;
}

QString TgApi::inputPeerKey(const TlObject &p, qint64 selfId)
{
    switch (p.ctor()) {
    case Tl::InputPeerSelf: return TgPeer(TgPeer::User, selfId).key();
    case Tl::InputPeerUser: case Tl::InputPeerUserFromMessage: return TgPeer(TgPeer::User, p.longOr("user_id")).key();
    case Tl::InputPeerChat: return TgPeer(TgPeer::Chat, p.longOr("chat_id")).key();
    case Tl::InputPeerChannel: case Tl::InputPeerChannelFromMessage: return TgPeer(TgPeer::Channel, p.longOr("channel_id")).key();
    default: return QString();
    }
}

QString TgApi::folderPeerKey(const TlObject &fp, int &folderId)
{
    folderId = fp.intOr("folder_id");
    return fp.has("peer") ? readPeer(fp.obj("peer")).key() : QString();
}

namespace
{
    void collectKeys(const TlObject &filter, const char *field, QList<QString> &out, qint64 selfId)
    {
        QVariantList v = filter.vec(field);
        for (int i = 0; i < v.size(); ++i) {
            QString k = TgApi::inputPeerKey(TlSchema::toObject(v.at(i)), selfId);
            if (!k.isEmpty()) out.append(k);
        }
    }
}

QList<TgFolder> TgApi::readFolders(const TlObject &response, qint64 selfId)
{
    QList<TgFolder> folders;
    QVariantList filters = response.vec("filters");
    for (int i = 0; i < filters.size(); ++i) {
        TlObject f = TlSchema::toObject(filters.at(i));
        // dialogFilterDefault is the main list itself, not a folder to list alongside.
        if (f.ctor() != Tl::DialogFilter && f.ctor() != Tl::DialogFilterChatlist) continue;
        TgFolder folder;
        folder.id = f.intOr("id");
        folder.listedOnly = f.ctor() == Tl::DialogFilterChatlist;
        if (f.has("title")) {
            TlObject t = f.obj("title");
            folder.title = t.str("text");
        }
        if (folder.title.isEmpty()) folder.title = tr("Folder");
        folder.contacts = f.flag("flags", 0);
        folder.nonContacts = f.flag("flags", 1);
        folder.groups = f.flag("flags", 2);
        folder.broadcasts = f.flag("flags", 3);
        folder.bots = f.flag("flags", 4);
        folder.excludeMuted = f.flag("flags", 11);
        folder.excludeRead = f.flag("flags", 12);
        folder.excludeArchived = f.flag("flags", 13);
        folder.emoticon = f.str("emoticon");
        folder.hasColor = f.has("color");
        folder.color = f.intOr("color", -1);
        collectKeys(f, "pinned_peers", folder.pinned, selfId);
        collectKeys(f, "include_peers", folder.include, selfId);
        collectKeys(f, "exclude_peers", folder.exclude, selfId);
        folders.append(folder);
    }
    return folders;
}

// -- lookups -----------------------------------------------------------------------------------------------------

namespace
{
    QString stripSeparators(const QString &value)
    {
        QString out;
        for (int i = 0; i < value.size(); ++i) {
            QChar c = value.at(i);
            if (c == QLatin1Char(' ') || c == QLatin1Char('-') || c == QLatin1Char('(') || c == QLatin1Char(')') || c == QLatin1Char('.')) continue;
            out.append(c);
        }
        return out;
    }
}

bool TgApi::looksLikePhone(const QString &value)
{
    QString stripped = stripSeparators(value.trimmed());
    if (stripped.isEmpty()) return false;
    int start = stripped.at(0) == QLatin1Char('+') ? 1 : 0;
    if (start >= stripped.size()) return false;
    for (int i = start; i < stripped.size(); ++i)
        if (!stripped.at(i).isDigit()) return false;
    return stripped.size() - start >= 5;
}

QString TgApi::normalisePhone(const QString &value)
{
    QString out;
    for (int i = 0; i < value.size(); ++i)
        if (value.at(i).isDigit()) out.append(value.at(i));
    return out;
}

QString TgApi::normaliseUsername(const QString &value)
{
    QString name = value.trimmed();
    if (name.startsWith(QLatin1Char('@'))) name = name.mid(1);
    int slash = name.lastIndexOf(QLatin1Char('/'));
    if (slash >= 0 && slash + 1 < name.size()) name = name.mid(slash + 1);
    return name;
}

QString TgApi::inviteHash(const QString &link)
{
    // Four shapes, all of them in circulation: the current t.me/+hash, the older
    // t.me/joinchat/hash, the in-app tg://join?invite=hash, and a bare "+hash" typed or pasted
    // into Find. Everything else - a username, a phone number, a name - returns empty, which is
    // what tells the callers to fall back to the normal lookup.
    QString rest = link.trimmed();
    if (rest.startsWith(QLatin1String("tg://join"), Qt::CaseInsensitive)) {
        const int at = rest.indexOf(QLatin1String("invite="), 0, Qt::CaseInsensitive);
        if (at < 0) return QString();
        rest = rest.mid(at + 7).section(QLatin1Char('&'), 0, 0);
        return rest.trimmed();
    }
    if (rest.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) rest = rest.mid(8);
    else if (rest.startsWith(QLatin1String("http://"), Qt::CaseInsensitive)) rest = rest.mid(7);
    if (rest.startsWith(QLatin1String("www."), Qt::CaseInsensitive)) rest = rest.mid(4);

    const int slash = rest.indexOf(QLatin1Char('/'));
    if (slash < 0) {
        // No host at all: only a bare "+hash" counts. A phone number typed into Find starts with
        // a + too, and sending that to checkChatInvite would break looking people up by number -
        // so the tail has to look like a base64url hash: no spaces, and at least one letter,
        // which no phone number has.
        if (!rest.startsWith(QLatin1Char('+')) || rest.size() < 6) return QString();
        const QString tail = rest.mid(1);
        bool letter = false;
        for (int i = 0; i < tail.size(); ++i) {
            const QChar ch = tail.at(i);
            const bool alnum = (ch >= QLatin1Char('a') && ch <= QLatin1Char('z'))
                            || (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z'))
                            || (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'));
            if (ch >= QLatin1Char('a') && ch <= QLatin1Char('z')) letter = true;
            if (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) letter = true;
            if (!alnum && ch != QLatin1Char('_') && ch != QLatin1Char('-')) return QString();
        }
        return letter ? tail : QString();
    }
    const QString host = rest.left(slash).toLower();
    if (host != QLatin1String("t.me") && host != QLatin1String("telegram.me")
        && host != QLatin1String("telegram.dog")) return QString();

    QString path = rest.mid(slash + 1).section(QLatin1Char('?'), 0, 0).section(QLatin1Char('#'), 0, 0);
    while (path.endsWith(QLatin1Char('/'))) path.chop(1);
    if (path.startsWith(QLatin1Char('+'))) return path.mid(1);
    if (path.startsWith(QLatin1String("joinchat/"), Qt::CaseInsensitive)) {
        const QString hash = path.mid(9);
        return hash.contains(QLatin1Char('/')) ? QString() : hash;
    }
    return QString();
}

TgInvite TgApi::readInvite(const TlObject &response, TgPeerCache &cache)
{
    TgInvite inv;
    if (response.isNull()) return inv;
    // chatInviteAlready / chatInvitePeek carry the chat itself: we are already in it (or may read
    // it for a while), so there is nothing to join - the caller just opens it.
    if (response.ctor() == Tl::ChatInviteAlready || response.ctor() == Tl::ChatInvitePeek) {
        const TlObject chat = response.obj("chat");
        cache.absorbChat(chat);
        inv.chatInHand = true;
        inv.peer = TgPeer(chat.ctor() == Tl::Channel || chat.ctor() == Tl::ChannelForbidden
                              ? TgPeer::Channel : TgPeer::Chat,
                          chat.longOr("id"), chat.longOr("access_hash"));
        inv.peer = cache.withHash(inv.peer);
        inv.title = cache.title(inv.peer);
        return inv;
    }
    inv.title = TextSafety::limitCombiningMarks(response.str("title"));
    inv.membersCount = response.intOr("participants_count");
    inv.isBroadcast = response.flag("flags", 1);     // broadcast
    inv.isMegagroup = response.flag("flags", 3);     // megagroup
    inv.requestNeeded = response.flag("flags", 6);   // an admin has to approve
    return inv;
}
