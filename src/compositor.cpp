#include "compositor.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

CompositorMonitor::CompositorMonitor(QObject *parent) : QObject(parent) {
    m_restart.setSingleShot(true);
    m_restart.setInterval(2000);
    connect(&m_restart, &QTimer::timeout, this, [this] {
        if (!m_stopping && !m_umbrielPath.isEmpty()) {
            startUmbriel(m_umbrielPath);
        }
    });
}

CompositorMonitor::~CompositorMonitor() {
    m_stopping = true;
    m_restart.stop();
    if (m_process) {
        disconnect(m_process, nullptr, this, nullptr);
        if (m_process->state() != QProcess::NotRunning) {
            m_process->terminate();
            if (!m_process->waitForFinished(500)) {
                m_process->kill();
                m_process->waitForFinished(500);
            }
        }
    }
    if (m_socket) {
        disconnect(m_socket, nullptr, this, nullptr);
        m_socket->abort();
    }
}

void CompositorMonitor::start() {
    const QString hyprSignature = qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE");
    if (!hyprSignature.isEmpty()) {
        startHyprland(hyprSignature);
        return;
    }
    const QString umbriel = QStandardPaths::findExecutable(QStringLiteral("umbriel"));
    if (!umbriel.isEmpty()) {
        m_umbrielPath = umbriel;
        startUmbriel(umbriel);
    }
}

void CompositorMonitor::startHyprland(const QString &signature) {
    if (!m_socket) {
        m_socket = new QLocalSocket(this);
        connect(m_socket, &QLocalSocket::readyRead, this, &CompositorMonitor::onHyprlandData);
    }
    const QString socketPath = qEnvironmentVariable("XDG_RUNTIME_DIR")
                               + QStringLiteral("/hypr/")
                               + signature
                               + QStringLiteral("/.socket2.sock");
    m_socket->connectToServer(socketPath);
}

void CompositorMonitor::startUmbriel(const QString &executable) {
    if (!m_process) {
        m_process = new QProcess(this);
        connect(m_process, &QProcess::readyReadStandardOutput, this, &CompositorMonitor::onUmbrielOutput);
        connect(m_process, &QProcess::finished, this, [this] {
            if (!m_stopping) {
                m_restart.start();
            }
        });
        connect(m_process, &QProcess::errorOccurred, this, [this] {
            if (!m_stopping && m_process->state() == QProcess::NotRunning) {
                m_restart.start();
            }
        });
    }
    if (m_process->state() != QProcess::NotRunning) {
        return;
    }
    m_buffer.clear();
    m_process->start(executable, {QStringLiteral("subscribe"), QStringLiteral("layers")});
}

void CompositorMonitor::onHyprlandData() {
    while (m_socket && m_socket->canReadLine()) {
        const QByteArray line = m_socket->readLine().trimmed();
        if (line.startsWith("openlayer>>noctalia-desktop-widget-") && line.contains("/spun-widget:spun")) {
            emit frameLayerOpened();
        } else if (line == "openlayer>>noctalia-desktop-widgets-editor" && !m_editorOpen) {
            m_editorOpen = true;
            emit editorOpened();
        } else if (line == "closelayer>>noctalia-desktop-widgets-editor" && m_editorOpen) {
            m_editorOpen = false;
            emit editorClosed();
        }
    }
}

void CompositorMonitor::onUmbrielOutput() {
    if (!m_process) {
        return;
    }
    m_buffer.append(m_process->readAllStandardOutput());
    qsizetype newline = -1;
    while ((newline = m_buffer.indexOf('\n')) >= 0) {
        const QByteArray line = m_buffer.left(newline).trimmed();
        m_buffer.remove(0, newline + 1);
        if (!line.isEmpty()) {
            processUmbrielLayersJson(line);
        }
    }
}

void CompositorMonitor::processUmbrielLayersJson(const QByteArray &line) {
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        return;
    }
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("event")).toString() != QLatin1String("layers")) {
        return;
    }
    const QJsonArray layers = root.value(QStringLiteral("data")).toArray();

    bool editorNow = false;
    int ownIndex = -1;
    int frameIndex = -1;
    for (int i = 0; i < layers.size(); ++i) {
        const QJsonObject layer = layers.at(i).toObject();
        if (!layer.value(QStringLiteral("mapped")).toBool()) {
            continue;
        }
        const QString ns = layer.value(QStringLiteral("namespace")).toString();
        if (ns == QLatin1String("noctalia-desktop-widgets-editor")) {
            editorNow = true;
        } else if (ns == QLatin1String("spun-widget")) {
            ownIndex = i;
        } else if (ns.startsWith(QLatin1String("noctalia-desktop-widget-"))
                   && ns.contains(QLatin1String("/spun-widget:spun"))) {
            frameIndex = i;
        }
    }

    if (!m_editorOpen && editorNow) {
        m_editorOpen = true;
        emit editorOpened();
    } else if (m_editorOpen && !editorNow) {
        m_editorOpen = false;
        emit editorClosed();
    }

    if (frameIndex < 0) {
        m_hadFrame = false;
        m_raisedForFrame = false;
        return;
    }

    if (!editorNow) {
        if (ownIndex >= 0 && frameIndex < ownIndex) {
            m_raisedForFrame = false;
        } else if ((!m_hadFrame || (ownIndex >= 0 && frameIndex > ownIndex)) && !m_raisedForFrame) {
            m_raisedForFrame = true;
            emit frameLayerOpened();
        }
        m_hadFrame = true;
    }
}
