#pragma once

#include <QColor>
#include <QDBusMessage>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QHash>
#include <QImage>
#include <QMap>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <functional>

// Follows whichever MPRIS player is active (prefers one that plays) and controls it.
// The MPRIS part of Spun's Cider client (src/cider.h, https://github.com/yappologistic/Spun)
// plus YouTube chapters for the rings and needle snapping.
class ActivePlayer : public QObject {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY trackChanged)
    Q_PROPERTY(QString trackKey READ trackKey NOTIFY trackChanged)
    Q_PROPERTY(QString albumKey READ albumKey NOTIFY trackChanged)
    Q_PROPERTY(QString albumId READ albumId NOTIFY trackChanged)
    Q_PROPERTY(QString songKey READ songKey NOTIFY trackChanged)
    Q_PROPERTY(qint64 duration READ duration NOTIFY trackChanged)
    Q_PROPERTY(bool canSeek READ canSeek NOTIFY trackChanged)
    Q_PROPERTY(bool canNext READ canNext NOTIFY trackChanged)
    // YouTube chapters of the current video, [{start, title}] in ms.
    Q_PROPERTY(QVariantList chapters READ chapters NOTIFY chaptersChanged)
    // The previous video's chapters, length and position (ms), for the record being swapped out.
    Q_PROPERTY(QVariantMap previousRings READ previousRings NOTIFY chaptersChanged)
    Q_PROPERTY(QImage artwork READ artwork NOTIFY artworkChanged)
    // A cover is being downloaded or decoded (a new album's record waits for it, Main.qml).
    Q_PROPERTY(bool artworkLoading READ artworkLoading NOTIFY artworkChanged)
    // Two colours of the cover for the chapter rings: the lighter one for the rim side.
    Q_PROPERTY(QColor ringOuter READ ringOuter NOTIFY ringColorsChanged)
    Q_PROPERTY(QColor ringInner READ ringInner NOTIFY ringColorsChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
    Q_PROPERTY(qint64 position READ position NOTIFY positionChanged)
    // Widget settings: YouTube chapters on/off; players by parts of their MPRIS names: only these
    // (empty: any), never those (they win over onlyPlayers).
    Q_PROPERTY(bool chaptersEnabled READ chaptersEnabled WRITE setChaptersEnabled NOTIFY chaptersEnabledChanged)
    Q_PROPERTY(QStringList onlyPlayers READ onlyPlayers WRITE setOnlyPlayers NOTIFY playerFilterChanged)
    Q_PROPERTY(QStringList ignoredPlayers READ ignoredPlayers WRITE setIgnoredPlayers NOTIFY playerFilterChanged)
public:
    explicit ActivePlayer(QObject *parent = nullptr);
    ~ActivePlayer() override;

    // Pure URL helpers (exported for unit tests).
    static QString videoKey(const QString &pageUrl);
    static bool isYoutubePreview(const QString &pageUrl);

    // A track is shown only when the player names it.
    int count() const { return m_available && !m_title.isEmpty() ? 1 : 0; }
    // Browsers use one constant track id for every track, so the track is also told by its name.
    QString trackKey() const {
        return count() ? m_track + '\n' + m_title + '\n' + m_artist + '\n' + m_pageUrl : QString{};
    }
    // The record: the album; without one a YouTube video is a record (its ads change the title),
    // elsewhere every track is (music sites keep the page while tracks change).
    QString albumKey() const {
        const auto album = albumId();
        if (!album.isEmpty()) {
            return album;
        }
        if (m_pageKey.startsWith(QLatin1String("youtube:"))) {
            return m_pageKey;
        }
        return m_pageKey + '\n' + m_title + '\n' + m_artist;
    }
    // The album the record holds (the record turns over between its tracks): a YouTube album
    // playlist (list=OLAK5uy_...; YouTube Music sends the album only for some tracks), or the
    // player's album; empty when unknown.
    QString albumId() const;
    // A track of that album; on YouTube the video (an ad before it changes the title, not the video).
    QString songKey() const {
        return count() && m_pageKey.startsWith(QLatin1String("youtube:")) ? m_pageKey : trackKey();
    }
    qint64 duration() const { return m_duration; }
    bool canSeek() const { return m_canSeek; }
    bool canNext() const { return m_canNext; }
    QVariantList chapters() const { return m_chapters; }
    QVariantMap previousRings() const { return m_previousRings; }
    QImage artwork() const { return m_art; }
    bool artworkLoading() const { return m_artLoading; }
    QColor ringOuter() const { return m_ringOuter; }
    QColor ringInner() const { return m_ringInner; }
    bool playing() const { return m_playing; }
    qint64 position() const;

    bool chaptersEnabled() const { return m_chaptersEnabled; }
    void setChaptersEnabled(bool enabled);
    QStringList onlyPlayers() const { return m_onlyPlayers; }
    void setOnlyPlayers(const QStringList &players);
    QStringList ignoredPlayers() const { return m_ignoredPlayers; }
    void setIgnoredPlayers(const QStringList &players);

    Q_INVOKABLE void play() { call(QStringLiteral("Play")); }
    Q_INVOKABLE void pause() { call(QStringLiteral("Pause")); }
    Q_INVOKABLE void next() {
        if (m_canNext) {
            call(QStringLiteral("Next"));
        }
    }
    Q_INVOKABLE void seek(qint64 milliseconds);
    // The position right now (the property only notifies every 200 ms).
    Q_INVOKABLE qint64 currentPosition() const { return position(); }

signals:
    void trackChanged();
    void chaptersChanged();
    void artworkChanged();
    void ringColorsChanged();
    void playingChanged();
    void positionChanged();
    void chaptersEnabledChanged();
    void playerFilterChanged();

private slots:
    void propertiesChanged(const QString &interface, const QVariantMap &values,
                           const QStringList &invalidated);
    void seeked(qlonglong microseconds);
    // Any MPRIS player's PropertiesChanged and the bus's NameOwnerChanged: rescan the players.
    void anyPlayerChanged(const QDBusMessage &message);
    void nameOwnerChanged(const QString &name, const QString &oldOwner, const QString &newOwner);

private:
    static constexpr int kMaxCacheEntries = 200;

    void scanPlayers();
    void finishScan(quint64 generation, const QStringList &players, const QString &playing);
    void bindPlayer(const QString &name, const QString &owner = {});
    void clearPlayback();
    void refresh();
    void apply(const QVariantMap &values);
    void call(const QString &method, const QVariantList &args = {});
    void schedule(const QString &key, std::function<void()> action);
    void flushCommands();
    void fetchChapters();
    void requestChapters(const QString &key, const QString &url);
    void prefetchNext();
    void applyPageDuration();
    void loadArt(const QUrl &url);
    void decodeArt();
    void setRingColors(const QImage &art);
    bool playerAllowed(const QString &service) const;
    QString artKey() const;
    QString durationKey() const;

    void cacheChapters(const QString &key, const QVariantList &chapters);
    void cacheDuration(const QString &key, qint64 duration);
    void cacheNextVideo(const QString &key, const QString &next);
    void rememberPrefetched(const QString &key);

    QString m_service;
    QString m_serviceOwner; // unique bus name: the sender of its signals
    QStringList m_onlyPlayers;
    QStringList m_ignoredPlayers;
    bool m_chaptersEnabled = true;
    bool m_preview = false; // the player is playing a YouTube hover preview
    bool m_available = false;
    bool m_playing = false;
    bool m_refreshing = false;
    bool m_canSeek = false;
    bool m_canNext = false;
    QString m_playbackStatus = QStringLiteral("Stopped");
    QString m_title;
    QString m_artist;
    QString m_album;
    QString m_albumArtist;
    QString m_track;
    QString m_pageUrl;
    qint64 m_position = 0;
    qint64 m_duration = 0;
    quint64 m_metadataRevision = 0;
    quint64 m_scanGeneration = 0;
    QElapsedTimer m_clock;
    QTimer m_tick;
    // One rescan for a burst of player events (a new player reports all its state at once).
    QTimer m_rescan;
    // Repeated seeks go out at most every 750 ms.
    QTimer m_commands;
    QElapsedTimer m_commandClock;
    QMap<QString, qint64> m_lastCommand;
    QMap<QString, std::function<void()>> m_pendingCommands;
    QVariantList m_chapters;
    QVariantMap m_previousRings;
    QString m_pageKey;

    QHash<QString, QVariantList> m_chapterCache;
    QStringList m_chapterCacheOrder;
    QHash<QString, qint64> m_durationCache;
    QStringList m_durationCacheOrder;
    qint64 m_staleLength = 0; // ms, a leftover length of the previous track (Firefox)
    QHash<QString, QString> m_nextVideo;
    QStringList m_nextVideoOrder;
    QSet<QString> m_chapterRequests;
    QSet<QString> m_prefetched;
    QStringList m_prefetchedOrder;
    QList<QPointer<QProcess>> m_chapterJobs;

    QUrl m_artUrl;
    QImage m_art;
    QColor m_ringOuter = QColor(QStringLiteral("#b4b4b4"));
    QColor m_ringInner = QColor(QStringLiteral("#6e6e6e"));
    QNetworkAccessManager m_network;
    QPointer<QNetworkReply> m_artReply;
    QFutureWatcher<QImage> m_artLoader;
    QByteArray m_pendingArtBytes;
    QString m_pendingArtFile;
    QString m_artAlbum;
    quint64 m_artGeneration = 0;
    bool m_artDecodeActive = false;
    bool m_artLoading = false;
};
