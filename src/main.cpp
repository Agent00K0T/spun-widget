// Spun Widget: the record player of Spun (https://github.com/yappologistic/Spun, commit d4448ec)
// as a desktop widget for Umbriel/Hyprland + Noctalia, showing and controlling the active MPRIS player.
#include "activeplayer.h"
#include "compositor.h"
#include "noctalia.h"
#include "theme.h"
#include "disc.h"

#include <LayerShellQt/Window>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QGuiApplication>
#include <QImage>
#include <QLocale>
#include <QPainterPath>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegion>
#include <QScreen>
#include <QStandardPaths>
#include <QTimer>
#include <QTransform>
#include <QTranslator>
#include <functional>

// Whether the window is on screen. Animations pause while it is covered (no frames are drawn then).
class WindowState : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool exposed READ exposed NOTIFY exposureChanged)
public:
    explicit WindowState(QObject *parent = nullptr) : QObject(parent) {}

    void attach(QWindow *window) {
        window->installEventFilter(this);
        if (window->isExposed() != m_exposed) {
            m_exposed = window->isExposed();
            emit exposureChanged();
        }
    }

    bool exposed() const { return m_exposed; }

    bool eventFilter(QObject *object, QEvent *event) override {
        if (event->type() == QEvent::Expose) {
            if (auto *window = qobject_cast<QWindow *>(object);
                window && window->isExposed() != m_exposed) {
                m_exposed = window->isExposed();
                emit exposureChanged();
            }
        }
        return QObject::eventFilter(object, event);
    }

signals:
    void exposureChanged();

private:
    bool m_exposed = false;
};

// Manages the snapshot shown in Noctalia's widget editor while the editor is open.
// The editor draws widgets itself and saves new geometry only when it closes, so the player
// sits on the background layer and publishes a PNG snapshot for the editor's frame to move.
// Once the frame leaves the player's spot (detected via grim), the player hides until close.
class EditorPreview : public QObject {
    Q_OBJECT
public:
    EditorPreview(QQuickWindow *window,
                  LayerShellQt::Window *layer,
                  std::function<void()> placeCallback)
        : QObject(window),
          m_window(window),
          m_layer(layer),
          m_place(std::move(placeCallback)),
          m_grim(new QProcess(this)),
          m_spotTimer(new QTimer(this)),
          m_previewTimer(new QTimer(this)) {
        m_spotTimer->setInterval(200);
        connect(m_spotTimer, &QTimer::timeout, this, &EditorPreview::checkSpot);
        connect(m_grim, &QProcess::finished, this, &EditorPreview::onGrimFinished);

        m_previewTimer->setSingleShot(true);
        m_previewTimer->setInterval(300);
        connect(m_previewTimer, &QTimer::timeout, this, &EditorPreview::snapshot);

        // Clear any snapshot left over from a crash during editing.
        if (const auto frame = noctaliaFrame()) {
            QFile pointer(pluginDataDir(frame->type) + QStringLiteral("/preview.txt"));
            if (pointer.open(QIODevice::ReadOnly) && !pointer.readAll().trimmed().isEmpty()) {
                publishPreview({});
            }
        }
    }

    ~EditorPreview() override {
        m_spotTimer->stop();
        m_previewTimer->stop();
        if (m_grim->state() != QProcess::NotRunning) {
            disconnect(m_grim, nullptr, this, nullptr);
            m_grim->kill();
            m_grim->waitForFinished(500);
        }
    }

    bool isEditing() const { return m_editing; }
    bool isHiddenForEdit() const { return m_editing && m_away; }

    void onEditorOpened() {
        if (m_editing) {
            return;
        }
        m_editing = true;
        m_away = false;
        m_misses = 0;
        if (m_layer) {
            m_layer->setLayer(LayerShellQt::Window::LayerBackground);
            m_window->requestUpdate();
        }
        snapshot();
        m_spotTimer->start();
    }

    void onEditorClosed() {
        if (!m_editing) {
            return;
        }
        m_editing = false;
        m_away = false;
        m_previewTimer->stop();
        m_spotTimer->stop();
        publishPreview({});
        if (m_layer) {
            m_layer->setLayer(LayerShellQt::Window::LayerBottom);
        }
        m_window->show();
        m_place();
    }

    void onSettingsUpdated() {
        if (!m_editing || m_window->property("widgetSettings") == m_settings) {
            return;
        }
        m_quiet.setRemainingTime(1500);
        m_previewTimer->start();
    }

private:
    static void publishPreview(const QString &path) {
        const auto frame = noctaliaFrame();
        if (!frame) {
            return;
        }
        const QString dir = pluginDataDir(frame->type);
        QDir().mkpath(dir);
        QFile pointer(dir + QStringLiteral("/preview.txt"));
        if (pointer.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            pointer.write(path.toUtf8());
        }
        QStringList args{QStringLiteral("msg"), QStringLiteral("plugin"), frame->type,
                         QStringLiteral("all"), QStringLiteral("preview")};
        if (!path.isEmpty()) {
            args.append(path);
        }
        QProcess::startDetached(QStringLiteral("noctalia"), args);
    }

    // Whether the screen shows the snapshot: the frame draws it pixel for pixel (mean difference
    // ~0), while the dimmed player under the editor differs by ~6 on average.
    static bool showsSnapshot(QImage screen, const QImage &image) {
        screen = screen.scaled(image.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                     .convertToFormat(QImage::Format_ARGB32);
        const QImage expected = image.convertToFormat(QImage::Format_ARGB32);
        qint64 opaque = 0;
        qint64 difference = 0;
        for (int y = 0; y < expected.height(); ++y) {
            const auto *a = reinterpret_cast<const QRgb *>(expected.constScanLine(y));
            const auto *b = reinterpret_cast<const QRgb *>(screen.constScanLine(y));
            for (int x = 0; x < expected.width(); ++x) {
                if (qAlpha(a[x]) < 255) {
                    continue;
                }
                ++opaque;
                difference += qMax(qAbs(qRed(a[x]) - qRed(b[x])),
                                   qMax(qAbs(qGreen(a[x]) - qGreen(b[x])),
                                        qAbs(qBlue(a[x]) - qBlue(b[x]))));
            }
        }
        return opaque > 0 && difference < 2 * opaque;
    }

    void checkSpot() {
        if (!m_editing || m_away || m_image.isNull() || !m_quiet.hasExpired()
            || m_grim->state() != QProcess::NotRunning) {
            return;
        }
        const QString grimExe = QStandardPaths::findExecutable(QStringLiteral("grim"));
        if (grimExe.isEmpty()) {
            return;
        }
        const QRect spot = m_window->property("housingRect").toRect();
        if (!spot.isValid()) {
            return;
        }
        m_grim->start(grimExe, {QStringLiteral("-t"), QStringLiteral("ppm"), QStringLiteral("-g"),
                                QStringLiteral("%1,%2 %3x%4")
                                    .arg(spot.x())
                                    .arg(spot.y())
                                    .arg(spot.width())
                                    .arg(spot.height()),
                                QStringLiteral("-")});
    }

    void onGrimFinished() {
        QImage screen;
        screen.loadFromData(m_grim->readAllStandardOutput(), "PPM");
        if (!m_editing || m_away || screen.isNull() || !m_quiet.hasExpired()) {
            return;
        }
        // Twice: a single capture may catch the frame empty while the editor rebuilds it.
        m_misses = showsSnapshot(screen, m_image) ? 0 : m_misses + 1;
        if (m_misses >= 2) {
            m_away = true;
            m_spotTimer->stop();
            m_window->hide();
        }
    }

    void snapshot() {
        const auto frame = noctaliaFrame();
        if (!m_editing || !frame) {
            return;
        }
        const QImage image = m_window->grabWindow();
        if (image.isNull()) {
            return;
        }
        // Only the turntable's housing: the frame stands for it.
        const double f = double(image.width()) / m_window->property("windowWidth").toDouble();
        const double x0 = 45 + m_window->property("padLeft").toDouble();
        m_image = image.copy(qRound(x0 * f), qRound(74 * f), qRound(440 * f), qRound(440 * f));
        m_settings = m_window->property("widgetSettings");
        m_misses = 0;
        m_quiet.setRemainingTime(800);
        // Alternating names: the frame reloads an image only when its path changes.
        const QString path = pluginDataDir(frame->type)
                             + QStringLiteral("/preview-%1.png").arg(m_serial++ % 2);
        QDir().mkpath(QFileInfo(path).absolutePath());
        if (m_image.save(path)) {
            publishPreview(path);
        }
    }

    QQuickWindow *m_window = nullptr;
    LayerShellQt::Window *m_layer = nullptr;
    std::function<void()> m_place;
    QProcess *m_grim = nullptr;
    QTimer *m_spotTimer = nullptr;
    QTimer *m_previewTimer = nullptr;
    bool m_editing = false;
    bool m_away = false;
    int m_serial = 0;
    int m_misses = 0;
    QImage m_image;
    QVariant m_settings;
    QDeadlineTimer m_quiet;
};

static void watchScreenGeometry(QQuickWindow *window, QScreen *screen, QTimer *debounce) {
    if (!screen) {
        return;
    }
    QObject::connect(screen, &QScreen::geometryChanged, window,
                     [debounce] { debounce->start(); }, Qt::UniqueConnection);
}

// The scene is 530x530 logical units (the turntable occupies the 440 px square at (45, 74)),
// with room at its sides for the sleeve that brings a record (Main.qml).
int main(int argc, char **argv) {
    qputenv("QT_QUICK_CONTROLS_STYLE", "Basic");
    QGuiApplication app(argc, argv);

    // Tooltips in the system language (English when there is no translation).
    QTranslator translator;
    if (translator.load(QLocale(), QStringLiteral("spun-widget"), QStringLiteral("_"),
                        QStringLiteral(":/i18n"))) {
        app.installTranslator(&translator);
    }

    // Some Wayland/OpenGL integrations default to Qt's basic 16 ms animation driver.
    // Use the vsync-driven loop unless explicitly overridden.
    if (QGuiApplication::platformName().startsWith(QLatin1String("wayland"))
        && !qEnvironmentVariableIsSet("QSG_RENDER_LOOP")) {
        qputenv("QSG_RENDER_LOOP", "threaded");
    }

    app.setApplicationName(QStringLiteral("spun-widget"));
    app.setApplicationDisplayName(QStringLiteral("Spun Widget"));
    app.setDesktopFileName(QStringLiteral("spun-widget"));
    QFont font(QFontInfo(QFontDatabase::systemFont(QFontDatabase::GeneralFont)).family());
    font.setPixelSize(14);
    app.setFont(font);

    // Declared before QQmlApplicationEngine so they outlive the QML context on shutdown.
    Theme theme;
    ActivePlayer player;
    DiscPresentation presentation;
    WindowState windowState;

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("activePlayer"), &player);
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("presentation"), &presentation);
    engine.rootContext()->setContextProperty(QStringLiteral("windowState"), &windowState);
    engine.load(QUrl(QStringLiteral("qrc:/qml/Main.qml")));
    if (engine.rootObjects().isEmpty()) {
        return 1;
    }

    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    windowState.attach(window);

    // Like Noctalia's desktop widgets: a bottom-layer surface under every window, on every
    // workspace, never taking keyboard focus (mouse only; Shift comes from a helper daemon).
    auto *layer = LayerShellQt::Window::get(window);
    if (layer) {
        layer->setScope(QStringLiteral("spun-widget"));
        layer->setLayer(LayerShellQt::Window::LayerBottom);
        layer->setExclusiveZone(0);
        layer->setKeyboardInteractivity(LayerShellQt::Window::KeyboardInteractivityNone);
        layer->setAnchors({});
        // Keep the window if the monitor momentarily disconnects (e.g. HDMI signal blink).
        layer->setCloseOnDismissed(false);
    }
    app.setQuitOnLastWindowClosed(false);

    // Room at the sides of the scene (Main.qml: padLeft, padRight) for the sleeve.
    const double padLeft = window->property("padLeft").toDouble();
    const QSizeF full(window->property("windowWidth").toDouble(),
                      window->property("windowHeight").toDouble());

    const auto fit = [window, padLeft, full](double scale) {
        window->setProperty("widgetScale", scale);
        window->resize(qRound(full.width() * scale), qRound(full.height() * scale));
        // Scale the scene, never QQuickWindow's input-coordinate root.
        if (auto *content = window->property("contentItem").value<QQuickItem *>()) {
            content->setTransformOrigin(QQuickItem::TopLeft);
            content->setScale(scale);
            content->setSize(full);
        }
        // Clicks outside the turntable fall through to the desktop.
        QPainterPath housing;
        housing.addRoundedRect(QRectF(45, 74, 440, 440), 28, 28);
        QTransform zoom;
        zoom.scale(scale, scale);
        zoom.translate(padLeft, 0);
        window->setMask(zoom.map(QRegion(housing.toFillPolygon().toPolygon())));
    };

    const auto place = [window, layer, &app, fit, padLeft] {
        const auto frame = noctaliaFrame();
        // Missing settings fall back to the defaults in Main.qml (the plugin's defaults).
        QVariantMap settings = frame ? frame->settings : QVariantMap();
        settings.insert(publishedSettings());
        window->setProperty("widgetSettings", settings);
        if (!frame || !layer) {
            if (layer) {
                layer->setAnchors({});
            }
            fit(1);
            return;
        }
        QScreen *screen = window->screen();
        for (auto *candidate : app.screens()) {
            if (candidate->name() == frame->output) {
                screen = candidate;
            }
        }
        const QRect area = screen ? screen->geometry() : QRect();
        // Noctalia rescales widgets when the output size differs from the placement size.
        const double fx = frame->placementWidth > 0 && area.width() > 0
                              ? area.width() / frame->placementWidth
                              : 1;
        const double fy = frame->placementHeight > 0 && area.height() > 0
                              ? area.height() / frame->placementHeight
                              : 1;
        const double scale = qBound(0.2, qMin(frame->width * fx, frame->height * fy) / 440.0, 3.0);
        fit(scale);
        const double left = frame->cx * fx - 220 * scale - (45 + padLeft) * scale;
        const double top = frame->cy * fy - 220 * scale - 74 * scale;
        layer->setAnchors(LayerShellQt::Window::Anchors(LayerShellQt::Window::AnchorTop
                                                        | LayerShellQt::Window::AnchorLeft));
        layer->setMargins(QMargins(qRound(left), qRound(top), 0, 0));
        // Where the housing is on the screen (compared with the editor's snapshot).
        window->setProperty("housingRect",
                            QRect(area.x() + qRound(left + (45 + padLeft) * scale),
                                  area.y() + qRound(top + 74 * scale),
                                  qRound(440 * scale),
                                  qRound(440 * scale)));
        // A paused, static widget draws no frames; commit the new position now.
        window->requestUpdate();
    };
    place();

    // Noctalia rewrites its settings file when a widget is moved; follow it live.
    auto *watcher = new QFileSystemWatcher(window);
    auto *debounce = new QTimer(window);
    debounce->setSingleShot(true);
    debounce->setInterval(150);
    QObject::connect(debounce, &QTimer::timeout, window, place);

    const auto watch = [watcher] {
        for (const auto &path : {noctaliaSettingsPath(), publishedSettingsPath()}) {
            if (path.isEmpty()) {
                continue;
            }
            if (!watcher->files().contains(path) && QFile::exists(path)) {
                watcher->addPath(path);
            }
            const QString dir = QFileInfo(path).absolutePath();
            if (QFileInfo::exists(dir) && !watcher->directories().contains(dir)) {
                watcher->addPath(dir);
            }
        }
    };
    watch();
    QObject::connect(watcher, &QFileSystemWatcher::fileChanged, window, [watch, debounce] {
        watch();
        debounce->start();
    });
    QObject::connect(watcher, &QFileSystemWatcher::directoryChanged, window, [watch, debounce] {
        watch();
        debounce->start();
    });

    auto *preview = new EditorPreview(window, layer, place);
    QObject::connect(debounce, &QTimer::timeout, preview, &EditorPreview::onSettingsUpdated);

    // Without keyboard focus, Shift (needle precision and snapping) is written by a small helper
    // into $XDG_RUNTIME_DIR/spun-widget/shift. Keep fallback support for legacy spun-shift
    // without watching all of $XDG_RUNTIME_DIR.
    const QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR", QStringLiteral("/tmp"));
    const QString shiftDir = runtimeDir + QStringLiteral("/spun-widget");
    const QString shiftPath = shiftDir + QStringLiteral("/shift");
    const QString legacyShiftPath = runtimeDir + QStringLiteral("/spun-shift");
    QDir().mkpath(shiftDir);

    auto *shiftWatcher = new QFileSystemWatcher(window);
    shiftWatcher->addPath(shiftDir);
    const auto readShift = [window, shiftWatcher, shiftPath, legacyShiftPath] {
        if (QFile::exists(shiftPath) && !shiftWatcher->files().contains(shiftPath)) {
            shiftWatcher->addPath(shiftPath);
        }
        const bool useNew = QFile::exists(shiftPath);
        const QString activePath = useNew ? shiftPath : legacyShiftPath;
        if (!useNew && QFile::exists(legacyShiftPath)
            && !shiftWatcher->files().contains(legacyShiftPath)) {
            shiftWatcher->addPath(legacyShiftPath);
        }
        QFile file(activePath);
        window->setProperty("shiftHeld", file.open(QIODevice::ReadOnly) && file.read(1) == "1");
    };
    readShift();
    QObject::connect(shiftWatcher, &QFileSystemWatcher::fileChanged, window, readShift);
    QObject::connect(shiftWatcher, &QFileSystemWatcher::directoryChanged, window, readShift);

    for (QScreen *screen : app.screens()) {
        watchScreenGeometry(window, screen, debounce);
    }

    window->show();

    auto *compositor = new CompositorMonitor(window);
    auto *raise = new QTimer(window);
    raise->setSingleShot(true);
    raise->setInterval(100);
    QObject::connect(raise, &QTimer::timeout, window, [window, place, preview] {
        if (preview->isEditing()) {
            return;
        }
        window->hide();
        window->show();
        place();
    });
    QObject::connect(compositor, &CompositorMonitor::frameLayerOpened, raise,
                     qOverload<>(&QTimer::start));
    QObject::connect(compositor, &CompositorMonitor::editorOpened, preview,
                     &EditorPreview::onEditorOpened);
    QObject::connect(compositor, &CompositorMonitor::editorClosed, preview,
                     &EditorPreview::onEditorClosed);
    compositor->start();

    // A screen came back after the monitor went away: map the window again on the Noctalia
    // frame's output. A burst of events (screen added, mode changed) merges into one re-map.
    auto *remap = new QTimer(window);
    remap->setSingleShot(true);
    remap->setInterval(500);
    QObject::connect(remap, &QTimer::timeout, window, [window, &app, place, preview] {
        const auto frame = noctaliaFrame();
        QScreen *target = nullptr;
        for (auto *candidate : app.screens()) {
            if (!candidate->name().isEmpty()
                && (!target || (frame && candidate->name() == frame->output))) {
                target = candidate;
            }
        }
        if (!target) {
            return;
        }
        window->hide();
        window->setScreen(target);
        if (!preview->isHiddenForEdit()) {
            window->show();
        }
        if (!preview->isEditing()) {
            place();
        }
    });
    QObject::connect(&app, &QGuiApplication::screenAdded, window, [window, debounce, remap](QScreen *screen) {
        watchScreenGeometry(window, screen, debounce);
        remap->start();
    });

    return app.exec();
}

#include "main.moc"
