// Symbigram - a Telegram client for Symbian Anna/Belle.
// Copyright (C) 2026 - GPL-3.0-or-later, see LICENSE.
//
// Process-wide state, exposed to QML as "app": the network session (the Symbian access
// point), the Telegram session with automatic reconnection, the models the pages bind to,
// settings, notifications, and the little host services QML cannot do itself.
#ifndef APPCONTROLLER_H
#define APPCONTROLLER_H

#include <QObject>
#include <QSettings>
#include <QDir>
#include <QString>
#include <QStringList>

class TelegramSession;
class ChatsModel;
class MessagesModel;
class TopicsModel;
class PhoneBook;
class ImagePicker;
class Notifier;
class PiglerNotifier;
class MediaCache;
class QNetworkConfigurationManager;
class VoiceRecorder;
class QNetworkSession;
class QTimer;
class QDeclarativeView;
struct TgMessage;
struct TgInvite;
struct TgPeer;

class AppController : public QObject
{
    Q_OBJECT
    /// "starting" (opening the network), "login" (QR page) or "ready" (chat list).
    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    /// "offline", "connecting" or "online" - the Telegram link, shown on the chat list.
    Q_PROPERTY(QString connection READ connection NOTIFY connectionChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    /// The login page: what is going on, the QR token (for image://qr/), the password step.
    Q_PROPERTY(QString loginStatus READ loginStatus NOTIFY loginChanged)
    Q_PROPERTY(QString loginError READ loginError NOTIFY loginChanged)
    Q_PROPERTY(QString qrToken READ qrToken NOTIFY loginChanged)
    Q_PROPERTY(int qrExpires READ qrExpires NOTIFY loginChanged)
    Q_PROPERTY(bool passwordNeeded READ passwordNeeded NOTIFY loginChanged)
    Q_PROPERTY(QString passwordHint READ passwordHint NOTIFY loginChanged)
    Q_PROPERTY(bool checkingPassword READ checkingPassword NOTIFY loginChanged)
    Q_PROPERTY(QString loginMethod READ loginMethod NOTIFY loginChanged)
    Q_PROPERTY(bool codeNeeded READ codeNeeded NOTIFY loginChanged)
    Q_PROPERTY(QString loginPhone READ loginPhone NOTIFY loginChanged)
    Q_PROPERTY(bool codeBusy READ codeBusy NOTIFY loginChanged)
    Q_PROPERTY(QString version READ version CONSTANT)
    Q_PROPERTY(QString language READ language WRITE setLanguage NOTIFY settingsChanged)
    Q_PROPERTY(int popupMode READ popupMode WRITE setPopupMode NOTIFY settingsChanged)
    Q_PROPERTY(int soundMode READ soundMode WRITE setSoundMode NOTIFY settingsChanged)
    Q_PROPERTY(int vibrationMode READ vibrationMode WRITE setVibrationMode NOTIFY settingsChanged)
    Q_PROPERTY(int soundVolume READ soundVolume WRITE setSoundVolume NOTIFY settingsChanged)
    Q_PROPERTY(int vibrationLength READ vibrationLength WRITE setVibrationLength NOTIFY settingsChanged)
    Q_PROPERTY(bool groupNotifications READ groupNotifications WRITE setGroupNotifications NOTIFY settingsChanged)
    Q_PROPERTY(bool saveToGallery READ saveToGallery WRITE setSaveToGallery NOTIFY settingsChanged)
    Q_PROPERTY(int imagePreview READ imagePreview WRITE setImagePreview NOTIFY settingsChanged)
    Q_PROPERTY(int fontSize READ fontSize WRITE setFontSize NOTIFY settingsChanged)
    Q_PROPERTY(int emojiMode READ emojiMode WRITE setEmojiMode NOTIFY settingsChanged)
    Q_PROPERTY(qreal fontScale READ fontScale NOTIFY settingsChanged)
    Q_PROPERTY(QVariantList peerSearchResults READ peerSearchResults NOTIFY peerSearchChanged)
    Q_PROPERTY(bool autoConnect READ autoConnect WRITE setAutoConnect NOTIFY settingsChanged)
    Q_PROPERTY(bool logging READ logging WRITE setLogging NOTIFY settingsChanged)
    Q_PROPERTY(QStringList downloadDrives READ downloadDrives NOTIFY settingsChanged)
    Q_PROPERTY(int downloadDriveIndex READ downloadDriveIndex WRITE setDownloadDriveIndex NOTIFY settingsChanged)
    Q_PROPERTY(QString downloadFolder READ downloadFolder NOTIFY settingsChanged)
    Q_PROPERTY(QString thumbnailCacheInfo READ thumbnailCacheInfo NOTIFY cacheChanged)
    Q_PROPERTY(bool downloadCustom READ downloadCustom NOTIFY settingsChanged)
    Q_PROPERTY(bool proxyEnabled READ proxyEnabled NOTIFY settingsChanged)
    Q_PROPERTY(QString proxyHost READ proxyHost NOTIFY settingsChanged)
    Q_PROPERTY(QString proxyPort READ proxyPort NOTIFY settingsChanged)
    Q_PROPERTY(QString proxyUser READ proxyUser NOTIFY settingsChanged)
    Q_PROPERTY(QString proxyPass READ proxyPass NOTIFY settingsChanged)
    Q_PROPERTY(int proxyKind READ proxyKind NOTIFY settingsChanged)
    Q_PROPERTY(QString proxySecret READ proxySecret NOTIFY settingsChanged)
    Q_PROPERTY(QString myName READ myName NOTIFY selfChanged)
    Q_PROPERTY(QString mySubtitle READ mySubtitle NOTIFY selfChanged)
    Q_PROPERTY(ChatsModel *chats READ chats CONSTANT)
    Q_PROPERTY(MessagesModel *chat READ chat CONSTANT)
    Q_PROPERTY(TopicsModel *topics READ topics CONSTANT)
    Q_PROPERTY(PhoneBook *contacts READ contacts CONSTANT)
    Q_PROPERTY(ImagePicker *imagePicker READ imagePicker CONSTANT)
    Q_PROPERTY(QString notice READ notice NOTIFY noticeChanged)
    Q_PROPERTY(QString cacheSize READ cacheSize NOTIFY cacheChanged)
    Q_PROPERTY(bool recording READ recording NOTIFY recordingChanged)
    /// Desktop testing: true when SGM_SHOT_DIR is set; main.qml then walks the pages.
    Q_PROPERTY(bool autotest READ autotest CONSTANT)
    Q_PROPERTY(QString autotestPeer READ autotestPeer CONSTANT)
    Q_PROPERTY(bool autotestFolder READ autotestFolder CONSTANT)
    /// The last log lines for the About page.
    Q_PROPERTY(QString logTail READ logTail NOTIFY logChanged)
public:
    explicit AppController(QObject *parent = 0);
    ~AppController();

    void setView(QDeclarativeView *view) { m_view = view; }

    QString state() const { return m_state; }
    QString connection() const;
    bool busy() const { return m_busy; }
    QString loginStatus() const;
    QString loginError() const { return m_loginError; }
    QString qrToken() const;
    int qrExpires() const;
    bool passwordNeeded() const;
    QString passwordHint() const;
    bool checkingPassword() const { return m_checkingPassword; }
    QString loginMethod() const { return m_loginMethod; }     // "qr" or "phone"
    bool codeNeeded() const;
    QString loginPhone() const;
    bool codeBusy() const { return m_codeBusy; }
    QString version() const;
    QString language() const;
    void setLanguage(const QString &lang);
    // Three independent alert channels, each Off (0) / First message only (1) / Every message (2).
    int popupMode() const;
    void setPopupMode(int mode);
    int soundMode() const;
    void setSoundMode(int mode);
    int vibrationMode() const;
    void setVibrationMode(int mode);
    Q_INVOKABLE QStringList popupModeNames() const;   // shared Off/First/Every labels for all three
    /// How loud the alert tone is: 0 = Low (the system popup tone), 1 = Medium, 2 = Loud.
    int soundVolume() const;
    void setSoundVolume(int level);
    Q_INVOKABLE QStringList soundVolumeNames() const;
    /// How long the phone vibrates, as an index into vibrationLengthNames().
    int vibrationLength() const;
    void setVibrationLength(int index);
    Q_INVOKABLE QStringList vibrationLengthNames() const;
    static int vibrationMsFor(int index);
    // Any alert channel on (used to gate the intrusive alerts; Pigler fires regardless).
    bool notifications() const { return popupMode() || soundMode() || vibrationMode(); }
    bool groupNotifications() const;
    /// Whether Save puts a photo in the phone's Images folder, where the Gallery shows it.
    /// Off by default: a picture from a chat is not something most people want mixed into
    /// their own camera roll.
    bool saveToGallery() const;
    void setGroupNotifications(bool on);
    void setSaveToGallery(bool on);
    int imagePreview() const;                          // 0 = Thumbnail (default), 1 = Full, 2 = None
    void setImagePreview(int mode);
    Q_INVOKABLE QStringList imagePreviewNames() const; // ["Thumbnail", "Full", "None"]
    /// A heap and RAM readout for the About page. Not a diagnostic luxury: on Symbian the
    /// process heap is a free-list with no compaction, so "Memory full" can mean either that
    /// the heap hit its 64 MB ceiling or that one large request found no contiguous block -
    /// two very different problems that look identical from the outside. The largest-free-block
    /// figure is what tells them apart, and the cell count is what predicts the second.
    Q_INVOKABLE QString memoryInfo() const;
    /// Where add-on language packs install their .qm files. A pack dropped here is picked up
    /// without rebuilding the application.
    static QString translationsDir();
    /// Languages on offer: the built-in ones plus every add-on pack found, as
    /// [{ code, name }, ...] with "" first for the system default.
    Q_INVOKABLE QVariantList availableLanguages() const;
    /// Message text size: 0 Extra small .. 4 Extra large; 1 = Small is the original size.
    /// Enable emojis: 0 = Off (default), 1 = private (1:1) chats only, 2 = everywhere.
    ///
    /// Off by default on purpose. The phone font cannot draw an emoji at all, so each one shown
    /// is a separate bundled PNG laid out inside the message's rich text - affordable in a
    /// conversation, much less so in a busy channel, which is also where emoji arrive by the
    /// dozen. Anyone who wants them can say where.
    int emojiMode() const;
    void setEmojiMode(int mode);
    Q_INVOKABLE QStringList emojiModeNames() const;
    /// The pixel size emoji are drawn at, derived from the font-size setting.
    int emojiPixelSize() const;

    /// Everything the emoji picker offers: one entry per emoji with artwork, as
    /// { "url": "qrc:/emoji/e_1f44d.png", "code": ":thumbs_up:", "name": "thumbs up" }.
    ///
    /// Only emoji WITH artwork are offered. Showing one that cannot be drawn would put a blank
    /// cell in the grid, and inserting it would be a shortcode the user could not see the result
    /// of. Nothing stops them typing any emoji with a real keyboard.
    Q_INVOKABLE QVariantList emojiPalette() const;

    int fontSize() const;
    void setFontSize(int index);
    Q_INVOKABLE QStringList fontSizeNames() const;
    qreal fontScale() const;                           // multiplier for the message fonts
    bool autoConnect() const;
    void setAutoConnect(bool on);
    bool logging() const;
    void setLogging(bool on);
    static void openLogFile(bool on);
    QStringList downloadDrives() const;            // friendly labels of the present drives
    int downloadDriveIndex() const;                // index into downloadDrives()
    void setDownloadDriveIndex(int index);
    QString downloadFolder() const;                // the resolved path (custom, or <drive>/.../Symbigram)
    bool downloadCustom() const;                   // true if a folder was picked instead of a drive
    bool proxyEnabled() const;
    QString proxyHost() const;
    QString proxyPort() const;
    QString proxyUser() const;
    QString proxyPass() const;
    /// 0 = SOCKS5, 1 = MTProto proxy.
    int proxyKind() const;
    QString proxySecret() const;
    QString myName() const;
    QString mySubtitle() const;
    ChatsModel *chats() const { return m_chats; }
    MessagesModel *chat() const { return m_chat; }
    TopicsModel *topics() const { return m_topics; }
    PhoneBook *contacts() const { return m_contacts; }
    ImagePicker *imagePicker() const { return m_imagePicker; }
    /// True when the peer is a forum supergroup (its chat opens as a topic list).
    Q_INVOKABLE bool isForum(const QString &peerKey) const;
    QString notice() const { return m_notice; }
    QString cacheSize() const;                              // human-readable size of the media cache
    /// Size and location of the picker thumbnails, which Clear cache leaves alone.
    QString thumbnailCacheInfo() const;
    bool autotest() const;
    QString autotestPeer() const;
    bool autotestFolder() const;
    QString logTail() const;
    static void appendLog(const QString &line);
    /// Where the on-disk log is written when "Keep a log" is on - a reachable folder, since its
    /// whole purpose is to be read after a crash or a freeze.
    static QString logFilePath();
    Q_INVOKABLE QString logLocation() const { return QDir::toNativeSeparators(logFilePath()); }

    /// Opens the network, then connects with the saved session or shows the QR page.
    void start();
    static QString effectiveLanguage(const QSettings &settings);

    /// Watches the application coming to the foreground (clears the panel notification,
    /// tells Telegram we are online).
    bool eventFilter(QObject *watched, QEvent *event);

public slots:
    void clearCache();                             // empties the media cache; notice() reports the result
    void checkPassword(const QString &password);
    // Phone-number login (an alternative to the QR code).
    void usePhoneLogin();                         // switch the login page to the phone form
    void useQrLogin();                            // switch back to the QR code
    void sendLoginCode(const QString &phone);     // request the SMS/app code
    void submitLoginCode(const QString &code);    // sign in with the typed code
    void resendLoginCode();                       // ask Telegram to send the code again
    void changeLoginNumber();                     // go back to the phone-number field
    void signOut();
    void reconnect();
    void goOffline();
    /// Username, phone number or a name; peerResolved opens the chat.
    void findPeer(const QString &query);
    /// A t.me/<username> link: resolve it and open that chat inside Symbigram. Returns false when
    /// the URL is not an internal Telegram link (the caller should hand it to the browser).
    Q_INVOKABLE bool openInternalLink(const QString &url);
    /// Opens a chat with a peer we already know - used by the tappable "Forwarded from" name.
    /// Says so politely when the peer cannot be addressed (no access hash for it).
    Q_INVOKABLE void openPeer(const QString &peerKey);
    /// Joins the invite link last offered through inviteOffered (the user said yes).
    Q_INVOKABLE void joinInvite(const QString &inviteHash);
    /// Saves a phonebook entry for a Telegram username (its Web Address becomes t.me/<name>).
    Q_INVOKABLE void addLocalContact(const QString &firstName, const QString &lastName,
                                     const QString &phone, const QString &url);
    /// Forward picker: matching chats (local, first) then people found on the server, as
    /// [{ peerKey, title, subtitle, local }, ...]. Empty query = all existing chats.
    QVariantList peerSearchResults() const { return m_peerSearchResults; }
    Q_INVOKABLE void searchPeers(const QString &query);
    /// Opens a file picker and sends the chosen file to the open chat, as a photo or a
    /// document. Nothing happens if the user cancels.
    /// Two-step attach so a caption can be added after the file is chosen: pickAttachment opens
    /// the file picker and returns the path (empty if cancelled); sendAttachment sends it.
    QString pickAttachment(bool asPhoto);
    void sendAttachment(const QString &path, bool asPhoto, const QString &caption);
    /// Voice messages: start/stop capture; stop encodes and sends to the open chat.
    void startRecording();
    void stopRecording();
    void cancelRecording();
    bool recording() const;
    Q_INVOKABLE int recordingMs() const;
    /// Starts an end-to-end secret chat with the person of an existing 1:1 chat.
    void startSecretChat(const QString &peerKey);
    /// Opens a native folder picker so the user can choose any download folder.
    void chooseDownloadFolder();
    /// Store the proxy settings, apply them, and reconnect so they take effect. `kind` is
    /// 0 for SOCKS5 or 1 for an MTProto proxy, whose `secret` is hex or base64url.
    void saveProxy(bool enabled, const QString &host, const QString &port, const QString &user,
                    const QString &pass, int kind, const QString &secret);
    /// Fills the proxy settings from a shared tg://proxy or t.me/proxy link and applies them at
    /// once - for the Settings dialog, where the intent is already explicit. Reports what went
    /// wrong through the notice banner and returns false.
    bool applyProxyLink(const QString &link);
    /// The same link tapped in a chat: asks first (proxyLinkOffered) instead of applying, because
    /// it reroutes every connection through someone else's server. Returns true when the link was
    /// a proxy link at all, handled or refused.
    bool offerProxyLink(const QString &link);
    /// Applies the link last offered. Called from the confirmation dialog.
    void acceptProxyLink();
    void setProxyEnabled(bool on);
    void openUrl(const QString &url);
    void copyText(const QString &text);
    /// The clipboard's text, for an explicit Paste button where the platform's own
    /// paste bubble is awkward to reach.
    Q_INVOKABLE QString clipboardText() const;
    void clearNotice();
    /// Desktop testing: screenshots of the pages (SGM_SHOT_DIR).
    void takeScreenshot(const QString &name);

signals:
    void stateChanged();
    void connectionChanged();
    void busyChanged();
    void loginChanged();
    void settingsChanged();
    void selfChanged();
    void noticeChanged();
    void cacheChanged();
    void openChatRequested(const QString &peerKey);   // a status-bar notification was tapped
    void recordingChanged();
    /// A chat was found by findPeer; the list page opens it.
    void peerFound(const QString &peerKey);
    /// A private invite link was tapped or typed and checked: what it points at, for the
    /// confirm dialog. `detail` is already-worded ("Channel - 1 234 members").
    void inviteOffered(const QString &inviteHash, const QString &title, const QString &detail);
    /// A proxy link was tapped: `target` is "server:port", `mtproto` picks the wording.
    void proxyLinkOffered(const QString &target, bool mtproto);
    /// A t.me link that points at one message: open peerKey and jump to msgId.
    void openMessageRequested(const QString &peerKey, int msgId);
    void peerSearchChanged();                         // the forward-picker search list changed
    void logChanged();

private slots:
    void onNetworkOpened();
    void onNetworkError();
    void onSessionState();
    void onSessionDisconnected(const QString &reason);
    void onSignedIn();
    void onSignedOut(const QString &reason);
    void onLoginError(const QString &error);
    void onLoginChanged();
    void onMessage(const TgMessage &message);
    void onPeerResolved(const TgPeer &peer);
    void onInviteChecked(const TgInvite &invite);
    void onJoined(const TgPeer &peer);
    void onLeftChat(const TgPeer &peer);
    void onPeersFound(const QString &query, const QList<TgPeer> &peers);
    void onResolveFailed(const QString &error);
    void onReconnectTimer();
    void onSessionLog(const QString &line);
    void onNotice(const QString &text);
    void onRecorded(const QString &oggPath, int durationSec, const QByteArray &waveform);
    void onRecordFailed(const QString &error);
    void onSecretRequested(int id, qint64 adminId);
    void onSecretReady(int id);
    void onSecretMessage(int id, qint64 randomId, const QString &text, int date, bool out, int ttl);

private:
    void setState(const QString &s);
    void setBusy(bool b);
    void setNotice(const QString &n);
    void continueStart();
    void connectSession();
    bool appInForeground() const;
    static QString dataDir();
    static QStringList presentDriveLetters();      // among C:, E:, F: which exist
    static QString folderForDrive(const QString &drive);
    void applyDownloadFolder();                    // create it + hand it to the chat model
    /// Points the thumbnailer at <cache folder>/thumbnails. Called by applyDownloadFolder, so
    /// the thumbnails follow the cache folder wherever the user puts it; it must run before the
    /// first Thumbnailer is built, because building one settles the path for the rest of the run.
    void applyThumbnailFolder();
    /// A hex or base64url secret as bytes; empty when it is neither.
    static QByteArray decodeProxySecret(const QString &text);
    /// Pulls server/port/secret (or SOCKS5 credentials) out of a proxy link into the m_pending*
    /// members. False with a reason in `error` when the link is unusable.
    bool parseProxyLink(const QString &link, QString *error);
    /// Totals (remove == false) or deletes (true) the contents of the Symbigram
    /// download folder on every fitted drive. The language add-on packs and the
    /// picker thumbnails are excluded; see the .cpp.
    qint64 sweepDownloadFolders(bool remove) const;
    void applyProxy();                             // push current settings to the session + reconnect

    QSettings m_settings;
    TelegramSession *m_session;
    ChatsModel *m_chats;
    MessagesModel *m_chat;
    TopicsModel *m_topics;
    PhoneBook *m_contacts;
    ImagePicker *m_imagePicker;
    Notifier *m_notifier;
    PiglerNotifier *m_pigler;   // Belle status-bar notifications (optional; no-op if unavailable)
    MediaCache *m_media;
    VoiceRecorder *m_recorder;
    QString m_downloadPath;   // the chosen public folder (recordings, WAV)
    QNetworkConfigurationManager *m_netMgr;
    QNetworkSession *m_netSession;
    QTimer *m_reconnect;
    QDeclarativeView *m_view;
    QVariantList m_peerSearchResults;   // forward-picker: local chats + server people
    QString m_peerSearchQuery;          // the query the current results are for (drops stale replies)
    int m_linkMsgId;                    // message a pending t.me link resolve should jump to
    // The proxy link awaiting confirmation (see offerProxyLink).
    QString m_pendingProxyServer;
    QString m_pendingProxyPort;
    QString m_pendingProxySecret;
    QString m_pendingProxyUser;
    QString m_pendingProxyPass;
    bool m_pendingProxyMtproto;
    QString m_state;
    bool m_busy;
    QString m_loginError;
    QString m_notice;
    bool m_wantOnline;
    bool m_everOnline;
    int m_reconnectDelay;
    int m_reconnectTries;    // consecutive failures, for ReconnectFastTries
    bool m_checkingPassword;
    QString m_loginMethod;    // "qr" (default) or "phone"
    bool m_codeBusy;          // a send-code / sign-in request is in flight
    bool m_foreground;
};

#endif // APPCONTROLLER_H
