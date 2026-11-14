#pragma once
#include <QDBusMessage>
#include <QHash>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVariantList>

class ActivePlayer;

// Timed lyrics of the playing track, for the sleeve that lies behind the turntable.
// Sources, best first:
//  1. the player itself, through the io.github.agent00k0t.Spun.Lyrics1 D-Bus interface on its MPRIS
//     object (README: "Lyrics from the player"), with the time of every word;
//  2. an .lrc file next to a local audio file (plain or enhanced LRC);
//  3. lrclib.net, looked up by artist, title, album and length (sends them to lrclib.net).
// Each line: {start, end, words: [{start, end, text}]} in ms. Lines without word times get word
// times spread over the line by length.
class Lyrics : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList lines READ lines NOTIFY linesChanged)
    Q_PROPERTY(bool available READ available NOTIFY linesChanged)
    Q_PROPERTY(QString source READ source NOTIFY linesChanged)
    // "none": the track has no lyrics (the player said so); "" otherwise
    Q_PROPERTY(QString status READ status NOTIFY linesChanged)
    // The player can turn its lyrics on and off (the interface's Enabled property, e.g. Libra
    // Music's karaoke); the sleeve and that switch follow each other
    Q_PROPERTY(bool playerToggle READ playerToggle NOTIFY playerStateChanged)
    Q_PROPERTY(bool playerEnabled READ playerEnabled NOTIFY playerEnabledChanged)
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY settingsChanged)
    Q_PROPERTY(bool fromPlayer READ fromPlayer WRITE setFromPlayer NOTIFY settingsChanged)
    Q_PROPERTY(bool fromFiles READ fromFiles WRITE setFromFiles NOTIFY settingsChanged)
    Q_PROPERTY(bool fromLrclib READ fromLrclib WRITE setFromLrclib NOTIFY settingsChanged)
public:
    explicit Lyrics(ActivePlayer *player, QObject *parent = nullptr);
    QVariantList lines() const { return m_lines; }
    bool available() const { return !m_lines.isEmpty(); }
    QString source() const { return m_source; }
    QString status() const { return m_status; }
    bool playerToggle() const { return m_playerToggle; }
    bool playerEnabled() const { return m_playerEnabled; }
    Q_INVOKABLE void setPlayerEnabled(bool on);
    bool enabled() const { return m_enabled; }
    bool fromPlayer() const { return m_fromPlayer; }
    bool fromFiles() const { return m_fromFiles; }
    bool fromLrclib() const { return m_fromLrclib; }
    void setEnabled(bool on) { if (on != m_enabled) { m_enabled = on; emit settingsChanged(); restart(); } }
    void setFromPlayer(bool on) { if (on != m_fromPlayer) { m_fromPlayer = on; emit settingsChanged(); restart(); } }
    void setFromFiles(bool on) { if (on != m_fromFiles) { m_fromFiles = on; emit settingsChanged(); restart(); } }
    void setFromLrclib(bool on) { if (on != m_fromLrclib) { m_fromLrclib = on; emit settingsChanged(); restart(); } }

    static QVariantList parseLrc(const QString &text);
    static QVariantList parsePlayerJson(const QByteArray &json, const QString &trackId, bool *forTrack);
signals:
    void linesChanged();
    void settingsChanged();
    void playerStateChanged();
    void playerEnabledChanged();
private slots:
    void playerSignal(const QDBusMessage &message);
private:
    enum Rank { None = 0, Lrclib = 1, File = 2, Player = 3 };
    QString key() const;
    void trackChanged();
    void restart();
    void lookUp();
    void askPlayer();
    void askPlayerSwitch();
    void takeEnabled(const QVariant &value);
    void takePlayerJson(const QByteArray &json);
    void readFile();
    void askLrclib(bool search);
    void offer(Rank rank, const QVariantList &lines, const QString &source);

    ActivePlayer *m_player;
    bool m_enabled = true, m_fromPlayer = true, m_fromFiles = true, m_fromLrclib = false;
    QString m_key;
    QVariantList m_lines;
    QString m_source;
    QString m_status;
    QString m_service;   // the player the switch was read from
    bool m_playerToggle = false, m_playerEnabled = false;
    Rank m_rank = None;
    QTimer m_settle;   // browsers flicker between tracks: look up once the track stays
    QNetworkAccessManager m_network;
    QPointer<QNetworkReply> m_reply;
    QHash<QString, QVariantList> m_lrclibCache;   // also empty results: no second request
};
