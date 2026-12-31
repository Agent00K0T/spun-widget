#pragma once

#include <QByteArray>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QTimer>

// Watches layer-shell events from Hyprland or Umbriel so the widget stays above
// Noctalia's transparent frame and hides/publishes a snapshot while the widget editor is open.
class CompositorMonitor : public QObject {
    Q_OBJECT
public:
    explicit CompositorMonitor(QObject *parent = nullptr);
    ~CompositorMonitor() override;

    void start();
    // Parse a single JSON line from `umbriel subscribe layers` (public for unit tests).
    void processUmbrielLayersJson(const QByteArray &line);

signals:
    void frameLayerOpened();
    void editorOpened();
    void editorClosed();

private:
    void startHyprland(const QString &signature);
    void startUmbriel(const QString &executable);
    void onHyprlandData();
    void onUmbrielOutput();

    QLocalSocket *m_socket = nullptr;
    QProcess *m_process = nullptr;
    QByteArray m_buffer;
    QTimer m_restart;
    QString m_umbrielPath;
    bool m_stopping = false;
    bool m_editorOpen = false;
    bool m_hadFrame = false;
    bool m_raisedForFrame = false;
};
