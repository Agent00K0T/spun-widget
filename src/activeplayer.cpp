#include "activeplayer.h"
#include "palette.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtConcurrent>
#include <QUrlQuery>
#include <algorithm>
#include <memory>
#include <utility>

namespace {

const QString kMprisPath = QStringLiteral("/org/mpris/MediaPlayer2");
const QString kMprisPlayerIface = QStringLiteral("org.mpris.MediaPlayer2.Player");
const QString kPropsIface = QStringLiteral("org.freedesktop.DBus.Properties");

QVariant unwrap(QVariant value) {
    return value.metaType() == QMetaType::fromType<QDBusVariant>()
               ? value.value<QDBusVariant>().variant()
               : value;
}

QVariantMap asMap(QVariant value) {
    value = unwrap(std::move(value));
    return value.metaType() == QMetaType::fromType<QDBusArgument>()
               ? qdbus_cast<QVariantMap>(value.value<QDBusArgument>())
               : value.toMap();
}

bool youtubePreviewFromMeta(const QVariantMap &metadata) {
    return ActivePlayer::isYoutubePreview(unwrap(metadata.value(QStringLiteral("xesam:url"))).toString());
}

QStringList cleanNames(const QStringList &names) {
    QStringList clean;
    for (const auto &name : names) {
        const QString trimmed = name.trimmed();
        if (!trimmed.isEmpty()) {
            clean.append(trimmed);
        }
    }
    return clean;
}

// The chapter helper: installed under libexec, or next to the binary in a build tree.
QString chapterHelper() {
    const QDir dir(QCoreApplication::applicationDirPath());
    const QString installed = dir.filePath(QStringLiteral(SPUN_WIDGET_HELPER_DIR "/yt-chapters"));
    return QFileInfo::exists(installed) ? installed : dir.filePath(QStringLiteral("yt-chapters"));
}

template <typename Map>
void insertBounded(Map &map, QStringList &order, const QString &key,
                   const typename Map::mapped_type &value, int limit) {
    if (!map.contains(key)) {
        order.append(key);
        while (order.size() > limit) {
            map.remove(order.takeFirst());
        }
    }
    map.insert(key, value);
}

} // namespace

// One key per YouTube video whatever the playlist or link form; the URL otherwise.
QString ActivePlayer::videoKey(const QString &pageUrl) {
    const QUrl url(pageUrl);
    const QString host = url.host();
    if (host == QLatin1String("youtu.be")) {
        const QString id = url.path().section('/', 1, 1);
        return id.isEmpty() ? pageUrl : QStringLiteral("youtube:") + id;
    }
    if (host != QLatin1String("youtube.com") && !host.endsWith(QLatin1String(".youtube.com"))) {
        return pageUrl;
    }
    const auto segments = url.path().split('/', Qt::SkipEmptyParts);
    if (segments.size() >= 2
        && (segments[0] == QLatin1String("shorts")
            || segments[0] == QLatin1String("live")
            || segments[0] == QLatin1String("embed"))) {
        return QStringLiteral("youtube:") + segments[1];
    }
    const QString id = QUrlQuery(url).queryItemValue(QStringLiteral("v"));
    return id.isEmpty() ? pageUrl : QStringLiteral("youtube:") + id;
}

// YouTube plays muted previews of the videos under the pointer on its home, search and channel
// pages; Firefox reports them as playback of that page. Only a page of one video is a track.
bool ActivePlayer::isYoutubePreview(const QString &pageUrl) {
    const QString host = QUrl(pageUrl).host();
    const bool youtube = host == QLatin1String("youtu.be")
                         || host == QLatin1String("youtube.com")
                         || host.endsWith(QLatin1String(".youtube.com"));
    return youtube && videoKey(pageUrl) == pageUrl;
}

QString ActivePlayer::albumId() const {
    const auto list = QUrlQuery(QUrl(m_pageUrl)).queryItemValue(QStringLiteral("list"));
    if (list.startsWith(QLatin1String("OLAK5uy_"))
        && videoKey(m_pageUrl).startsWith(QLatin1String("youtube:"))) {
        return QStringLiteral("youtube-album:") + list;
    }
    // The album and its artist tell the album when the player gives that artist, so a track with
    // its own cover is still on the album's record (turned over, its cover on the other side).
    // Otherwise the cover stands in for the artist (albums of the same name).
    if (m_album.isEmpty()) {
        return {};
    }
    return m_album + '|' + (m_albumArtist.isEmpty() ? artKey() : QStringLiteral("artist:") + m_albumArtist);
}

// Browsers save every track's cover to a new numbered file (Firefox: firefox-mpris/<pid>_<n>.png,
// Chromium: /tmp/.org.chromium.Chromium.<random>) and report it a moment after the track, so
// for a site the site stands for the cover.
QString ActivePlayer::artKey() const {
    const QUrl page(m_pageUrl);
    const QString artPath = m_artUrl.path();
    const bool web = page.scheme() == QLatin1String("http") || page.scheme() == QLatin1String("https");
    return web || artPath.contains(QLatin1String("/firefox-mpris/"))
                   || artPath.contains(QLatin1String("/.org.chromium."))
               ? page.host()
               : artPath;
}

// A site plays all its tracks on one address: outside YouTube the page alone is not one track.
QString ActivePlayer::durationKey() const {
    return m_pageKey.startsWith(QLatin1String("youtube:"))
               ? m_pageKey
               : m_pageKey + '\n' + m_title + '\n' + m_artist;
}

void ActivePlayer::cacheChapters(const QString &key, const QVariantList &chapters) {
    insertBounded(m_chapterCache, m_chapterCacheOrder, key, chapters, kMaxCacheEntries);
}

void ActivePlayer::cacheDuration(const QString &key, qint64 duration) {
    insertBounded(m_durationCache, m_durationCacheOrder, key, duration, kMaxCacheEntries);
}

void ActivePlayer::cacheNextVideo(const QString &key, const QString &next) {
    insertBounded(m_nextVideo, m_nextVideoOrder, key, next, kMaxCacheEntries);
}

void ActivePlayer::rememberPrefetched(const QString &key) {
    if (m_prefetched.contains(key)) {
        return;
    }
    m_prefetched.insert(key);
    m_prefetchedOrder.append(key);
    while (m_prefetchedOrder.size() > kMaxCacheEntries) {
        m_prefetched.remove(m_prefetchedOrder.takeFirst());
    }
}

ActivePlayer::ActivePlayer(QObject *parent) : QObject(parent) {
    m_commandClock.start();
    m_commands.setInterval(50);
    connect(&m_commands, &QTimer::timeout, this, &ActivePlayer::flushCommands);

    m_tick.setInterval(200);
    connect(&m_tick, &QTimer::timeout, this, [this] {
        if (m_playing) {
            emit positionChanged();
            prefetchNext();
        }
    });

    // No polling: players are rescanned on NameOwnerChanged or PropertiesChanged.
    m_rescan.setSingleShot(true);
    m_rescan.setInterval(100);
    connect(&m_rescan, &QTimer::timeout, this, &ActivePlayer::scanPlayers);

    auto bus = QDBusConnection::sessionBus();
    bus.connect(QStringLiteral("org.freedesktop.DBus"),
                QStringLiteral("/org/freedesktop/DBus"),
                QStringLiteral("org.freedesktop.DBus"),
                QStringLiteral("NameOwnerChanged"),
                this,
                SLOT(nameOwnerChanged(QString,QString,QString)));
    bus.connect(QString(), kMprisPath, kPropsIface, QStringLiteral("PropertiesChanged"),
                this, SLOT(anyPlayerChanged(QDBusMessage)));
    scanPlayers();
}

ActivePlayer::~ActivePlayer() {
    ++m_scanGeneration;
    ++m_artGeneration;
    for (const auto &job : std::as_const(m_chapterJobs)) {
        if (!job) {
            continue;
        }
        disconnect(job, nullptr, this, nullptr);
        if (job->state() != QProcess::NotRunning) {
            job->kill();
            job->waitForFinished(500);
        }
    }
    m_chapterJobs.clear();
    if (m_artDecodeActive) {
        m_artLoader.waitForFinished();
    }
}

void ActivePlayer::setChaptersEnabled(bool enabled) {
    if (enabled == m_chaptersEnabled) {
        return;
    }
    m_chaptersEnabled = enabled;
    emit chaptersEnabledChanged();
    if (!m_pageUrl.isEmpty()) {
        fetchChapters();
    }
}

void ActivePlayer::setOnlyPlayers(const QStringList &players) {
    const QStringList cleaned = cleanNames(players);
    if (cleaned == m_onlyPlayers) {
        return;
    }
    m_onlyPlayers = cleaned;
    emit playerFilterChanged();
    scanPlayers();
}

void ActivePlayer::setIgnoredPlayers(const QStringList &players) {
    const QStringList cleaned = cleanNames(players);
    if (cleaned == m_ignoredPlayers) {
        return;
    }
    m_ignoredPlayers = cleaned;
    emit playerFilterChanged();
    scanPlayers();
}

// Matched against the name after "org.mpris.MediaPlayer2." (what `playerctl -l` shows).
bool ActivePlayer::playerAllowed(const QString &service) const {
    const QString name = service.mid(23);
    const auto matches = [&](const QStringList &parts) {
        return std::any_of(parts.cbegin(), parts.cend(), [&](const QString &part) {
            return name.contains(part, Qt::CaseInsensitive);
        });
    };
    return (m_onlyPlayers.isEmpty() || matches(m_onlyPlayers)) && !matches(m_ignoredPlayers);
}

// Prefer a playing player (keeping the current one if it still plays), otherwise stay on
// the current player, otherwise take the first one. Fully asynchronous to avoid stalling the UI.
void ActivePlayer::scanPlayers() {
    const quint64 generation = ++m_scanGeneration;
    auto bus = QDBusConnection::sessionBus();
    auto listCall = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"),
                                                   QStringLiteral("/org/freedesktop/DBus"),
                                                   QStringLiteral("org.freedesktop.DBus"),
                                                   QStringLiteral("ListNames"));
    auto *listWatch = new QDBusPendingCallWatcher(bus.asyncCall(listCall, 500), this);
    connect(listWatch, &QDBusPendingCallWatcher::finished, this, [this, listWatch, generation] {
        QDBusPendingReply<QStringList> reply = *listWatch;
        listWatch->deleteLater();
        if (generation != m_scanGeneration || reply.isError()) {
            return;
        }
        QStringList players;
        for (const auto &name : reply.value()) {
            if (name.startsWith(QLatin1String("org.mpris.MediaPlayer2."))
                && name != QLatin1String("org.mpris.MediaPlayer2.playerctld")
                && playerAllowed(name)) {
                players.append(name);
            }
        }
        players.sort();
        if (players.isEmpty()) {
            finishScan(generation, players, {});
            return;
        }

        struct ScanState {
            QStringList players;
            QSet<QString> playingReal;
            int pending = 0;
        };
        auto state = std::make_shared<ScanState>();
        state->players = players;
        state->pending = players.size();

        const auto maybeFinish = [this, generation, state] {
            if (generation != m_scanGeneration || state->pending > 0) {
                return;
            }
            QString chosen;
            for (const auto &name : state->players) {
                if (!state->playingReal.contains(name)) {
                    continue;
                }
                if (name == m_service || chosen.isEmpty()) {
                    chosen = name;
                }
            }
            finishScan(generation, state->players, chosen);
        };

        auto sessionBus = QDBusConnection::sessionBus();
        for (const auto &name : players) {
            auto statusMsg = QDBusMessage::createMethodCall(name, kMprisPath, kPropsIface,
                                                            QStringLiteral("Get"));
            statusMsg << kMprisPlayerIface << QStringLiteral("PlaybackStatus");
            auto *statusWatch = new QDBusPendingCallWatcher(sessionBus.asyncCall(statusMsg, 300), this);
            connect(statusWatch, &QDBusPendingCallWatcher::finished, this,
                    [this, statusWatch, generation, state, name, maybeFinish] {
                        QDBusPendingReply<QDBusVariant> statusReply = *statusWatch;
                        statusWatch->deleteLater();
                        if (generation != m_scanGeneration) {
                            return;
                        }
                        if (statusReply.isError()
                            || unwrap(statusReply.value().variant()).toString() != QLatin1String("Playing")) {
                            --state->pending;
                            maybeFinish();
                            return;
                        }
                        // A playing hover preview doesn't take the widget over from another player.
                        auto metaMsg = QDBusMessage::createMethodCall(name, kMprisPath, kPropsIface,
                                                                      QStringLiteral("Get"));
                        metaMsg << kMprisPlayerIface << QStringLiteral("Metadata");
                        auto *metaWatch = new QDBusPendingCallWatcher(
                            QDBusConnection::sessionBus().asyncCall(metaMsg, 300), this);
                        connect(metaWatch, &QDBusPendingCallWatcher::finished, this,
                                [this, metaWatch, generation, state, name, maybeFinish] {
                                    QDBusPendingReply<QDBusVariant> metaReply = *metaWatch;
                                    metaWatch->deleteLater();
                                    if (generation != m_scanGeneration) {
                                        return;
                                    }
                                    const bool preview =
                                        !metaReply.isError()
                                        && youtubePreviewFromMeta(asMap(metaReply.value().variant()));
                                    if (!preview) {
                                        state->playingReal.insert(name);
                                    }
                                    --state->pending;
                                    maybeFinish();
                                });
                    });
        }
    });
}

void ActivePlayer::finishScan(quint64 generation, const QStringList &players, const QString &playing) {
    if (generation != m_scanGeneration) {
        return;
    }
    const QString next = !playing.isEmpty()
                             ? playing
                             : (players.contains(m_service) ? m_service : players.value(0));
    if (next.isEmpty()) {
        if (!m_service.isEmpty()) {
            bindPlayer({});
        }
        return;
    }
    // Firefox registers its player name anew when a page with media opens: the same name with
    // another owner is a new player whose state must be read again.
    auto ownerCall = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"),
                                                    QStringLiteral("/org/freedesktop/DBus"),
                                                    QStringLiteral("org.freedesktop.DBus"),
                                                    QStringLiteral("GetNameOwner"));
    ownerCall << next;
    auto *ownerWatch = new QDBusPendingCallWatcher(
        QDBusConnection::sessionBus().asyncCall(ownerCall, 300), this);
    connect(ownerWatch, &QDBusPendingCallWatcher::finished, this,
            [this, ownerWatch, generation, next] {
                QDBusPendingReply<QString> reply = *ownerWatch;
                ownerWatch->deleteLater();
                if (generation != m_scanGeneration) {
                    return;
                }
                const QString owner = reply.isError() ? QString() : reply.value();
                if (next != m_service || owner != m_serviceOwner) {
                    bindPlayer(next, owner);
                }
            });
}

void ActivePlayer::bindPlayer(const QString &name, const QString &owner) {
    auto bus = QDBusConnection::sessionBus();
    if (!m_service.isEmpty()) {
        bus.disconnect(m_service, kMprisPath, kPropsIface, QStringLiteral("PropertiesChanged"),
                       this, SLOT(propertiesChanged(QString,QVariantMap,QStringList)));
        bus.disconnect(m_service, kMprisPath, kMprisPlayerIface, QStringLiteral("Seeked"),
                       this, SLOT(seeked(qlonglong)));
    }
    m_service = name;
    m_serviceOwner = name.isEmpty() ? QString() : owner;
    m_refreshing = false;
    clearPlayback();
    if (m_service.isEmpty()) {
        return;
    }
    bus.connect(m_service, kMprisPath, kPropsIface, QStringLiteral("PropertiesChanged"),
                this, SLOT(propertiesChanged(QString,QVariantMap,QStringList)));
    bus.connect(m_service, kMprisPath, kMprisPlayerIface, QStringLiteral("Seeked"),
                this, SLOT(seeked(qlonglong)));
    refresh();
}

void ActivePlayer::clearPlayback() {
    m_tick.stop();
    m_preview = false;
    m_pageUrl.clear();
    m_pageKey.clear();
    m_staleLength = 0;
    if (!m_chapters.isEmpty()) {
        m_chapters.clear();
        emit chaptersChanged();
    }
    m_available = false;
    m_playing = false;
    m_title.clear();
    m_artist.clear();
    m_album.clear();
    m_albumArtist.clear();
    m_position = 0;
    m_duration = 0;
    m_track.clear();
    m_artUrl = QUrl();
    loadArt({});
    emit trackChanged();
    emit playingChanged();
    emit positionChanged();
}

qint64 ActivePlayer::position() const {
    return qBound<qint64>(0, m_position + (m_playing && m_clock.isValid() ? m_clock.elapsed() : 0),
                          m_duration);
}

void ActivePlayer::refresh() {
    if (m_refreshing || m_service.isEmpty()) {
        return;
    }
    m_refreshing = true;
    auto message = QDBusMessage::createMethodCall(m_service, kMprisPath, kPropsIface,
                                                  QStringLiteral("GetAll"));
    message << kMprisPlayerIface;
    auto *watch = new QDBusPendingCallWatcher(
        QDBusConnection::sessionBus().asyncCall(message, 1500), this);
    const auto metadataRevision = m_metadataRevision;
    const QString service = m_service;
    connect(watch, &QDBusPendingCallWatcher::finished, this,
            [this, watch, metadataRevision, service] {
                QDBusPendingReply<QVariantMap> reply = *watch;
                watch->deleteLater();
                if (service != m_service) {
                    return;
                }
                m_refreshing = false;
                if (reply.isError()) {
                    if (m_available) {
                        m_tick.stop();
                        m_available = false;
                        m_playing = false;
                        emit trackChanged();
                        emit playingChanged();
                    }
                    return;
                }
                const bool wasAvailable = m_available;
                m_available = true;
                auto values = reply.value();
                // A PropertiesChanged signal can overtake an older GetAll reply.
                if (metadataRevision != m_metadataRevision) {
                    values.remove(QStringLiteral("Metadata"));
                    values.remove(QStringLiteral("Position"));
                }
                apply(values);
                if (!wasAvailable) {
                    emit trackChanged();
                }
            });
}

void ActivePlayer::apply(const QVariantMap &values) {
    // While a YouTube preview plays, keep showing the last real track until a video plays again.
    if (values.contains(QStringLiteral("Metadata"))) {
        m_preview = youtubePreviewFromMeta(asMap(values.value(QStringLiteral("Metadata"))));
    }
    if (m_preview) {
        return;
    }

    const auto previousPosition = position();
    bool metadataChanged = false;
    bool identityChanged = false;

    if (values.contains(QStringLiteral("Metadata"))) {
        const auto meta = asMap(values.value(QStringLiteral("Metadata")));
        const auto title = unwrap(meta.value(QStringLiteral("xesam:title"))).toString();
        const auto artist = unwrap(meta.value(QStringLiteral("xesam:artist"))).toStringList().join(QStringLiteral(", "));
        const auto album = unwrap(meta.value(QStringLiteral("xesam:album"))).toString();
        const auto id = unwrap(meta.value(QStringLiteral("mpris:trackid")));
        const auto track = id.canConvert<QDBusObjectPath>()
                               ? id.value<QDBusObjectPath>().path()
                               : id.toString();
        auto duration = unwrap(meta.value(QStringLiteral("mpris:length"))).toLongLong() / 1000;
        identityChanged = title != m_title || artist != m_artist || album != m_album || track != m_track;
        const auto pageUrl = unwrap(meta.value(QStringLiteral("xesam:url"))).toString();

        // Firefox around each track change (status not yet Playing) can repeat the previous length.
        if (duration > 0 && duration != m_staleLength) {
            m_staleLength = 0;
        }
        if (duration > 0 && identityChanged && !m_playing && duration == m_duration) {
            m_staleLength = duration;
        }
        if (duration > 0 && duration == m_staleLength) {
            if (m_playing) {
                m_staleLength = 0;
            } else {
                duration = 0;
            }
        }
        // Browsers drop mpris:length while paused or seeking; keep the same track's known length.
        if (duration <= 0 && !identityChanged && pageUrl == m_pageUrl) {
            duration = m_duration;
        }

        metadataChanged = identityChanged || duration != m_duration;
        const auto previousDuration = m_duration;
        // Firefox uses one trackid for all tracks: a new title is a new track as well.
        if (identityChanged) {
            m_position = 0;
            m_clock.restart();
        }
        m_title = title;
        m_artist = artist;
        m_album = album;
        m_track = track;
        m_duration = duration;
        m_albumArtist = unwrap(meta.value(QStringLiteral("xesam:albumArtist"))).toStringList().join(QStringLiteral(", "));

        if (pageUrl != m_pageUrl) {
            m_previousRings = {
                {QStringLiteral("chapters"), m_chapters},
                {QStringLiteral("duration"), previousDuration},
                {QStringLiteral("position"), previousPosition},
                {QStringLiteral("outer"), m_ringOuter},
                {QStringLiteral("inner"), m_ringInner},
            };
            m_pageUrl = pageUrl;
            fetchChapters();
        }
        // Remember a playing track's length so returning to it shows chapter rings immediately.
        if (m_playing && m_duration > 0 && !m_pageKey.isEmpty()) {
            cacheDuration(durationKey(), m_duration);
        }

        auto url = QUrl(unwrap(meta.value(QStringLiteral("mpris:artUrl"))).toString());
        // Firefox sometimes reports a YouTube video without a cover: its thumbnail stands in.
        if (const auto key = videoKey(pageUrl);
            url.isEmpty() && m_chaptersEnabled && key.startsWith(QLatin1String("youtube:"))) {
            url = QUrl(QStringLiteral("https://i.ytimg.com/vi/") + key.mid(8)
                       + QStringLiteral("/mqdefault.jpg"));
        }
        if (identityChanged || url != m_artUrl) {
            m_artUrl = url;
            loadArt(url);
        }
    }

    if (values.contains(QStringLiteral("PlaybackStatus"))) {
        const auto status = unwrap(values.value(QStringLiteral("PlaybackStatus"))).toString();
        const bool isPlaying = status == QLatin1String("Playing");
        const bool statusChanged = m_playbackStatus != status;
        m_playbackStatus = status;
        if (isPlaying != m_playing || statusChanged) {
            // Only reset position when the track identity changed, not when duration arrived late.
            m_position = identityChanged ? 0 : previousPosition;
            m_playing = isPlaying;
            m_clock.restart();
            if (m_playing) {
                m_tick.start();
            } else {
                m_tick.stop();
            }
            emit playingChanged();
        }
    }

    // Browsers also report position 0 while paused or seeking; ignore it mid-track.
    const bool positionGlitch = !metadataChanged && m_duration > 0 && previousPosition > 1500
                                && values.contains(QStringLiteral("Position"))
                                && unwrap(values.value(QStringLiteral("Position"))).toLongLong() == 0;
    if (values.contains(QStringLiteral("Position")) && !positionGlitch) {
        m_position = unwrap(values.value(QStringLiteral("Position"))).toLongLong() / 1000;
        m_clock.restart();
        if (position() != previousPosition) {
            emit positionChanged();
        }
    }

    const bool oldSeek = m_canSeek;
    const bool oldNext = m_canNext;
    if (values.contains(QStringLiteral("CanSeek"))) {
        m_canSeek = unwrap(values.value(QStringLiteral("CanSeek"))).toBool();
    }
    if (values.contains(QStringLiteral("CanGoNext"))) {
        m_canNext = unwrap(values.value(QStringLiteral("CanGoNext"))).toBool();
    }
    if (metadataChanged || oldSeek != m_canSeek || oldNext != m_canNext) {
        emit trackChanged();
    }
}

void ActivePlayer::propertiesChanged(const QString &interface, const QVariantMap &values,
                                     const QStringList &invalidated) {
    if (interface != kMprisPlayerIface) {
        return;
    }
    if (values.contains(QStringLiteral("Metadata"))
        || invalidated.contains(QStringLiteral("Metadata"))) {
        ++m_metadataRevision;
    }
    const auto track = trackKey();
    apply(values);
    if (!m_available || !invalidated.isEmpty()
        || values.contains(QStringLiteral("PlaybackStatus"))
        || trackKey() != track) {
        refresh();
    }
}

void ActivePlayer::nameOwnerChanged(const QString &name, const QString &, const QString &) {
    if (name.startsWith(QLatin1String("org.mpris.MediaPlayer2."))) {
        m_rescan.start();
    }
}

void ActivePlayer::anyPlayerChanged(const QDBusMessage &message) {
    const auto args = message.arguments();
    if (args.value(0).toString() != kMprisPlayerIface) {
        return;
    }
    const auto changed = asMap(args.value(1));
    const bool followed = !m_serviceOwner.isEmpty() && message.service() == m_serviceOwner;
    if (changed.contains(QStringLiteral("PlaybackStatus"))
        || (!followed && changed.contains(QStringLiteral("Metadata")))
        || !args.value(2).toStringList().isEmpty()) {
        m_rescan.start();
    }
}

void ActivePlayer::seeked(qlonglong value) {
    if (m_preview) {
        return;
    }
    m_position = value / 1000;
    m_clock.restart();
    emit positionChanged();
}

void ActivePlayer::call(const QString &method, const QVariantList &args) {
    if (!m_available || m_service.isEmpty()) {
        return;
    }
    auto message = QDBusMessage::createMethodCall(m_service, kMprisPath, kMprisPlayerIface, method);
    message.setArguments(args);
    auto *watch = new QDBusPendingCallWatcher(
        QDBusConnection::sessionBus().asyncCall(message, 2000), this);
    connect(watch, &QDBusPendingCallWatcher::finished, this, [this, watch] {
        watch->deleteLater();
        QTimer::singleShot(160, this, &ActivePlayer::refresh);
    });
}

void ActivePlayer::seek(qint64 ms) {
    if (!m_canSeek || !m_track.startsWith('/')) {
        return;
    }
    const auto target = qBound<qint64>(0, ms, m_duration);
    const auto track = m_track;
    schedule(QStringLiteral("seek"), [this, track, target] {
        if (track != m_track) {
            return;
        }
        // Show the new position right away; the player confirms it after the call (refresh).
        m_position = target;
        m_clock.restart();
        emit positionChanged();
        call(QStringLiteral("SetPosition"),
             {QVariant::fromValue(QDBusObjectPath(track)), QVariant::fromValue(target * 1000)});
    });
}

void ActivePlayer::schedule(const QString &key, std::function<void()> action) {
    m_pendingCommands[key] = std::move(action);
    flushCommands();
    if (!m_pendingCommands.isEmpty()) {
        m_commands.start();
    }
}

void ActivePlayer::flushCommands() {
    const auto keys = m_pendingCommands.keys();
    for (const auto &key : keys) {
        if (m_commandClock.elapsed() - m_lastCommand.value(key, -1000) < 750) {
            continue;
        }
        auto action = m_pendingCommands.take(key);
        m_lastCommand[key] = m_commandClock.elapsed();
        action();
    }
    if (m_pendingCommands.isEmpty()) {
        m_commands.stop();
    }
}

// Chapters come from YouTube (scripts/yt-chapters, one small request per video).
void ActivePlayer::fetchChapters() {
    m_pageKey = videoKey(m_pageUrl);
    const QString key = m_pageKey;
    // Testing aid: SPUN_TEST_CHAPTERS='{"duration":ms,"chapters":[{"start":ms,"title":"..."}]}'
    if (const auto test = qgetenv("SPUN_TEST_CHAPTERS"); !test.isEmpty()) {
        const auto json = QJsonDocument::fromJson(test).object();
        if (json.value(QStringLiteral("duration")).toDouble() > 0) {
            cacheDuration(durationKey(), qint64(json.value(QStringLiteral("duration")).toDouble()));
        }
        cacheChapters(key, json.value(QStringLiteral("chapters")).toArray().toVariantList());
        m_chapters = m_chapterCache.value(key);
        emit chaptersChanged();
        applyPageDuration();
        return;
    }

    // With chapters switched off, YouTube is never contacted and nothing is prefetched.
    const bool youtube = m_chaptersEnabled && key.startsWith(QLatin1String("youtube:"));
    if (!youtube || m_chapterCache.contains(key)) {
        m_chapters = youtube ? m_chapterCache.value(key) : QVariantList();
        emit chaptersChanged();
        applyPageDuration();
        return;
    }
    if (!m_chapters.isEmpty()) {
        m_chapters.clear();
        emit chaptersChanged();
    }
    requestChapters(key, m_pageUrl);
}

// Runs scripts/yt-chapters for a video; failures are retried after 10 minutes while still playing.
void ActivePlayer::requestChapters(const QString &key, const QString &url) {
    if (m_chapterRequests.contains(key)) {
        return;
    }
    m_chapterRequests.insert(key);
    auto *job = new QProcess(this);
    m_chapterJobs.append(job);
    connect(job, &QProcess::finished, this,
            [this, job, key, url](int code, QProcess::ExitStatus status) {
                m_chapterJobs.removeAll(job);
                job->deleteLater();
                m_chapterRequests.remove(key);
                if (status != QProcess::NormalExit || code != 0) {
                    QTimer::singleShot(10 * 60 * 1000, this, [this, key, url] {
                        if (key == m_pageKey && !m_chapterCache.contains(key)) {
                            requestChapters(key, url);
                        }
                    });
                    return;
                }
                // Lines: duration in seconds (or NA), chapters JSON, next video ID.
                const auto lines = QString::fromUtf8(job->readAllStandardOutput()).split('\n');
                if (const double seconds = lines.value(0).toDouble(); seconds > 0) {
                    cacheDuration(key, qint64(seconds * 1000));
                }
                QVariantList result;
                for (const auto &value : QJsonDocument::fromJson(lines.value(1).toUtf8()).array()) {
                    const auto chapter = value.toObject();
                    result.append(QVariantMap{
                        {QStringLiteral("start"), qint64(chapter.value(QStringLiteral("start_time")).toDouble() * 1000)},
                        {QStringLiteral("title"), chapter.value(QStringLiteral("title")).toString()},
                    });
                }
                cacheChapters(key, result);
                if (const auto next = lines.value(2).trimmed(); !next.isEmpty()) {
                    cacheNextVideo(key, next);
                }
                if (key == m_pageKey) {
                    m_chapters = result;
                    emit chaptersChanged();
                    applyPageDuration();
                }
            });
    // Use `this` as receiver context so the slot is disconnected if ActivePlayer is destroyed first.
    connect(job, &QProcess::errorOccurred, this, [this, job, key] {
        m_chapterJobs.removeAll(job);
        m_chapterRequests.remove(key);
        job->deleteLater();
    });
    job->start(chapterHelper(), {url});
}

// Near the end of a YouTube video (last 30 s), prefetch the chapters of the next video once.
void ActivePlayer::prefetchNext() {
    if (!m_chaptersEnabled || m_duration <= 0 || position() < m_duration - 30000) {
        return;
    }
    const auto next = m_nextVideo.value(m_pageKey);
    if (next.isEmpty()) {
        return;
    }
    const QString key = QStringLiteral("youtube:") + next;
    if (m_chapterCache.contains(key) || m_prefetched.contains(key)) {
        return;
    }
    rememberPrefetched(key);
    requestChapters(key, QStringLiteral("https://www.youtube.com/watch?v=") + next);
}

void ActivePlayer::applyPageDuration() {
    const qint64 duration = m_durationCache.value(durationKey());
    if (duration <= 0 || m_duration > 0) {
        return;
    }
    m_duration = duration;
    emit trackChanged();
    emit positionChanged();
}

void ActivePlayer::loadArt(const QUrl &url) {
    ++m_artGeneration;
    m_pendingArtBytes.clear();
    m_pendingArtFile.clear();
    if (m_artReply) {
        auto *previous = m_artReply.data();
        m_artReply = nullptr;
        previous->abort();
        previous->deleteLater();
    }

    const bool sameAlbum = !m_art.isNull() && albumKey() == m_artAlbum;
    if (url.isEmpty() && sameAlbum) {
        const auto generation = m_artGeneration;
        QTimer::singleShot(1000, this, [this, generation] {
            if (generation != m_artGeneration) {
                return;
            }
            m_art = {};
            m_artAlbum.clear();
            emit artworkChanged();
            setRingColors({});
        });
        return;
    }

    m_artLoading = url.isLocalFile()
                   || url.scheme() == QLatin1String("https")
                   || url.scheme() == QLatin1String("http");
    if (!sameAlbum || !m_artLoading) {
        if (!sameAlbum) {
            m_art = {};
        }
        emit artworkChanged();
    }
    if (url.isEmpty()) {
        setRingColors({});
    }
    if (url.isLocalFile()) {
        m_pendingArtFile = url.toLocalFile();
        decodeArt();
        return;
    }
    if (url.scheme() != QLatin1String("https") && url.scheme() != QLatin1String("http")) {
        return;
    }

    QNetworkRequest request(url);
    request.setTransferTimeout(12000);
    m_artReply = m_network.get(request);
    auto *reply = m_artReply.data();
    connect(reply, &QNetworkReply::downloadProgress, this,
            [reply](qint64 received, qint64 total) {
                if (received > 12 * 1024 * 1024 || total > 12 * 1024 * 1024) {
                    reply->abort();
                }
            });
    const auto generation = m_artGeneration;
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation] {
        if (m_artReply == reply) {
            m_artReply = nullptr;
        }
        if (generation == m_artGeneration && reply->error() == QNetworkReply::NoError) {
            m_pendingArtBytes = reply->readAll();
            decodeArt();
        } else if (generation == m_artGeneration
                   && reply->error() != QNetworkReply::OperationCanceledError) {
            m_artLoading = false;
            emit artworkChanged();
        }
        reply->deleteLater();
    });
}

// Covers are decoded off the GUI thread, at most 1200 px.
void ActivePlayer::decodeArt() {
    if (m_artDecodeActive || (m_pendingArtBytes.isEmpty() && m_pendingArtFile.isEmpty())) {
        return;
    }
    m_artDecodeActive = true;
    const auto generation = m_artGeneration;
    auto bytes = std::exchange(m_pendingArtBytes, {});
    auto file = std::exchange(m_pendingArtFile, {});
    m_artLoader.disconnect(this);
    connect(&m_artLoader, &QFutureWatcherBase::finished, this, [this, generation] {
        m_artDecodeActive = false;
        const auto image = m_artLoader.result();
        if (generation == m_artGeneration && (!image.isNull() || albumKey() != m_artAlbum)) {
            m_art = image;
            m_artAlbum = albumKey();
            m_artLoading = false;
            emit artworkChanged();
            setRingColors(m_art);
        } else if (generation == m_artGeneration && m_artLoading) {
            m_artLoading = false;
            emit artworkChanged();
        }
        decodeArt();
    });
    m_artLoader.setFuture(QtConcurrent::run([bytes = std::move(bytes), file = std::move(file)] {
        QBuffer buffer;
        buffer.setData(bytes);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader;
        if (!file.isEmpty()) {
            reader.setFileName(file);
        } else {
            reader.setDevice(&buffer);
        }
        const QSize limit(1200, 1200);
        const auto original = reader.size();
        if (original.isValid() && (original.width() > 1200 || original.height() > 1200)) {
            reader.setScaledSize(original.scaled(limit, Qt::KeepAspectRatio));
        }
        QImage art = reader.read();
        if (art.width() > 1200 || art.height() > 1200) {
            art = art.scaled(limit, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        return art;
    }));
}

void ActivePlayer::setRingColors(const QImage &art) {
    QColor outer(QStringLiteral("#b4b4b4"));
    QColor inner(QStringLiteral("#6e6e6e"));
    if (const auto colours = coverColors(art, 2); !colours.isEmpty()) {
        QColor a = colours[0];
        QColor b = colours.size() > 1 ? colours[1] : colours[0].darker(160);
        if (a.lightnessF() < b.lightnessF()) {
            std::swap(a, b);
        }
        const auto withLightness = [](QColor c, double low, double high) {
            return QColor::fromHslF(qMax(0.f, c.hslHueF()), c.hslSaturationF(),
                                    qBound(low, double(c.lightnessF()), high));
        };
        outer = withLightness(a, .58, .85);
        inner = withLightness(b, .36, .62);
    }
    if (outer == m_ringOuter && inner == m_ringInner) {
        return;
    }
    m_ringOuter = outer;
    m_ringInner = inner;
    emit ringColorsChanged();
}
