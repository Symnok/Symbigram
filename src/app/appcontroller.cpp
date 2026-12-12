// Symbigram - a Telegram client for Symbian Anna/Belle.
// Copyright (C) 2026 - GPL-3.0-or-later, see LICENSE.
#include "appcontroller.h"
#include "chatsmodel.h"
#include "messagesmodel.h"
#include "emojitext.h"
#include "topicsmodel.h"
#include "phonebook.h"
#include "imagepicker.h"
#include "thumbnailer.h"
#include "mediacache.h"
#include "voicerecorder.h"
#include "notifier.h"
#include "piglernotifier.h"
#include "telegramsession.h"
#include "tgapi.h"
#include "tgcredentials.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDeclarativeView>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFile>
#include <QLocale>
#include <QNetworkConfigurationManager>
#include <QNetworkSession>
#include <QPixmap>
#include <QSet>

#ifdef Q_OS_SYMBIAN
#include <e32base.h>
#include <hal.h>
#endif
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QDebug>

#ifndef APP_VERSION
#define APP_VERSION 0.0.0
#endif
#define SGM_STR2(x) #x
#define SGM_STR(x) SGM_STR2(x)

namespace
{
    /// The language's own name where we know it, otherwise Qt's English name for the locale
    /// ("Turkish"), otherwise the bare code. Add-on packs can therefore name themselves properly
    /// without the application needing to know about them in advance.
    QString nativeLanguageName(const QString &code)
    {
        struct Native { const char *code; const char *name; };
        static const Native known[] = {
            { "vi", "\x54\x69\xE1\xBA\xBF\x6E\x67\x20\x56\x69\xE1\xBB\x87\x74" },
            { "tr", "\x54\xC3\xBC\x72\x6B\xC3\xA7\x65" },
            { "de", "\x44\x65\x75\x74\x73\x63\x68" },
            { "fr", "\x46\x72\x61\x6E\xC3\xA7\x61\x69\x73" },
            { "es", "\x45\x73\x70\x61\xC3\xB1\x6F\x6C" },
            { "it", "\x49\x74\x61\x6C\x69\x61\x6E\x6F" },
            { "pl", "\x50\x6F\x6C\x73\x6B\x69" },
            { "pt", "\x50\x6F\x72\x74\x75\x67\x75\xC3\xAA\x73" },
            { "nl", "\x4E\x65\x64\x65\x72\x6C\x61\x6E\x64\x73" },
            { "ro", "\x52\x6F\x6D\xC3\xA2\x6E\xC4\x83" },
            { "cs", "\xC4\x8C\x65\xC5\xA1\x74\x69\x6E\x61" },
            { "ar", "\xD8\xA7\xD9\x84\xD8\xB9\xD8\xB1\xD8\xA8\xD9\x8A\xD8\xA9" },
            { "fa", "\xD9\x81\xD8\xA7\xD8\xB1\xD8\xB3\xDB\x8C" },
            { "kk", "\xD2\x9A\xD0\xB0\xD0\xB7\xD0\xB0\xD2\x9B\xD1\x88\xD0\xB0" },
            { "be", "\xD0\x91\xD0\xB5\xD0\xBB\xD0\xB0\xD1\x80\xD1\x83\xD1\x81\xD0\xBA\xD0\xB0\xD1\x8F" }
        };
        for (int i = 0; i < int(sizeof(known) / sizeof(known[0])); ++i)
            if (code == QLatin1String(known[i].code)) return QString::fromUtf8(known[i].name);

        const QLocale locale(code);
        const QString english = QLocale::languageToString(locale.language());
        return english.isEmpty() || locale.language() == QLocale::C ? code : english;
    }

#ifdef Q_OS_SYMBIAN
#endif

    const char *const KeyAutoConnect = "account/autoConnect";
    const char *const KeyLanguage = "ui/language";
    // Three alert channels, each 0 off / 1 first message only / 2 every message.
    const char *const KeyPopupMode = "ui/popupMode";
    const char *const KeySoundMode = "ui/soundMode";
    const char *const KeyVibrationMode = "ui/vibrationMode";
    const char *const KeySoundVolume = "ui/soundVolume";
    const char *const KeyVibrationLength = "ui/vibrationLength";
    const char *const KeyGroupNotifications = "ui/groupNotifications";
    const char *const KeySaveToGallery = "ui/saveToGallery";
    const char *const KeyImagePreview = "ui/imagePreview";
    const char *const KeyFontSize = "ui/fontSize";
    const char *const KeyEmojiMode = "ui/emojiMode";
    const char *const KeyLogging = "ui/logging";
    const char *const KeyDownloadDrive = "downloads/drive";
    const char *const KeyDownloadCustom = "downloads/folder";
    const char *const KeyProxyEnabled = "proxy/enabled";
    const char *const KeyProxyHost = "proxy/host";
    const char *const KeyProxyPort = "proxy/port";
    const char *const KeyProxyUser = "proxy/user";
    const char *const KeyProxyPass = "proxy/pass";
    // 0 = SOCKS5, 1 = MTProto proxy. The two share host/port; MTProto uses a secret instead of
    // a username and password.
    const char *const KeyProxyKind = "proxy/kind";
    const char *const KeyProxySecret = "proxy/secret";
    const int ReconnectMinMs = 5000;
    const int ReconnectMaxMs = 60000;
    // An MTProto proxy is often busy rather than broken: it refuses one connection and takes the
    // next. Doubling the wait from the first failure punishes exactly the user who has no other
    // way out, so the first few retries stay at the short delay before the backoff starts.
    const int ReconnectFastTries = 4;

    QStringList &logLines() { static QStringList lines; return lines; }
    AppController *logOwner = 0;
    QFile *logFile = 0;   // the on-disk copy; see openLogFile
    // Whether the About-page log ring is collected at all (a setting; see setLogging).
    bool loggingEnabled = false;
}

AppController::AppController(QObject *parent)
    : QObject(parent),
      m_settings(QLatin1String("Symbigram"), QLatin1String("Symbigram")),
      m_netMgr(0), m_netSession(0), m_view(0), m_linkMsgId(0), m_pendingProxyMtproto(false),
      m_state(QLatin1String("starting")), m_busy(false), m_wantOnline(false), m_everOnline(false),
      m_reconnectDelay(ReconnectMinMs), m_reconnectTries(0), m_checkingPassword(false), m_loginMethod(QLatin1String("qr")), m_codeBusy(false), m_foreground(true)
{
    m_session = new TelegramSession(this);
    ClientInfo info;
    info.apiId = TG_API_ID;
    info.apiHash = QLatin1String(TG_API_HASH);
#ifdef Q_OS_SYMBIAN
    info.deviceModel = QLatin1String("Nokia Symbian (Symbigram)");
    info.systemVersion = QLatin1String("Symbian Belle");
#else
    info.deviceModel = QLatin1String("PC (Symbigram desktop)");
    info.systemVersion = QLatin1String("Windows");
#endif
    info.appVersion = QLatin1String("Symbigram ") + QLatin1String(SGM_STR(APP_VERSION));
    info.systemLangCode = QLocale::system().name().left(2).toLower();
    info.langCode = effectiveLanguage(m_settings);
    m_session->setClientInfo(info);
    m_session->setSessionFile(dataDir() + QLatin1String("/session.dat"));

    m_media = new MediaCache(m_session, this);
    m_media->setDirectory(dataDir() + QLatin1String("/media"));
    m_chats = new ChatsModel(m_session, m_media, this);
    m_chat = new MessagesModel(m_session, m_media, this);
    m_chat->setPreviewMode(imagePreview());   // 0 Thumbnail (default), 1 Full, 2 None
    m_chat->setEmojiMode(emojiMode());        // 0 Off (default), 1 private chats only, 2 everywhere
    m_chat->setEmojiPixelSize(emojiPixelSize());
    m_topics = new TopicsModel(m_session, this);
    m_contacts = new PhoneBook(this);
    // Before the picker: applyDownloadFolder settles where thumbnails go, and building the
    // first Thumbnailer fixes that path for the rest of the run.
    applyDownloadFolder();
    m_imagePicker = new ImagePicker(this);
    Thumbnailer::discardLegacyCache();   // thumbnails used to sit in the unreachable C:/Data
    m_session->setProxy(proxyEnabled(), proxyHost(), proxyPort().toInt(), proxyUser(), proxyPass(),
                        proxyKind() == 1 ? decodeProxySecret(proxySecret()) : QByteArray());

    m_recorder = new VoiceRecorder(this);
    connect(m_recorder, SIGNAL(started()), this, SIGNAL(recordingChanged()));
    connect(m_recorder, SIGNAL(recorded(QString,int,QByteArray)), this, SLOT(onRecorded(QString,int,QByteArray)));
    connect(m_recorder, SIGNAL(failed(QString)), this, SLOT(onRecordFailed(QString)));
    m_notifier = new Notifier(this);
    m_notifier->setSoundVolume(soundVolume());
    m_notifier->setVibrationMs(vibrationMsFor(vibrationLength()));

    // Optional status-bar ("envelope") notifications on Belle via Pigler. init() quietly fails
    // (and everything stays as-is) when Pigler is not installed, or on S^3/Anna.
    m_pigler = new PiglerNotifier(this);
#ifdef SGM_UID3
    m_pigler->init(QLatin1String("Symbigram"), SGM_UID3);
#else
    m_pigler->init(QLatin1String("Symbigram"), 0);
#endif
    connect(m_pigler, SIGNAL(tapped(QString)), this, SIGNAL(openChatRequested(QString)));

    connect(m_session, SIGNAL(stateChanged()), this, SLOT(onSessionState()));
    connect(m_session, SIGNAL(disconnected(QString)), this, SLOT(onSessionDisconnected(QString)));
    connect(m_session, SIGNAL(signedIn()), this, SLOT(onSignedIn()));
    connect(m_session, SIGNAL(signedOut(QString)), this, SLOT(onSignedOut(QString)));
    connect(m_session, SIGNAL(loginError(QString)), this, SLOT(onLoginError(QString)));
    connect(m_session, SIGNAL(qrChanged()), this, SLOT(onLoginChanged()));
    connect(m_session, SIGNAL(passwordNeededChanged()), this, SLOT(onLoginChanged()));
    connect(m_session, SIGNAL(codeNeededChanged()), this, SLOT(onLoginChanged()));
    connect(m_session, SIGNAL(selfChanged()), this, SIGNAL(selfChanged()));
    connect(m_session, SIGNAL(messageReceived(TgMessage)), this, SLOT(onMessage(TgMessage)));
    connect(m_session, SIGNAL(peerResolved(TgPeer)), this, SLOT(onPeerResolved(TgPeer)));
    connect(m_session, SIGNAL(peersFound(QString,QList<TgPeer>)), this, SLOT(onPeersFound(QString,QList<TgPeer>)));
    connect(m_session, SIGNAL(secretChatRequested(int,qint64)), this, SLOT(onSecretRequested(int,qint64)));
    connect(m_session, SIGNAL(secretChatReady(int)), this, SLOT(onSecretReady(int)));
    connect(m_session, SIGNAL(secretMessageReceived(int,qint64,QString,int,bool,int)), this, SLOT(onSecretMessage(int,qint64,QString,int,bool,int)));
    connect(m_session, SIGNAL(resolveFailed(QString)), this, SLOT(onResolveFailed(QString)));
    connect(m_session, SIGNAL(inviteChecked(TgInvite)), this, SLOT(onInviteChecked(TgInvite)));
    connect(m_session, SIGNAL(joined(TgPeer)), this, SLOT(onJoined(TgPeer)));
    connect(m_session, SIGNAL(leftChat(TgPeer)), this, SLOT(onLeftChat(TgPeer)));
    connect(m_session, SIGNAL(notice(QString)), this, SLOT(onNotice(QString)));
    connect(m_session, SIGNAL(log(QString)), this, SLOT(onSessionLog(QString)));
    connect(m_chat, SIGNAL(sendFailed(QString)), this, SLOT(onNotice(QString)));

    m_reconnect = new QTimer(this);
    m_reconnect->setSingleShot(true);
    connect(m_reconnect, SIGNAL(timeout()), this, SLOT(onReconnectTimer()));

    qApp->installEventFilter(this);
    logOwner = this;
    loggingEnabled = logging();
    openLogFile(loggingEnabled);   // so a run that freezes still leaves its log on disk
}

AppController::~AppController()
{
    m_session->disconnectFromServer();
    if (m_netSession) m_netSession->close();
}

namespace
{
    /// Adds up, and optionally deletes, every file under `dir`, recursing - except inside a
    /// directory listed in `keep`. Returns the bytes counted or freed.
    ///
    /// `keep` is what makes this safe to point at C:/Data/Symbigram: the installed language
    /// add-on packs live in its translations subfolder and must survive a cache clear, and the
    /// picker's thumbnails are accounted for separately so they would otherwise be counted twice.
    qint64 sweepFolder(const QString &dir, const QStringList &keep, bool remove)
    {
        const QDir d(dir);
        if (!d.exists()) return 0;
        const QString here = QDir::cleanPath(d.absolutePath());
        for (int i = 0; i < keep.size(); ++i)
            if (here.compare(keep.at(i), Qt::CaseInsensitive) == 0) return 0;

        qint64 total = 0;
        const QFileInfoList entries =
            d.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        for (int i = 0; i < entries.size(); ++i) {
            const QFileInfo &fi = entries.at(i);
            if (fi.isDir()) {
                total += sweepFolder(fi.absoluteFilePath(), keep, remove);
                continue;
            }
            const qint64 size = fi.size();
            if (!remove) { total += size; continue; }
            if (QFile::remove(fi.absoluteFilePath())) total += size;
        }
        return total;
    }
}

qint64 AppController::sweepDownloadFolders(bool remove) const
{
    // The folders Symbigram downloads into, on whichever drives are actually fitted - a phone
    // with no memory card simply contributes fewer of them.
    QStringList keep;
    keep << QDir::cleanPath(QDir(translationsDir()).absolutePath());
    keep << QDir::cleanPath(QDir(Thumbnailer::cacheDir()).absolutePath());

    qint64 total = 0;
    const QStringList drives = presentDriveLetters();
    for (int i = 0; i < drives.size(); ++i)
        total += sweepFolder(folderForDrive(drives.at(i)), keep, remove);
    return total;
}

QString AppController::dataDir()
{
    QString base = QDesktopServices::storageLocation(QDesktopServices::DataLocation);
#ifndef Q_OS_SYMBIAN
    // Desktop testing: a separate data folder per scenario (e.g. an empty one for the
    // login page).
    if (!qgetenv("SGM_DATA_DIR").isEmpty()) base = QString::fromLocal8Bit(qgetenv("SGM_DATA_DIR"));
#endif
    if (base.isEmpty()) base = QDir::homePath() + QLatin1String("/.symbigram");
    QDir().mkpath(base);
    return base;
}

bool AppController::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::ApplicationActivate) {
        m_foreground = true;
        if (m_notifier->pendingCount() > 0) m_notifier->setPendingCount(0);
        m_pigler->clearAll();          // coming to the foreground clears the status-bar entries
        m_session->setOnline(true);
    } else if (event->type() == QEvent::ApplicationDeactivate) {
        m_foreground = false;
        m_session->setOnline(false);
    }
    return QObject::eventFilter(watched, event);
}

// -- properties ----------------------------------------------------------------------------------

void AppController::setState(const QString &s)
{
    if (m_state == s) return;
    m_state = s;
    emit stateChanged();
}

void AppController::setBusy(bool b)
{
    if (m_busy == b) return;
    m_busy = b;
    emit busyChanged();
}

void AppController::setNotice(const QString &n)
{
    m_notice = n;
    emit noticeChanged();
}

void AppController::clearNotice() { setNotice(QString()); }
void AppController::onNotice(const QString &text) { setNotice(text); }

QString AppController::thumbnailCacheInfo() const
{
    // Shown so the folder can be found and emptied by hand; the app never clears it.
    const qint64 b = Thumbnailer::cacheBytes();
    const QString size = b >= 1048576 ? tr("%1 MB").arg(double(b) / 1048576.0, 0, 'f', 1)
                       : (b >= 1024 ? tr("%1 KB").arg(int(b / 1024)) : tr("%1 B").arg(b));
    return tr("%1 in %2").arg(size, QDir::toNativeSeparators(Thumbnailer::cacheDir()));
}

QString AppController::cacheSize() const
{
    // Counts the scratch too, so the figure matches what "Clear cache" actually frees.
    // Thumbnails are deliberately NOT included: Clear cache leaves them alone, and this figure
    // has to match what it frees. They are reported on their own row instead.
    qint64 b = (m_media ? m_media->cacheBytes() : 0) + MessagesModel::scratchBytes(m_downloadPath)
             + sweepDownloadFolders(false);
    if (b >= 1048576) return tr("%1 MB").arg(double(b) / 1048576.0, 0, 'f', 1);
    if (b >= 1024) return tr("%1 KB").arg(int(b / 1024));
    return tr("%1 B").arg(b);
}

void AppController::clearCache()
{
    if (!m_media) return;
    // The private cache, plus our own scratch copies that have to sit in a public folder.
    // Anything the user saved or opened keeps its real name and is left alone.
    // The picker's thumbnails are not touched - rebuilding them for a full card is the slow
    // thing they exist to prevent. sweepDownloadFolders() excludes their folder for that reason,
    // and Settings shows where to empty it by hand.
    qint64 freed = m_media->clearCache() + MessagesModel::clearScratch(m_downloadPath)
                 + sweepDownloadFolders(true);
    QString human = freed >= 1048576 ? tr("%1 MB").arg(double(freed) / 1048576.0, 0, 'f', 1)
                  : (freed >= 1024 ? tr("%1 KB").arg(int(freed / 1024)) : tr("%1 B").arg(freed));
    setNotice(tr("Cache cleared (%1 freed).").arg(human));
    emit cacheChanged();
}

QString AppController::connection() const
{
    switch (m_session->state()) {
    case TelegramSession::Disconnected: return QLatin1String("offline");
    case TelegramSession::Online: return QLatin1String("online");
    default: return QLatin1String("connecting");
    }
}

QString AppController::loginStatus() const
{
    if (m_state != QLatin1String("login")) return QString();
    switch (m_session->state()) {
    case TelegramSession::Disconnected: return tr("Not connected.");
    case TelegramSession::Connecting: return m_session->isSignedIn() ? tr("Connecting...") : tr("Connecting and creating the encryption key...");
    case TelegramSession::LoggingIn:
        if (m_checkingPassword) return tr("Checking the password (this takes a few seconds)...");
        if (m_session->passwordNeeded()) return tr("This account has two-step verification. Enter the password.");
        if (m_loginMethod == QLatin1String("phone")) {
            if (m_session->codeNeeded()) return m_codeBusy ? tr("Signing in...") : tr("Enter the code Telegram sent to %1.").arg(loginPhone());
            return m_codeBusy ? tr("Requesting a code...") : tr("Enter your phone number, with the country code, to get a code.");
        }
        return m_session->qrUrl().isEmpty() ? tr("Requesting a sign-in code...") : tr("Waiting for the code to be scanned...");
    default: return tr("Signing in...");
    }
}

bool AppController::codeNeeded() const { return m_session->codeNeeded(); }

QString AppController::loginPhone() const
{
    QString digits = m_session->loginPhone();
    return digits.isEmpty() ? QString() : QLatin1Char('+') + digits;
}

QString AppController::qrToken() const
{
    QString url = m_session->qrUrl();
    const QString prefix = QLatin1String("tg://login?token=");
    return url.startsWith(prefix) ? url.mid(prefix.size()) : QString();
}

int AppController::qrExpires() const { return m_session->qrExpires(); }
bool AppController::passwordNeeded() const { return m_session->passwordNeeded(); }
QString AppController::passwordHint() const { return m_session->passwordHint(); }
QString AppController::version() const { return QLatin1String(SGM_STR(APP_VERSION)); }
static int clampMode(int m) { return (m < 0 || m > 2) ? 1 : m; }

int AppController::soundMode() const { return clampMode(m_settings.value(QLatin1String(KeySoundMode), 1).toInt()); }
void AppController::setSoundMode(int mode)
{
    if (mode < 0 || mode > 2 || mode == soundMode()) return;
    m_settings.setValue(QLatin1String(KeySoundMode), mode);
    emit settingsChanged();
}
int AppController::vibrationMode() const { return clampMode(m_settings.value(QLatin1String(KeyVibrationMode), 1).toInt()); }
void AppController::setVibrationMode(int mode)
{
    if (mode < 0 || mode > 2 || mode == vibrationMode()) return;
    m_settings.setValue(QLatin1String(KeyVibrationMode), mode);
    emit settingsChanged();
}
int AppController::popupMode() const
{
    int m = m_settings.value(QLatin1String(KeyPopupMode), 1).toInt();   // default: first message
    return (m < 0 || m > 2) ? 1 : m;
}
void AppController::setPopupMode(int mode)
{
    if (mode < 0 || mode > 2 || mode == popupMode()) return;
    m_settings.setValue(QLatin1String(KeyPopupMode), mode);
    emit settingsChanged();
}
int AppController::soundVolume() const
{
    int v = m_settings.value(QLatin1String(KeySoundVolume), 0).toInt();
    return (v < 0 || v > 2) ? 0 : v;
}

void AppController::setSoundVolume(int level)
{
    if (level < 0 || level > 2 || level == soundVolume()) return;
    m_settings.setValue(QLatin1String(KeySoundVolume), level);
    if (m_notifier) m_notifier->setSoundVolume(level);
    emit settingsChanged();
}

QStringList AppController::soundVolumeNames() const
{
    return QStringList() << tr("Low") << tr("Medium") << tr("Loud");
}

int AppController::vibrationLength() const
{
    int v = m_settings.value(QLatin1String(KeyVibrationLength), 0).toInt();
    return (v < 0 || v > 4) ? 0 : v;
}

void AppController::setVibrationLength(int index)
{
    if (index < 0 || index > 4 || index == vibrationLength()) return;
    m_settings.setValue(QLatin1String(KeyVibrationLength), index);
    if (m_notifier) m_notifier->setVibrationMs(vibrationMsFor(index));
    emit settingsChanged();
}

QStringList AppController::vibrationLengthNames() const
{
    return QStringList() << tr("Short (0.4 s)") << tr("1 second") << tr("2 seconds")
                         << tr("3 seconds") << tr("5 seconds");
}

int AppController::vibrationMsFor(int index)
{
    static const int ms[5] = { 400, 1000, 2000, 3000, 5000 };
    return ms[(index < 0 || index > 4) ? 0 : index];
}

QStringList AppController::popupModeNames() const
{
    QStringList names;
    names << tr("Off") << tr("First message only") << tr("Every message");
    return names;
}
bool AppController::groupNotifications() const { return m_settings.value(QLatin1String(KeyGroupNotifications), true).toBool(); }
void AppController::setGroupNotifications(bool on) { m_settings.setValue(QLatin1String(KeyGroupNotifications), on); emit settingsChanged(); }

bool AppController::saveToGallery() const { return m_settings.value(QLatin1String(KeySaveToGallery), false).toBool(); }
void AppController::setSaveToGallery(bool on)
{
    m_settings.setValue(QLatin1String(KeySaveToGallery), on);
    if (m_chat) m_chat->setSaveToGallery(on);
    emit settingsChanged();
}

// Image Preview: 0 = Thumbnail (show the blurred placeholder, load a photo on tap), 1 = Full
// (fetch and show photo previews automatically). Does not change what Save/Open download.
int AppController::imagePreview() const
{
    // 0 stays Thumbnail so an existing setting keeps its meaning; None was added as 2 rather
    // than inserted at the front, which would have silently switched everyone over to it.
    const int v = m_settings.value(QLatin1String(KeyImagePreview), 0).toInt();
    return (v >= 0 && v <= 2) ? v : 0;
}
void AppController::setImagePreview(int mode)
{
    if (mode == imagePreview()) return;
    m_settings.setValue(QLatin1String(KeyImagePreview), (mode >= 0 && mode <= 2) ? mode : 0);
    if (m_chat) m_chat->setPreviewMode(imagePreview());
    emit settingsChanged();
}
QString AppController::translationsDir()
{
#ifdef Q_OS_SYMBIAN
    return QLatin1String("C:/Data/Symbigram/translations");
#else
    return QCoreApplication::applicationDirPath() + QLatin1String("/translations");
#endif
}

QVariantList AppController::availableLanguages() const
{
    struct Builtin { const char *code; const char *name; };
    static const Builtin builtin[] = {
        { "", "\x53\x79\x73\x74\x65\x6D\x20\x64\x65\x66\x61\x75\x6C\x74" },
        { "en", "\x45\x6E\x67\x6C\x69\x73\x68" },
        { "ru", "\xD0\xA0\xD1\x83\xD1\x81\xD1\x81\xD0\xBA\xD0\xB8\xD0\xB9" },
        { "uk", "\xD0\xA3\xD0\xBA\xD1\x80\xD0\xB0\xD1\x97\xD0\xBD\xD1\x81\xD1\x8C\xD0\xBA\xD0\xB0" }
    };
    const int builtinCount = int(sizeof(builtin) / sizeof(builtin[0]));

    QVariantList out;
    QSet<QString> seen;
    for (int i = 0; i < builtinCount; ++i) {
        QVariantMap e;
        e[QLatin1String("code")] = QLatin1String(builtin[i].code);
        e[QLatin1String("name")] = QString::fromUtf8(builtin[i].name);
        out.append(e);
        seen.insert(QLatin1String(builtin[i].code));
    }

    // Anything an add-on pack installed. The native name comes from the small table below when we
    // know it, otherwise from Qt's English name for the locale - so a brand new pack still shows
    // something readable without changing this code.
    QDir dir(translationsDir());
    QStringList packs = dir.entryList(QStringList() << QLatin1String("symbigram_*.qm"), QDir::Files);
    for (int i = 0; i < packs.size(); ++i) {
        QString code = packs.at(i);
        code = code.mid(code.indexOf(QLatin1Char('_')) + 1);
        code.chop(3);                                  // ".qm"
        if (code.isEmpty() || seen.contains(code)) continue;
        seen.insert(code);
        QVariantMap e;
        e[QLatin1String("code")] = code;
        e[QLatin1String("name")] = nativeLanguageName(code);
        out.append(e);
    }
    return out;
}

int AppController::fontSize() const
{
    // Small (1) is the original size; Medium (2) is the default, a notch larger.
    int v = m_settings.value(QLatin1String(KeyFontSize), 2).toInt();
    return (v < 0 || v > 4) ? 2 : v;
}

void AppController::setFontSize(int index)
{
    if (index < 0 || index > 4 || index == fontSize()) return;
    m_settings.setValue(QLatin1String(KeyFontSize), index);
    if (m_chat) m_chat->setEmojiPixelSize(emojiPixelSize());   // emoji follow the text size
    emit settingsChanged();
}

int AppController::emojiMode() const
{
    // Default 0 = Off. See the note on the declaration for why.
    const int v = m_settings.value(QLatin1String(KeyEmojiMode), 0).toInt();
    return (v >= 0 && v <= 2) ? v : 0;
}

void AppController::setEmojiMode(int mode)
{
    if (mode < 0 || mode > 2 || mode == emojiMode()) return;
    m_settings.setValue(QLatin1String(KeyEmojiMode), mode);
    if (m_chat) m_chat->setEmojiMode(mode);
    emit settingsChanged();
}

QStringList AppController::emojiModeNames() const
{
    return QStringList() << tr("Off") << tr("Private chats only") << tr("Everywhere");
}

int AppController::emojiPixelSize() const
{
    // Emoji read best a little larger than the text beside them, and the artwork is bundled at
    // 24px - so Medium lands near 1:1 and nothing is upscaled much at either end.
    return qRound(20.0 * fontScale());
}

QVariantList AppController::emojiPalette() const
{
    // paletteOrder() rather than the table's own order: the table is sorted by code point, which
    // puts the classic yellow smileys nine rows down behind check marks, stars, hands and hearts.
    // Those smileys are the ones most often wanted, so they come first.
    const QList<uint> order = EmojiText::paletteOrder();
    QVariantList out;
    for (int i = 0; i < order.size(); ++i) {
        const uint cp = order.at(i);
        QVariantMap m;
        m.insert(QLatin1String("url"), EmojiText::artworkUrl(cp));
        m.insert(QLatin1String("code"), EmojiText::shortcodeFor(cp));
        m.insert(QLatin1String("name"), EmojiText::name(cp));
        out.append(m);
    }
    return out;
}

QStringList AppController::fontSizeNames() const
{
    return QStringList() << tr("Extra small") << tr("Small") << tr("Medium")
                         << tr("Large") << tr("Extra large");
}

qreal AppController::fontScale() const
{
    static const qreal scale[5] = { 0.8, 1.0, 1.15, 1.3, 1.5 };
    return scale[fontSize()];
}

QString AppController::memoryInfo() const
{
    QStringList out;
#ifdef Q_OS_SYMBIAN
    // Available() and AllocSize() are statics on User; Size() and MaxLength() belong to the
    // allocator itself. MaxLength() is the ceiling EPOCHEAPSIZE set, read rather than assumed.
    TInt biggest = 0;
    const TInt freeInHeap = User::Available(biggest);
    TInt allocated = 0;
    const TInt cells = User::AllocSize(allocated);
    const TInt heapSize = User::Allocator().Size();
    const TInt heapMax = User::Allocator().MaxLength();

    out << tr("Heap in use: %1 KB in %2 blocks").arg(allocated / 1024).arg(cells);
    out << tr("Heap committed: %1 KB of %2 KB max").arg(heapSize / 1024).arg(heapMax / 1024);
    // The pair that tells the two failures apart. A large "free" beside a small "largest block"
    // is fragmentation; both small means the ceiling above is simply in reach.
    out << tr("Free in heap: %1 KB, largest block %2 KB").arg(freeInHeap / 1024).arg(biggest / 1024);
    TInt freeRam = 0;
    if (HAL::Get(HALData::EMemoryRAMFree, freeRam) == KErrNone)
        out << tr("Free RAM (phone): %1 KB").arg(freeRam / 1024);
#else
    out << tr("Heap figures are only available on the phone.");
#endif
    if (m_session) {
        const int total = m_session->peers().count();
        const int transient = m_session->peers().transientCount();
        // Growth here used to be unbounded, and it is the likeliest thing to be behind a
        // "Memory full" after hours in busy groups, so it is worth being able to read off.
        out << tr("Peers cached: %1 (%2 evictable, cap %3)")
               .arg(total).arg(transient).arg(int(TgPeerCache::KTransientLimit));
    }
    return out.join(QLatin1String("\n"));
}

QStringList AppController::imagePreviewNames() const { return QStringList() << tr("Thumbnail") << tr("Full") << tr("None"); }
bool AppController::autoConnect() const { return m_settings.value(QLatin1String(KeyAutoConnect), true).toBool(); }
void AppController::setAutoConnect(bool on) { m_settings.setValue(QLatin1String(KeyAutoConnect), on); emit settingsChanged(); }
bool AppController::logging() const { return m_settings.value(QLatin1String(KeyLogging), false).toBool(); }
void AppController::setLogging(bool on)
{
    m_settings.setValue(QLatin1String(KeyLogging), on);
    loggingEnabled = on;
    openLogFile(on);
    if (!on) { logLines().clear(); emit logChanged(); }   // stop collecting and empty the ring
    emit settingsChanged();
}

void AppController::openLogFile(bool on)
{
    if (logFile) { logFile->close(); delete logFile; logFile = 0; }
    if (!on) return;
    logFile = new QFile(logFilePath());
    // Truncated on each run: one session's worth is what gets sent, and an ever-growing file on
    // a phone is its own problem.
    if (!logFile->open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        delete logFile;
        logFile = 0;
        return;
    }
    QTextStream out(logFile);
    out << QLatin1String("Symbigram ") << QLatin1String(SGM_STR(APP_VERSION))
        << QLatin1String(" log started ")
        << QDateTime::currentDateTime().toString(Qt::ISODate) << endl;
    out.flush();
    logFile->flush();
}

// -- download folder (Settings: which drive receives saved files) ----------------------------------

QStringList AppController::presentDriveLetters()
{
    QStringList out;
    const char *const cands[] = { "C:", "E:", "F:" };
    for (int i = 0; i < 3; ++i) {
        QString d = QLatin1String(cands[i]);
        if (QDir(d + QLatin1String("/")).exists()) out << d;
    }
    if (out.isEmpty()) out << QLatin1String("C:");
    return out;
}

QString AppController::folderForDrive(const QString &drive)
{
    // C: keeps files in the user area (C:\Data); a card/mass drive uses its root.
    if (drive == QLatin1String("C:")) return QLatin1String("C:/Data/Symbigram");
    return drive + QLatin1String("/Symbigram");
}

void AppController::applyThumbnailFolder()
{
    // A subfolder of the cache folder, so there is one setting rather than two that can disagree:
    // move the cache and the thumbnails move with it. Clear cache still spares them - sweepFolder
    // skips any directory in its keep list, and cacheDir() is on it.
    if (m_downloadPath.isEmpty()) return;
    Thumbnailer::setCacheDir(m_downloadPath + QLatin1String("/thumbnails"));
}

QStringList AppController::downloadDrives() const
{
    QStringList letters = presentDriveLetters();
    QStringList labels;
    for (int i = 0; i < letters.size(); ++i) {
        QString d = letters.at(i);
        QString name = d == QLatin1String("C:") ? tr("Phone memory")
                     : d == QLatin1String("E:") ? tr("Mass memory")
                     : tr("Memory card");
        labels << QString::fromLatin1("%1 (%2)").arg(name, d);
    }
    return labels;
}

int AppController::downloadDriveIndex() const
{
    QStringList letters = presentDriveLetters();
    QString sel = m_settings.value(QLatin1String(KeyDownloadDrive)).toString();
    int i = letters.indexOf(sel);
    if (i >= 0) return i;
    // Default: prefer a card / mass memory (last present non-C:), else phone memory.
    for (int j = letters.size() - 1; j >= 0; --j) if (letters.at(j) != QLatin1String("C:")) return j;
    return 0;
}

void AppController::setDownloadDriveIndex(int index)
{
    QStringList letters = presentDriveLetters();
    if (index < 0 || index >= letters.size()) return;
    m_settings.setValue(QLatin1String(KeyDownloadDrive), letters.at(index));
    m_settings.remove(QLatin1String(KeyDownloadCustom));   // a drive choice overrides a picked folder
    applyDownloadFolder();
    emit settingsChanged();
}

QString AppController::downloadFolder() const
{
    QString custom = m_settings.value(QLatin1String(KeyDownloadCustom)).toString();
    if (!custom.isEmpty()) return QDir::toNativeSeparators(custom);
    QStringList letters = presentDriveLetters();
    int i = downloadDriveIndex();
    return QDir::toNativeSeparators(folderForDrive(letters.at(i)));
}

bool AppController::downloadCustom() const
{
    return !m_settings.value(QLatin1String(KeyDownloadCustom)).toString().isEmpty();
}

void AppController::chooseDownloadFolder()
{
    QString start = m_settings.value(QLatin1String(KeyDownloadCustom)).toString();
    if (start.isEmpty()) { QStringList l = presentDriveLetters(); start = folderForDrive(l.at(downloadDriveIndex())); }
    QDir().mkpath(start);
    QString dir = QFileDialog::getExistingDirectory(0, tr("Choose download folder"), start);
    if (dir.isEmpty()) return;                       // cancelled
    m_settings.setValue(QLatin1String(KeyDownloadCustom), QDir::fromNativeSeparators(dir));
    applyDownloadFolder();
    emit settingsChanged();
}

void AppController::applyDownloadFolder()
{
    // Make sure a Symbigram folder exists on every present drive, and point the chat model
    // at the chosen one.
    QStringList letters = presentDriveLetters();
    for (int i = 0; i < letters.size(); ++i) QDir().mkpath(folderForDrive(letters.at(i)));
    QString custom = m_settings.value(QLatin1String(KeyDownloadCustom)).toString();
    QString chosen = custom.isEmpty() ? folderForDrive(letters.at(downloadDriveIndex())) : custom;
    QDir().mkpath(chosen);
    m_downloadPath = chosen;
    if (m_chat) {
        m_chat->setDownloadFolder(chosen);
        m_chat->setSaveToGallery(saveToGallery());   // the Images folder hangs off this one
    }
    applyThumbnailFolder();
}

// -- voice recording -------------------------------------------------------------------------------

bool AppController::recording() const { return m_recorder && m_recorder->recording(); }
int AppController::recordingMs() const { return m_recorder ? m_recorder->elapsedMs() : 0; }

void AppController::startRecording()
{
    if (!m_session->isOnline()) { setNotice(tr("Not connected.")); return; }
    if (m_chat->peerKey().isEmpty() || m_chat->peerIsChannel() || m_chat->isSecret()) {
        setNotice(tr("Cannot record a voice message here."));
        return;
    }
    m_recorder->start(m_downloadPath);
    emit recordingChanged();
}

void AppController::stopRecording()
{
    m_recorder->stop();
    emit recordingChanged();
}

void AppController::cancelRecording()
{
    m_recorder->cancel();
    emit recordingChanged();
}

void AppController::onRecorded(const QString &oggPath, int durationSec, const QByteArray &waveform)
{
    if (m_chat->peerKey().isEmpty()) { emit recordingChanged(); return; }
    // A voice message answers a reply and belongs to a topic exactly as a photo does.
    m_session->sendVoice(m_chat->peer(), oggPath, durationSec, waveform,
                         m_chat->takeReplyTo(), m_chat->topicId());
    setNotice(tr("Sending the voice message..."));
    emit recordingChanged();
}

void AppController::onRecordFailed(const QString &error)
{
    setNotice(error);
    emit recordingChanged();
}

// -- SOCKS5 proxy ----------------------------------------------------------------------------------

bool AppController::proxyEnabled() const { return m_settings.value(QLatin1String(KeyProxyEnabled), false).toBool(); }
QString AppController::proxyHost() const { return m_settings.value(QLatin1String(KeyProxyHost)).toString(); }
QString AppController::proxyPort() const { return m_settings.value(QLatin1String(KeyProxyPort)).toString(); }
QString AppController::proxyUser() const { return m_settings.value(QLatin1String(KeyProxyUser)).toString(); }
QString AppController::proxyPass() const { return m_settings.value(QLatin1String(KeyProxyPass)).toString(); }
int AppController::proxyKind() const { return m_settings.value(QLatin1String(KeyProxyKind), 0).toInt(); }
QString AppController::proxySecret() const { return m_settings.value(QLatin1String(KeyProxySecret)).toString(); }

QByteArray AppController::decodeProxySecret(const QString &text)
{
    // Secrets are published as hex, and sometimes (mostly for FakeTLS) as base64url. Accept both
    // and let the transport judge the length: 16 bytes plain, 17 with a "dd"/"ee" mode byte.
    QString t = text.trimmed();
    t.remove(QLatin1Char(' '));
    if (t.isEmpty()) return QByteArray();

    bool hex = (t.size() % 2) == 0;
    for (int i = 0; hex && i < t.size(); ++i) {
        const QChar c = t.at(i).toLower();
        hex = (c >= QLatin1Char('0') && c <= QLatin1Char('9')) || (c >= QLatin1Char('a') && c <= QLatin1Char('f'));
    }
    if (hex) return QByteArray::fromHex(t.toLatin1());

    QString b64 = t;
    b64.replace(QLatin1Char('-'), QLatin1Char('+')).replace(QLatin1Char('_'), QLatin1Char('/'));
    while (b64.size() % 4) b64 += QLatin1Char('=');
    return QByteArray::fromBase64(b64.toLatin1());
}

void AppController::saveProxy(bool enabled, const QString &host, const QString &port, const QString &user,
                             const QString &pass, int kind, const QString &secret)
{
    m_settings.setValue(QLatin1String(KeyProxyEnabled), enabled);
    m_settings.setValue(QLatin1String(KeyProxyHost), host.trimmed());
    m_settings.setValue(QLatin1String(KeyProxyPort), port.trimmed());
    m_settings.setValue(QLatin1String(KeyProxyUser), user);
    m_settings.setValue(QLatin1String(KeyProxyPass), pass);
    m_settings.setValue(QLatin1String(KeyProxyKind), kind);
    m_settings.setValue(QLatin1String(KeyProxySecret), secret.trimmed());
    applyProxy();
    emit settingsChanged();
}

bool AppController::parseProxyLink(const QString &link, QString *error)
{
    // Accepts the forms shared in proxy channels: tg://proxy?..., https://t.me/proxy?... and the
    // SOCKS5 equivalents (tg://socks, t.me/socks). The secret may be hex or base64url.
    const QString text = link.trimmed();
    const bool looksProxy = text.contains(QLatin1String("proxy"), Qt::CaseInsensitive)
                         || text.contains(QLatin1String("socks"), Qt::CaseInsensitive);
    if (text.indexOf(QLatin1Char('?')) < 0 || !looksProxy) {
        if (error) *error = tr("That does not look like a proxy link.");
        return false;
    }

    const QUrl url(text);
    const QString server = url.queryItemValue(QLatin1String("server"));
    const QString port = url.queryItemValue(QLatin1String("port"));
    const QString secret = url.queryItemValue(QLatin1String("secret"));
    if (server.isEmpty() || port.isEmpty()) {
        if (error) *error = tr("The link is missing the server or port.");
        return false;
    }

    if (secret.isEmpty()) {
        // No secret: a SOCKS5 link.
        m_pendingProxyMtproto = false;
        m_pendingProxyServer = server;
        m_pendingProxyPort = port;
        m_pendingProxySecret.clear();
        m_pendingProxyUser = url.queryItemValue(QLatin1String("user"));
        m_pendingProxyPass = url.queryItemValue(QLatin1String("pass"));
        return true;
    }

    const QByteArray raw = decodeProxySecret(secret);
    // Three shapes are valid: 16 bytes plain, "dd" + 16 for padded framing, and "ee" + 16 + the
    // proxy's domain for FakeTLS - the last runs well past 17 bytes, so no exact-length test.
    const bool padded = (raw.size() == 17 && uchar(raw.at(0)) == 0xdd);
    const bool fakeTls = (raw.size() >= 17 && uchar(raw.at(0)) == 0xee);
    if (raw.size() != 16 && !padded && !fakeTls) {
        if (error) *error = tr("That secret is not a valid length.");
        return false;
    }

    m_pendingProxyMtproto = true;
    m_pendingProxyServer = server;
    m_pendingProxyPort = port;
    m_pendingProxySecret = secret.trimmed();
    m_pendingProxyUser.clear();
    m_pendingProxyPass.clear();
    return true;
}

bool AppController::applyProxyLink(const QString &link)
{
    // The Settings route: the user is already in the proxy dialog, so this applies at once.
    QString error;
    if (!parseProxyLink(link, &error)) { setNotice(error); return false; }
    acceptProxyLink();
    return true;
}

bool AppController::offerProxyLink(const QString &link)
{
    // The tapped-in-a-chat route. Switching proxy reroutes everything through a stranger's
    // server and reconnects, so it is confirmed first rather than applied on a tap.
    QString error;
    if (!parseProxyLink(link, &error)) { setNotice(error); return true; }   // handled, just refused
    emit proxyLinkOffered(QString::fromLatin1("%1:%2").arg(m_pendingProxyServer, m_pendingProxyPort),
                          m_pendingProxyMtproto);
    return true;
}

void AppController::acceptProxyLink()
{
    if (m_pendingProxyServer.isEmpty()) return;
    saveProxy(true, m_pendingProxyServer, m_pendingProxyPort, m_pendingProxyUser, m_pendingProxyPass,
              m_pendingProxyMtproto ? 1 : 0, m_pendingProxySecret);
    setNotice(tr("Proxy set to %1:%2.").arg(m_pendingProxyServer, m_pendingProxyPort));
}

void AppController::setProxyEnabled(bool on)
{
    m_settings.setValue(QLatin1String(KeyProxyEnabled), on);
    applyProxy();
    emit settingsChanged();
}

void AppController::applyProxy()
{
    // The secret only travels when the MTProto kind is selected, so switching back to SOCKS5
    // does not quietly keep obfuscating.
    m_session->setProxy(proxyEnabled(), proxyHost(), proxyPort().toInt(), proxyUser(), proxyPass(),
                        proxyKind() == 1 ? decodeProxySecret(proxySecret()) : QByteArray());
    // Reconnect so the change takes effect on a live connection.
    bool wasConnected = m_session->state() != TelegramSession::Disconnected;
    if (wasConnected) m_session->disconnectFromServer();
    if (m_wantOnline) { m_reconnect->stop(); m_reconnectDelay = ReconnectMinMs; m_reconnectTries = 0; connectSession(); }
}
QString AppController::myName() const { return m_session->selfName(); }

QString AppController::mySubtitle() const
{
    TgPeerInfo me = m_session->selfInfo();
    if (!me.username.isEmpty()) return QLatin1Char('@') + me.username;
    if (!me.phone.isEmpty()) return QLatin1Char('+') + me.phone;
    return QString();
}

QString AppController::language() const
{
    return effectiveLanguage(m_settings);
}

void AppController::setLanguage(const QString &lang)
{
    m_settings.setValue(QLatin1String(KeyLanguage), lang);
    emit settingsChanged();
}

QString AppController::effectiveLanguage(const QSettings &settings)
{
    const QString chosen = settings.value(QLatin1String(KeyLanguage)).toString();
    if (!chosen.isEmpty()) return chosen;
    const QString sys = QLocale::system().name().left(2).toLower();
    return (sys == QLatin1String("ru") || sys == QLatin1String("uk")) ? sys : QString::fromLatin1("en");
}

// -- start / network ---------------------------------------------------------------------------------

void AppController::start()
{
    setState(QLatin1String("starting"));
    setBusy(true);
    // On the phone a socket without an open QNetworkSession either fails or prompts for an
    // access point every time. Open the default configuration once, up front.
    m_netMgr = new QNetworkConfigurationManager(this);
    const QNetworkConfiguration cfg = m_netMgr->defaultConfiguration();
    if (!cfg.isValid() || !(m_netMgr->capabilities() & QNetworkConfigurationManager::NetworkSessionRequired)) {
        continueStart();
        return;
    }
    // Which bearer we actually took. Symbian hands Qt the DEFAULT access point, which can be
    // the cellular APN even with Wi-Fi associated - and then the phone is on a different network
    // from everything else in the house, with the operator free to intercept odd ports. Nothing
    // else in the log distinguishes a 192.168.x address handed out by a carrier from a home one.
    qWarning("tg: access point \"%s\" bearer=%s purpose=%d",
             cfg.name().toLatin1().constData(),
             cfg.bearerName().toLatin1().constData(), int(cfg.purpose()));
    m_netSession = new QNetworkSession(cfg, this);
    connect(m_netSession, SIGNAL(opened()), this, SLOT(onNetworkOpened()));
    connect(m_netSession, SIGNAL(error(QNetworkSession::SessionError)), this, SLOT(onNetworkError()));
    m_netSession->open();
}

void AppController::onNetworkOpened()
{
    // The configuration the session actually ended up on - roaming can move it after open().
    if (m_netSession) {
        const QNetworkConfiguration c = m_netSession->configuration();
        qWarning("tg: network session open on \"%s\" bearer=%s",
                 c.name().toLatin1().constData(), c.bearerName().toLatin1().constData());
    }
    continueStart();
}

void AppController::onNetworkError()
{
    qWarning() << "network session error:" << (m_netSession ? m_netSession->errorString() : QString());
    continueStart();
}

void AppController::continueStart()
{
    static bool started = false;
    if (started) return;
    started = true;

    if (m_session->isSignedIn()) {
        setState(QLatin1String("ready"));
        if (autoConnect()) {
            m_wantOnline = true;
            connectSession();
        } else {
            setBusy(false);
        }
        return;
    }
    // No account: the QR page, connecting right away so the code is ready to scan.
    setState(QLatin1String("login"));
    m_wantOnline = true;
    connectSession();
}

void AppController::connectSession()
{
    setBusy(true);
    m_session->connectToServer();
    emit loginChanged();
}

// -- session events -------------------------------------------------------------------------------

void AppController::onSessionState()
{
    emit connectionChanged();
    emit loginChanged();
    if (m_session->state() == TelegramSession::Online) {
        setBusy(false);
        m_everOnline = true;
        m_reconnectDelay = ReconnectMinMs; m_reconnectTries = 0;
        m_session->setOnline(m_foreground);
    }
    if (m_session->state() == TelegramSession::LoggingIn) setBusy(false);
}

void AppController::onSessionDisconnected(const QString &reason)
{
    setBusy(false);
    m_checkingPassword = false;
    emit loginChanged();
    if (m_wantOnline && !reason.isEmpty()) {
        if (m_state == QLatin1String("ready")) setNotice(tr("Connection lost: %1. Reconnecting...").arg(reason));
        else m_loginError = tr("Connection failed: %1. Retrying...").arg(reason);
        emit loginChanged();
        m_reconnect->start(m_reconnectDelay);
        if (++m_reconnectTries >= ReconnectFastTries)
            m_reconnectDelay = qMin(m_reconnectDelay * 2, ReconnectMaxMs);
    }
}

void AppController::onReconnectTimer()
{
    if (m_wantOnline && m_session->state() == TelegramSession::Disconnected) connectSession();
}

void AppController::onSignedIn()
{
    m_loginError.clear();
    m_checkingPassword = false;
    emit loginChanged();
    setState(QLatin1String("ready"));
}

void AppController::onSignedOut(const QString &reason)
{
    m_chat->close();
    m_pigler->clearAll();
    setBusy(false);
    m_checkingPassword = false;
    m_loginError = reason;
    emit loginChanged();
    setState(QLatin1String("login"));
    // Straight back to a fresh QR code.
    m_wantOnline = true;
    m_reconnectDelay = ReconnectMinMs; m_reconnectTries = 0;
    m_reconnect->start(500);
}

void AppController::onLoginError(const QString &error)
{
    m_loginError = error;
    m_checkingPassword = false;
    m_codeBusy = false;
    emit loginChanged();
}

void AppController::onLoginChanged()
{
    if (m_session->passwordNeeded() == false) m_checkingPassword = false;
    // The code arrived (or the password step took over): the request is no longer in flight.
    if (m_session->codeNeeded() || m_session->passwordNeeded()) m_codeBusy = false;
    emit loginChanged();
}

void AppController::onSessionLog(const QString &line)
{
    if (loggingEnabled) qDebug() << "tg:" << line;
}

bool AppController::appInForeground() const
{
    return m_foreground && m_view && m_view->isActiveWindow();
}

void AppController::onMessage(const TgMessage &m)
{
    if (m.out || m.service) return;
    if (m_session->selfId() && m.fromId == m_session->selfId()) return;
    const bool foreground = appInForeground();
    bool chatOpen = m_chat->peer() == m.peer && foreground;
    if (chatOpen) {
        m_chat->markRead();
        return;
    }
    if (foreground) return;
    if (!notifications()) return;                 // the master switch silences everything, Pigler too

    QString who = m_session->peers().title(m.peer);
    if (m.peer.isGroup()) who = m_session->peers().userName(m.fromId) + QLatin1String(" @ ") + who;
    QString text = m.text.isEmpty() ? m.note : m.text;

    // Pigler (Belle notification-drawer entry) fires for incoming messages while backgrounded. It
    // deliberately ignores the per-chat Telegram mute and the Archive, but DOES respect the
    // groups/channels toggle (user request): a silenced group posts nothing to Pigler either. No-op
    // when Pigler isn't installed. (Cleared when the app comes to the foreground.)
    const bool groupSilenced = m.peer.isGroup() && !groupNotifications() && !m.mentioned;
    if (!groupSilenced)
        m_pigler->showMessage(m.peer.key(), who, text);

    // The pop-up / "new messages" query / vibration still respect the fine-grained silencers: a
    // per-chat mute (from Telegram's notify settings), the Archive, and the groups/channels toggle.
    if (m_session->isArchived(m.peer)) return;
    TgDialog d = m_session->dialog(m.peer);
    if (d.isMuted(int(QDateTime::currentDateTime().toTime_t()))) return;
    if (groupSilenced) return;
    // Each channel: 0 = never, 1 = only the first unread of a burst (count was 0), 2 = every message.
    const bool first = m_notifier->pendingCount() == 0;
    const bool showPopup = popupMode() == 2 || (popupMode() == 1 && first);
    const bool playSound = soundMode() == 2 || (soundMode() == 1 && first);
    const bool vibrate = vibrationMode() == 2 || (vibrationMode() == 1 && first);
    m_notifier->alert(who, text, showPopup, playSound, vibrate);
    m_notifier->setPendingCount(m_notifier->pendingCount() + 1, showPopup);
}

// -- actions ---------------------------------------------------------------------------------------------

void AppController::checkPassword(const QString &password)
{
    if (password.isEmpty()) { m_loginError = tr("Enter the password."); emit loginChanged(); return; }
    m_loginError.clear();
    m_checkingPassword = true;
    emit loginChanged();
    m_session->checkPassword(password);
}

void AppController::usePhoneLogin()
{
    m_loginMethod = QLatin1String("phone");
    m_loginError.clear();
    emit loginChanged();
}

void AppController::useQrLogin()
{
    m_loginMethod = QLatin1String("qr");
    m_loginError.clear();
    m_codeBusy = false;
    m_session->cancelPhoneLogin();          // stop the phone flow, resume the QR code
    emit loginChanged();
}

void AppController::sendLoginCode(const QString &phone)
{
    if (phone.trimmed().isEmpty()) { m_loginError = tr("Enter your phone number."); emit loginChanged(); return; }
    m_loginMethod = QLatin1String("phone");
    m_loginError.clear();
    m_codeBusy = true;
    emit loginChanged();
    m_session->startPhoneLogin(phone);
}

void AppController::submitLoginCode(const QString &code)
{
    if (code.trimmed().isEmpty()) { m_loginError = tr("Enter the code."); emit loginChanged(); return; }
    m_loginError.clear();
    m_codeBusy = true;
    emit loginChanged();
    m_session->submitCode(code);
}

void AppController::resendLoginCode()
{
    m_loginError.clear();
    m_codeBusy = true;
    emit loginChanged();
    m_session->resendCode();
}

void AppController::changeLoginNumber()
{
    m_loginMethod = QLatin1String("phone");
    m_loginError.clear();
    m_codeBusy = false;
    m_session->backToPhoneEntry();
    emit loginChanged();
}

void AppController::signOut()
{
    m_wantOnline = false;
    m_reconnect->stop();
    m_chat->close();
    setBusy(true);
    m_session->logOut();
}

void AppController::goOffline()
{
    m_wantOnline = false;
    m_reconnect->stop();
    m_session->disconnectFromServer();
    setBusy(false);
    emit connectionChanged();
}

void AppController::reconnect()
{
    m_wantOnline = true;
    m_reconnect->stop();
    m_reconnectDelay = ReconnectMinMs; m_reconnectTries = 0;
    if (m_session->state() == TelegramSession::Disconnected) connectSession();
}

void AppController::findPeer(const QString &query)
{
    if (!m_session->isOnline()) { setNotice(tr("Not connected.")); return; }
    m_linkMsgId = 0;
    // An invite link pasted into Find looks nothing like a username: resolveUsername would reject
    // "+AbCd" outright. Check it instead, and the user gets the same confirm dialog as for a
    // link tapped in a message.
    const QString invite = TgApi::inviteHash(query);
    if (!invite.isEmpty()) { m_session->checkInvite(invite); return; }
    m_session->resolve(query);
}

void AppController::joinInvite(const QString &inviteHash)
{
    if (!m_session->isOnline()) { setNotice(tr("Not connected.")); return; }
    m_session->joinByInvite(inviteHash);
}

void AppController::onInviteChecked(const TgInvite &invite)
{
    // Already in it (or allowed to peek at it): opening is the only sensible action.
    if (invite.chatInHand) {
        if (!invite.peer.isNull()) emit peerFound(invite.peer.key());
        return;
    }
    QString detail = invite.isBroadcast ? tr("Channel") : tr("Group");
    if (invite.membersCount > 0) detail += QLatin1String(" - ") + tr("%1 members").arg(invite.membersCount);
    if (invite.requestNeeded) detail += QLatin1String("\n") + tr("An admin has to approve new members.");
    emit inviteOffered(invite.hash, invite.title, detail);
}

void AppController::onJoined(const TgPeer &peer)
{
    const QString name = m_session->peers().title(peer);
    setNotice(name.isEmpty() ? tr("Joined.") : tr("Joined %1.").arg(name));
}

void AppController::onLeftChat(const TgPeer &peer)
{
    const QString name = m_session->peers().title(peer);
    setNotice(name.isEmpty() ? tr("Left.") : tr("Left %1.").arg(name));
}

void AppController::addLocalContact(const QString &firstName, const QString &lastName,
                                   const QString &phone, const QString &url)
{
    if (m_contacts->addContact(firstName, lastName, phone, url)) {
        const QString shown = (firstName + QLatin1Char(' ') + lastName).simplified();
        setNotice(shown.isEmpty() ? tr("Added to Contacts.") : tr("%1 added to Contacts.").arg(shown));
    } else {
        setNotice(m_contacts->error());
    }
}

void AppController::openPeer(const QString &peerKey)
{
    const TgPeer want = TgPeer::fromKey(peerKey);
    const TgPeer known = m_session->peers().withHash(want);
    // A basic group is addressed by id alone; a user or channel needs the access hash, and
    // without it there is no way to reach them - Telegram ids are not addresses by themselves.
    if (known.kind != TgPeer::Chat && known.accessHash == 0) {
        setNotice(tr("That chat is not in your list."));
        return;
    }
    emit openChatRequested(known.key());
}

bool AppController::openInternalLink(const QString &url)
{
    QString rest = url.trimmed();
    // tg://proxy and tg://socks never reach the username logic below.
    if (rest.startsWith(QLatin1String("tg://proxy"), Qt::CaseInsensitive)
        || rest.startsWith(QLatin1String("tg://socks"), Qt::CaseInsensitive))
        return offerProxyLink(rest);
    if (rest.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) rest = rest.mid(8);
    else if (rest.startsWith(QLatin1String("http://"), Qt::CaseInsensitive)) rest = rest.mid(7);
    if (rest.startsWith(QLatin1String("www."), Qt::CaseInsensitive)) rest = rest.mid(4);

    const int slash = rest.indexOf(QLatin1Char('/'));
    if (slash < 0) return false;
    const QString host = rest.left(slash).toLower();
    if (host != QLatin1String("t.me") && host != QLatin1String("telegram.me")
        && host != QLatin1String("telegram.dog")) return false;

    const QString path = rest.mid(slash + 1).section(QLatin1Char('?'), 0, 0).section(QLatin1Char('#'), 0, 0);
    const QStringList seg = path.split(QLatin1Char('/'), QString::SkipEmptyParts);
    if (seg.isEmpty()) return false;
    const QString name = seg.at(0);

    // A link to a message carries its id last: /<name>/<msg> or /<name>/<topic>/<msg>.
    int msgId = 0;
    if (seg.size() >= 2) {
        bool ok = false;
        const int n = seg.last().toInt(&ok);
        if (ok && n > 0) msgId = n;
    }

    // t.me/c/<channelId>/... addresses a channel we must already know (private, no username).
    if (name.compare(QLatin1String("c"), Qt::CaseInsensitive) == 0) {
        if (seg.size() < 2) return false;
        bool ok = false;
        const qint64 chanId = seg.at(1).toLongLong(&ok);
        if (!ok || chanId <= 0) return false;
        if (seg.size() < 3) msgId = 0;                      // /c/<id> alone is just the chat
        const TgPeer known = m_session->peers().withHash(TgPeer(TgPeer::Channel, chanId));
        if (known.accessHash == 0) { setNotice(tr("That chat is not in your list.")); return true; }
        emit openMessageRequested(known.key(), msgId);
        return true;
    }

    // A proxy link shared in a channel is worth acting on rather than handing to the browser,
    // which can do nothing useful with it on this phone.
    if (name.compare(QLatin1String("proxy"), Qt::CaseInsensitive) == 0
        || name.compare(QLatin1String("socks"), Qt::CaseInsensitive) == 0)
        return offerProxyLink(url);

    // A private invite link (t.me/+hash, t.me/joinchat/hash) is not a username: ask the server
    // what it points at and offer to join, rather than handing it to the browser - which on this
    // phone would only open a page saying to install Telegram.
    const QString invite = TgApi::inviteHash(url);
    if (!invite.isEmpty()) {
        if (!m_session->isOnline()) { setNotice(tr("Not connected.")); return true; }
        m_session->checkInvite(invite);
        return true;
    }
    if (name.startsWith(QLatin1Char('+'))) return false;
    static const char *const reserved[] = {
        // "joinchat" stays here even though the invite branch above handles the real ones:
        // a malformed t.me/joinchat/... link falls through to this list, and without the
        // entry it would be looked up as if "joinchat" were somebody's username.
        "joinchat", "s", "c", "proxy", "socks", "addstickers", "addtheme", "addemoji",
        "addlist", "share", "iv", "setlanguage", "confirmphone", "login", "bg",
        "invoice", "giftcode", "contact", "boost", 0
    };
    for (int i = 0; reserved[i]; ++i)
        if (name.compare(QLatin1String(reserved[i]), Qt::CaseInsensitive) == 0) return false;
    for (int i = 0; i < name.size(); ++i) {
        const QChar ch = name.at(i);
        if (!ch.isLetterOrNumber() && ch != QLatin1Char('_')) return false;
    }

    if (!m_session->isOnline()) { setNotice(tr("Not connected.")); return true; }
    setNotice(tr("Opening @%1...").arg(name));
    m_linkMsgId = msgId;        // picked up by onPeerResolved once the username comes back
    m_session->resolve(name);   // peerResolved -> peerFound -> the chat (or its topics) opens
    return true;
}

void AppController::onPeerResolved(const TgPeer &peer)
{
    if (m_linkMsgId > 0) {                 // the link named a message - open the chat there
        const int msgId = m_linkMsgId;
        m_linkMsgId = 0;
        emit openMessageRequested(peer.key(), msgId);
        return;
    }
    emit peerFound(peer.key());
}

bool AppController::isForum(const QString &peerKey) const
{
    if (peerKey.isEmpty() || peerKey.startsWith(QLatin1String("secret:"))) return false;
    return m_session->peers().info(TgPeer::fromKey(peerKey)).isForum;
}

void AppController::searchPeers(const QString &query)
{
    // Forward picker: existing chats matched locally (instant), then a server search for other
    // people appended when it returns. Empty query = every existing chat.
    QString q = query.trimmed();
    m_peerSearchQuery = q;
    QString ql = q.toLower();
    m_peerSearchResults.clear();
    QSet<QString> seen;
    for (int i = 0; i < m_chats->rowCount(); ++i) {
        QVariantMap row = m_chats->get(i);
        if (row.value(QLatin1String("secret")).toBool()) continue;   // can't forward to a secret chat
        QString key = row.value(QLatin1String("peerKey")).toString();
        QString title = row.value(QLatin1String("title")).toString();
        if (key.isEmpty() || seen.contains(key)) continue;
        if (!ql.isEmpty() && !title.toLower().contains(ql)) continue;
        QVariantMap e;
        e[QLatin1String("peerKey")] = key;
        e[QLatin1String("title")] = title;
        e[QLatin1String("subtitle")] = row.value(QLatin1String("subtitle"));
        e[QLatin1String("local")] = true;
        m_peerSearchResults.append(e);
        seen.insert(key);
    }
    emit peerSearchChanged();
    if (!q.isEmpty() && m_session->isOnline()) m_session->searchPeers(q);
}

void AppController::onPeersFound(const QString &query, const QList<TgPeer> &peers)
{
    if (query != m_peerSearchQuery) return;   // a late reply for a query the user has moved on from
    QSet<QString> seen;
    for (int i = 0; i < m_peerSearchResults.size(); ++i)
        seen.insert(m_peerSearchResults.at(i).toMap().value(QLatin1String("peerKey")).toString());
    for (int i = 0; i < peers.size(); ++i) {
        QString key = peers.at(i).key();
        if (key.isEmpty() || key.startsWith(QLatin1String("secret:")) || seen.contains(key)) continue;
        QVariantMap e;
        e[QLatin1String("peerKey")] = key;
        e[QLatin1String("title")] = m_session->peers().title(peers.at(i));
        e[QLatin1String("subtitle")] = QString();
        e[QLatin1String("local")] = false;
        m_peerSearchResults.append(e);
        seen.insert(key);
    }
    emit peerSearchChanged();
}

void AppController::startSecretChat(const QString &peerKey)
{
    TgPeer p = TgPeer::fromKey(peerKey);
    if (p.kind != TgPeer::User) { setNotice(tr("Secret chats can only be started with a person.")); return; }
    m_session->requestSecretChat(p);
    setNotice(tr("Starting a secret chat..."));
}

void AppController::onSecretRequested(int id, qint64 adminId)
{
    Q_UNUSED(id);
    QString who = m_session->peers().userName(adminId);
    setNotice(who.isEmpty() ? tr("Someone wants to start a secret chat.")
                            : tr("%1 wants to start a secret chat.").arg(who));
    if (!appInForeground() && notifications())
        m_notifier->alert(tr("Secret chat"), tr("%1 wants to start a secret chat").arg(who),
                          popupMode() != 0, soundMode() != 0, vibrationMode() != 0);
}

void AppController::onSecretReady(int id)
{
    Q_UNUSED(id);
    setNotice(tr("Secret chat is ready."));
}

void AppController::onSecretMessage(int id, qint64 randomId, const QString &text, int date, bool out, int ttl)
{
    Q_UNUSED(randomId); Q_UNUSED(date); Q_UNUSED(ttl);
    if (out) return;
    const QString key = QLatin1String("secret:") + QString::number(id);
    const bool foreground = appInForeground();
    if (foreground && m_chat->peerKey() == key) return;
    if (foreground) return;
    if (!notifications()) return;               // global switch (secret chats are never archived/muted in v1)
    TgSecretChat sc = m_session->secretChat(id);
    QString who = m_session->peers().userName(sc.peerUserId);
    m_notifier->alert(who.isEmpty() ? tr("Secret chat") : who, text.isEmpty() ? tr("Encrypted message") : text,
                      popupMode() != 0, soundMode() != 0, vibrationMode() != 0);
    m_notifier->setPendingCount(m_notifier->pendingCount() + 1);
}

void AppController::onResolveFailed(const QString &error)
{
    setNotice(error);
}

QString AppController::pickAttachment(bool asPhoto)
{
    if (!m_session->isOnline()) { setNotice(tr("Not connected.")); return QString(); }
    if (m_chat->peerKey().isEmpty()) return QString();
    QString filter = asPhoto ? tr("Images (*.jpg *.jpeg *.png *.gif *.bmp)") : tr("All files (*)");
    return QFileDialog::getOpenFileName(0, asPhoto ? tr("Choose an image") : tr("Choose a file"), QString(), filter);
}

void AppController::sendAttachment(const QString &path, bool asPhoto, const QString &caption)
{
    if (path.isEmpty() || m_chat->peerKey().isEmpty()) return;
    // The model sends it: the reply target and the open topic live there, and taking them any
    // later than this would lose whichever the user had set.
    m_chat->sendAttachment(path, asPhoto, caption.trimmed());
    setNotice(asPhoto ? tr("Sending the image...") : tr("Sending the file..."));
}

void AppController::openUrl(const QString &url)
{
    QDesktopServices::openUrl(QUrl(url));
}

void AppController::copyText(const QString &text)
{
    QApplication::clipboard()->setText(text);
    setNotice(tr("Copied."));
}

QString AppController::clipboardText() const
{
    return QApplication::clipboard()->text();
}

QString AppController::logFilePath()
{
    // Somewhere a file manager can reach, like the thumbnails: the point of this file is to be
    // read after something has gone wrong, and C:/private is not reachable even on a rooted
    // phone. Same preference as Thumbnailer::cacheDir - mass memory first.
#ifdef Q_OS_SYMBIAN
    if (QDir().mkpath(QLatin1String("E:/Symbigram"))) return QLatin1String("E:/Symbigram/log.txt");
    QDir().mkpath(QLatin1String("C:/Symbigram"));
    return QLatin1String("C:/Symbigram/log.txt");
#else
    return QDir::homePath() + QLatin1String("/.symbigram/log.txt");
#endif
}

void AppController::appendLog(const QString &line)
{
    if (!loggingEnabled) return;
    const QString stamped = QDateTime::currentDateTime().toString(QLatin1String("HH:mm:ss ")) + line;
    QStringList &lines = logLines();
    lines.append(stamped);
    while (lines.size() > 40) lines.removeFirst();

    // Also to disk, opened once and FLUSHED EVERY LINE. The ring in memory is lost when the app
    // is killed or the phone wedges - which is exactly when the last few lines matter most.
    if (logFile) {
        QTextStream out(logFile);
        out << stamped << endl;
        out.flush();
        logFile->flush();
    }
    if (logOwner) emit logOwner->logChanged();
}

QString AppController::logTail() const
{
    return logLines().join(QLatin1String("\n"));
}

bool AppController::autotest() const
{
    return !qgetenv("SGM_SHOT_DIR").isEmpty();
}

QString AppController::autotestPeer() const
{
    return QString::fromLocal8Bit(qgetenv("SGM_SHOT_PEER"));
}

bool AppController::autotestFolder() const
{
    return !qgetenv("SGM_SHOT_FOLDER").isEmpty();
}

void AppController::takeScreenshot(const QString &name)
{
    QByteArray dir = qgetenv("SGM_SHOT_DIR");
    if (dir.isEmpty() || !m_view) return;
    QDir().mkpath(QString::fromLocal8Bit(dir));
    QPixmap::grabWidget(m_view).save(QString::fromLocal8Bit(dir) + QLatin1String("/") + name + QLatin1String(".png"));
}
