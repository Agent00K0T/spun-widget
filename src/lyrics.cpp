#include "lyrics.h"
#include "activeplayer.h"
#include <algorithm>
#include <QDBusConnection>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>

static const QString mprisPath = QStringLiteral("/org/mpris/MediaPlayer2");
static const QString propsIface = QStringLiteral("org.freedesktop.DBus.Properties");
static const QString lyricsIface = QStringLiteral("io.github.agent00k0t.Spun.Lyrics1");

static QVariantMap word(qint64 start, qint64 end, const QString &text) {
    return {{"start", start}, {"end", end}, {"text", text}};
}
// Words of a line without word times: spread over the line by their length
static QVariantList spreadWords(const QString &text, qint64 start, qint64 end) {
    const auto parts = text.split(' ', Qt::SkipEmptyParts);
    qint64 total = 0;
    for (const auto &p : parts) total += p.size() + 1;
    QVariantList words;
    qint64 at = 0;
    for (const auto &p : parts) {
        const qint64 a = start + (end - start) * at / qMax<qint64>(1, total);
        at += p.size() + 1;
        words.append(word(a, start + (end - start) * at / qMax<qint64>(1, total), p));
    }
    return words;
}
static QVariantMap line(qint64 start, qint64 end, const QVariantList &words) {
    return {{"start", start}, {"end", end}, {"words", words}};
}

// LRC: "[mm:ss.xx]text", several time tags per line, [offset:±ms]; enhanced LRC adds
// "<mm:ss.xx>" before each word. An empty line ends the one before it (a break).
QVariantList Lyrics::parseLrc(const QString &text) {
    static const QRegularExpression timeTag(QStringLiteral("\\[(\\d+):(\\d+(?:[.:]\\d+)?)\\]"));
    static const QRegularExpression wordTag(QStringLiteral("<(\\d+):(\\d+(?:[.:]\\d+)?)>"));
    static const QRegularExpression offsetTag(QStringLiteral("^\\[offset:\\s*([+-]?\\d+)\\]"), QRegularExpression::CaseInsensitiveOption);
    const auto ms = [](const QRegularExpressionMatch &m) {
        return qint64(m.captured(1).toLongLong() * 60000 + m.captured(2).replace(':', '.').toDouble() * 1000);
    };
    qint64 offset = 0;
    struct Entry { qint64 at; QString text; QVariantList words; };
    QList<Entry> entries;
    for (auto raw : text.split('\n')) {
        raw = raw.trimmed();
        if (auto m = offsetTag.match(raw); m.hasMatch()) { offset = m.captured(1).toLongLong(); continue; }
        QList<qint64> times;
        int pos = 0;
        for (auto m = timeTag.match(raw); m.hasMatch() && m.capturedStart() == pos; m = timeTag.match(raw, pos)) {
            times.append(ms(m));
            pos = m.capturedEnd();
        }
        if (times.isEmpty()) continue;
        const QString body = raw.mid(pos);
        // Enhanced LRC: words with their own start times; a word ends where the next starts
        QVariantList words;
        QList<QPair<qint64, QString>> timed;
        auto it = wordTag.globalMatch(body);
        int last = -1; qint64 lastAt = 0;
        while (it.hasNext()) {
            const auto m = it.next();
            if (last >= 0) timed.append({lastAt, body.mid(last, m.capturedStart() - last).trimmed()});
            last = m.capturedEnd(); lastAt = ms(m);
        }
        if (last >= 0) timed.append({lastAt, body.mid(last).trimmed()});
        QString plain = body;
        plain.remove(wordTag);
        plain = plain.simplified();
        for (int i = 0; i < timed.size(); ++i) {
            if (timed[i].second.isEmpty()) continue;
            const qint64 end = i + 1 < timed.size() ? timed[i + 1].first : timed[i].first + 600;
            for (const auto &part : timed[i].second.split(' ', Qt::SkipEmptyParts))
                words.append(word(timed[i].first, end, part));
        }
        for (auto at : times) entries.append({at, plain, words});
    }
    std::stable_sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) { return a.at < b.at; });
    QVariantList lines;
    for (int i = 0; i < entries.size(); ++i) {
        const auto &e = entries[i];
        if (e.text.isEmpty()) continue;
        const qint64 start = e.at - offset;
        const qint64 next = i + 1 < entries.size() ? entries[i + 1].at - offset : start + 8000;
        // Without word times the line ends a little after it is sung, not at the next line
        // (a long instrumental after it would keep it lit)
        const qint64 sung = start + 1000 + 450 * e.text.count(' ');
        QVariantList words = e.words;
        qint64 end = qMin(next, sung);
        if (!words.isEmpty()) {
            for (auto &w : words) { auto m = w.toMap(); m["start"] = m["start"].toLongLong() - offset; m["end"] = qMin(m["end"].toLongLong() - offset, next); w = m; }
            end = qMax(end, words.last().toMap().value("end").toLongLong());
        } else words = spreadWords(e.text, start, start + (end - start) * 85 / 100);
        lines.append(line(start, end, words));
    }
    return lines;
}

// {"trackid": "/…", "lines": [{"start": ms, "end": ms, "words": [{"start", "end", "text"}]}]};
// a line may give "text" instead of words. forTrack: the answer is about this track (an empty
// list then means "no lyrics").
QVariantList Lyrics::parsePlayerJson(const QByteArray &json, const QString &trackId, bool *forTrack) {
    *forTrack = false;
    const auto doc = QJsonDocument::fromJson(json).object();
    if (doc.isEmpty() || doc.value("trackid").toString() != trackId) return {};
    *forTrack = true;
    QVariantList lines;
    for (const auto &l : doc.value("lines").toArray()) {
        const auto o = l.toObject();
        const qint64 start = o.value("start").toInteger(), end = o.value("end").toInteger(start + 3000);
        QVariantList words;
        for (const auto &w : o.value("words").toArray()) {
            const auto wo = w.toObject();
            const auto text = wo.value("text").toString().trimmed();
            if (!text.isEmpty()) words.append(word(wo.value("start").toInteger(), wo.value("end").toInteger(), text));
        }
        if (words.isEmpty()) words = spreadWords(o.value("text").toString(), start, end);
        if (!words.isEmpty()) lines.append(line(start, end, words));
    }
    return lines;
}

Lyrics::Lyrics(ActivePlayer *player, QObject *parent) : QObject(parent), m_player(player) {
    m_settle.setSingleShot(true); m_settle.setInterval(400);
    connect(&m_settle, &QTimer::timeout, this, &Lyrics::lookUp);
    connect(player, &ActivePlayer::trackChanged, this, &Lyrics::trackChanged);
    // Any player's PropertiesChanged on the MPRIS path; only the followed player's lyrics count
    QDBusConnection::sessionBus().connect(QString(), mprisPath, propsIface, "PropertiesChanged",
                                          this, SLOT(playerSignal(QDBusMessage)));
}
QString Lyrics::key() const {
    return m_player->count() ? m_player->service() + "\n" + m_player->trackKey() : QString();
}
void Lyrics::trackChanged() {
    if (key() == m_key) return;
    restart();
}
void Lyrics::restart() {
    m_key = key();
    // Another player: read whether it has the lyrics switch
    if (m_player->service() != m_service) {
        m_service = m_player->service();
        if (m_playerToggle) { m_playerToggle = false; emit playerStateChanged(); }
        if (m_playerEnabled) { m_playerEnabled = false; emit playerEnabledChanged(); }
        if (!m_service.isEmpty()) askPlayerSwitch();
    }
    m_status.clear();
    if (m_reply) m_reply->abort();
    m_lines.clear(); m_source.clear(); m_rank = None; emit linesChanged();
    if (!m_enabled || m_key.isEmpty()) { m_settle.stop(); return; }
    // The player answers at once; files and the network once the track has settled
    if (m_fromPlayer) askPlayer();
    m_settle.start();
}
void Lyrics::lookUp() {
    if (m_key != key() || !m_enabled) return;
    if (m_fromFiles) readFile();
    if (m_fromLrclib && m_rank < File) askLrclib(false);
}
void Lyrics::offer(Rank rank, const QVariantList &lines, const QString &source) {
    if (rank < m_rank || (lines.isEmpty() && rank != m_rank)) return;
    m_rank = lines.isEmpty() ? None : rank;
    m_lines = lines; m_source = lines.isEmpty() ? QString() : source;
    if (!lines.isEmpty()) m_status.clear();
    emit linesChanged();
}

void Lyrics::askPlayer() {
    auto message = QDBusMessage::createMethodCall(m_player->service(), mprisPath, propsIface, "Get");
    message << lyricsIface << QStringLiteral("Lyrics");
    auto *watch = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message, 1500), this);
    const auto asked = m_key;
    connect(watch, &QDBusPendingCallWatcher::finished, this, [this, watch, asked] {
        QDBusPendingReply<QDBusVariant> reply = *watch;
        watch->deleteLater();
        // Players without the interface answer with an error: other sources then
        if (reply.isError() || asked != m_key) return;
        takePlayerJson(reply.value().variant().toString().toUtf8());
    });
}
void Lyrics::playerSignal(const QDBusMessage &message) {
    const auto args = message.arguments();
    if (!m_enabled || !m_fromPlayer || args.value(0).toString() != lyricsIface) return;
    if (message.service() != m_player->serviceOwner()) return;
    const auto changed = qdbus_cast<QVariantMap>(args.value(1));
    if (changed.contains("Enabled")) takeEnabled(changed.value("Enabled"));
    if (changed.contains("Lyrics")) {
        auto v = changed.value("Lyrics");
        if (v.metaType() == QMetaType::fromType<QDBusVariant>()) v = v.value<QDBusVariant>().variant();
        takePlayerJson(v.toString().toUtf8());
    } else if (args.value(2).toStringList().contains("Lyrics")) askPlayer();
}
void Lyrics::takePlayerJson(const QByteArray &json) {
    bool forTrack = false;
    const auto lines = parsePlayerJson(json, m_player->trackId(), &forTrack);
    if (!forTrack) return;
    if (!lines.isEmpty()) { offer(Player, lines, "player"); return; }
    // The player has no lyrics for this track: the other sources may still have them
    if (m_rank == Player) { m_rank = None; m_lines.clear(); m_source.clear(); m_settle.start(); }
    if (m_rank == None) { m_status = "none"; emit linesChanged(); }
}

void Lyrics::askPlayerSwitch() {
    auto message = QDBusMessage::createMethodCall(m_service, mprisPath, propsIface, "Get");
    message << lyricsIface << QStringLiteral("Enabled");
    auto *watch = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message, 1500), this);
    const auto asked = m_service;
    connect(watch, &QDBusPendingCallWatcher::finished, this, [this, watch, asked] {
        QDBusPendingReply<QDBusVariant> reply = *watch;
        watch->deleteLater();
        if (reply.isError() || asked != m_service) return;
        if (!m_playerToggle) { m_playerToggle = true; emit playerStateChanged(); }
        takeEnabled(QVariant::fromValue(reply.value()));
    });
}
void Lyrics::takeEnabled(const QVariant &value) {
    QVariant v = value;
    if (v.metaType() == QMetaType::fromType<QDBusVariant>()) v = v.value<QDBusVariant>().variant();
    if (!m_playerToggle) { m_playerToggle = true; emit playerStateChanged(); }
    if (v.toBool() != m_playerEnabled) { m_playerEnabled = v.toBool(); emit playerEnabledChanged(); }
}
void Lyrics::setPlayerEnabled(bool on) {
    if (!m_playerToggle || m_service.isEmpty()) return;
    auto message = QDBusMessage::createMethodCall(m_service, mprisPath, propsIface, "Set");
    message << lyricsIface << QStringLiteral("Enabled") << QVariant::fromValue(QDBusVariant(on));
    QDBusConnection::sessionBus().asyncCall(message, 1500);
    // Taken at once; the player's PropertiesChanged confirms it
    if (on != m_playerEnabled) { m_playerEnabled = on; emit playerEnabledChanged(); }
}

void Lyrics::readFile() {
    const QUrl url(m_player->pageUrl());
    if (!url.isLocalFile()) return;
    const QFileInfo audio(url.toLocalFile());
    const QDir dir = audio.dir();
    for (const auto &name : {audio.completeBaseName() + ".lrc", audio.completeBaseName() + ".LRC"}) {
        QFile f(dir.filePath(name));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const auto lines = parseLrc(QString::fromUtf8(f.readAll()));
        if (!lines.isEmpty()) { offer(File, lines, "file"); return; }
    }
}

// lrclib.net: /api/get finds the exact track (artist, title, album, length within 2 s);
// without a match /api/search by artist and title, taking a result of about the same length
void Lyrics::askLrclib(bool search) {
    const auto title = m_player->title(), artist = m_player->artist(), album = m_player->album();
    const qint64 seconds = m_player->duration() / 1000;
    if (title.isEmpty() || artist.isEmpty()) return;
    const QString cacheKey = artist + "\n" + title + "\n" + album + "\n" + QString::number(seconds);
    if (auto it = m_lrclibCache.constFind(cacheKey); it != m_lrclibCache.cend()) {
        if (!it->isEmpty()) offer(Lrclib, *it, "lrclib");
        return;
    }
    QUrlQuery q;
    q.addQueryItem("artist_name", artist);
    q.addQueryItem("track_name", title);
    if (!search) {
        if (seconds <= 0) { askLrclib(true); return; }
        if (!album.isEmpty()) q.addQueryItem("album_name", album);
        q.addQueryItem("duration", QString::number(seconds));
    }
    QUrl url(QStringLiteral("https://lrclib.net/api/") + (search ? "search" : "get"));
    url.setQuery(q);
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("spun-widget (https://github.com/Agent00K0T/spun-widget)"));
    request.setTransferTimeout(10000);
    if (m_reply) m_reply->abort();
    m_reply = m_network.get(request);
    const auto asked = m_key;
    connect(m_reply, &QNetworkReply::finished, this, [this, reply = m_reply.data(), asked, search, seconds, cacheKey] {
        reply->deleteLater();
        if (asked != m_key || reply->error() == QNetworkReply::OperationCanceledError) return;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError && status != 404) return;   // offline: ask again next time
        const auto doc = QJsonDocument::fromJson(reply->readAll());
        QString synced;
        if (!search) synced = doc.object().value("syncedLyrics").toString();
        else for (const auto &v : doc.array()) {
            const auto o = v.toObject();
            if (o.value("syncedLyrics").toString().isEmpty()) continue;
            if (seconds > 0 && qAbs(o.value("duration").toDouble() - seconds) > 3) continue;
            synced = o.value("syncedLyrics").toString();
            break;
        }
        if (synced.isEmpty() && !search) { askLrclib(true); return; }
        const auto lines = parseLrc(synced);
        m_lrclibCache.insert(cacheKey, lines);
        if (!lines.isEmpty()) offer(Lrclib, lines, "lrclib");
    });
}
