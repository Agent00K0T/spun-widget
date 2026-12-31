#include "activeplayer.h"
#include "compositor.h"
#include "noctalia.h"
#include "palette.h"

#include <QColor>
#include <QCoreApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>

namespace {

int g_failures = 0;

void check(bool condition, const char *expr, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(cond) check((cond), #cond, __LINE__)

void testPalette() {
    CHECK(coverColors(QImage(), 2).isEmpty());

    // Pure black / white yields no colours.
    QImage black(32, 32, QImage::Format_RGB32);
    black.fill(Qt::black);
    CHECK(coverColors(black, 2).isEmpty());

    // Mid-grey is classified as grey.
    QImage grey(32, 32, QImage::Format_RGB32);
    grey.fill(QColor(128, 128, 128));
    const auto greyColours = coverColors(grey, 2);
    CHECK(greyColours.size() == 1);
    CHECK(isGrey(greyColours.first()));

    // Single vivid colour returns one dominant colour that is not grey.
    QImage red(32, 32, QImage::Format_RGB32);
    red.fill(QColor(220, 40, 40));
    const auto redColours = coverColors(red, 2);
    CHECK(redColours.size() == 1);
    CHECK(!isGrey(redColours.first()));
    CHECK(redColours.first().red() > redColours.first().blue());

    // Two well-separated vivid colours return both.
    QImage split(32, 32, QImage::Format_RGB32);
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
            split.setPixelColor(x, y, x < 16 ? QColor(230, 40, 40) : QColor(40, 90, 230));
        }
    }
    const auto splitColours = coverColors(split, 2);
    CHECK(splitColours.size() == 2);
    CHECK(!isGrey(splitColours[0]));
    CHECK(!isGrey(splitColours[1]));
}

void testNoctaliaParser() {
    const QString toml = QStringLiteral(R"toml(
[desktop_widgets.widget.desktop-widget-b]
type = "agent00k0t/spun-widget:spun" # trailing comment
output = 'HDMI-A-1'
cx = 900.0
cy = 500.0
box_width = 400.0
box_height = 400.0
placement_width = 1920.0
placement_height = 1080.0

[desktop_widgets.widget.desktop-widget-b.settings]
player_color = "default"
chapters = false
escaped_note = "a \"quoted\" # value"
players = [
    "firefox",
    'mpv', # single-quoted item
    "vlc \"extra\"",
]

[desktop_widgets.widget.desktop-widget-a]
type = "local/spun-widget:spun"
output = "DP-1"
cx = 300.0
cy = 200.0
box_width = 320.0
box_height = 320.0

[desktop_widgets.widget.desktop-widget-a.settings]
record_color = "cover"
)toml");

    const auto frame = parseNoctaliaSettings(toml);
    CHECK(frame.has_value());
    // Sorted id selection picks desktop-widget-a deterministically over desktop-widget-b.
    CHECK(frame->type == QLatin1String("local/spun-widget:spun"));
    CHECK(frame->output == QLatin1String("DP-1"));
    CHECK(frame->cx == 300.0);
    CHECK(frame->cy == 200.0);
    CHECK(frame->width == 320.0);
    CHECK(frame->settings.value(QStringLiteral("record_color")).toString() == QLatin1String("cover"));

    const QString single = QStringLiteral(R"toml(
[desktop_widgets.widget.w1]
type = "agent00k0t/spun-widget:spun" # comment with "quote"
output = 'HDMI-A-1'
cx = 100.0
cy = 100.0
box_width = 250.0
box_height = 250.0

[desktop_widgets.widget.w1.settings]
chapters = false
escaped_note = "a \"quoted\" # value"
players = [
    "firefox",
    'mpv', # comment
    "vlc \"extra\"",
]
)toml");
    const auto parsed = parseNoctaliaSettings(single);
    CHECK(parsed.has_value());
    CHECK(parsed->output == QLatin1String("HDMI-A-1"));
    CHECK(parsed->settings.value(QStringLiteral("chapters")).toBool() == false);
    CHECK(parsed->settings.value(QStringLiteral("escaped_note")).toString()
          == QLatin1String("a \"quoted\" # value"));
    const QStringList players = parsed->settings.value(QStringLiteral("players")).toStringList();
    CHECK(players.size() == 3);
    CHECK(players.value(0) == QLatin1String("firefox"));
    CHECK(players.value(1) == QLatin1String("mpv"));
    CHECK(players.value(2) == QLatin1String("vlc \"extra\""));
}

QByteArray layersEvent(const QJsonArray &layers) {
    QJsonObject obj;
    obj.insert(QStringLiteral("event"), QStringLiteral("layers"));
    obj.insert(QStringLiteral("data"), layers);
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

QJsonObject layerEntry(const QString &ns, bool mapped = true) {
    QJsonObject obj;
    obj.insert(QStringLiteral("namespace"), ns);
    obj.insert(QStringLiteral("mapped"), mapped);
    return obj;
}

void testCompositorUmbriel() {
    CompositorMonitor monitor;
    int raised = 0;
    int opened = 0;
    int closed = 0;
    QObject::connect(&monitor, &CompositorMonitor::frameLayerOpened, [&] { ++raised; });
    QObject::connect(&monitor, &CompositorMonitor::editorOpened, [&] { ++opened; });
    QObject::connect(&monitor, &CompositorMonitor::editorClosed, [&] { ++closed; });

    // Ignore invalid JSON and unrelated events.
    monitor.processUmbrielLayersJson("not json");
    monitor.processUmbrielLayersJson(R"({"event":"windows","data":[]})");
    CHECK(raised == 0 && opened == 0 && closed == 0);

    // Frame appears below own surface -> no raise needed.
    const QString frameNs = QStringLiteral("noctalia-desktop-widget-agent00k0t/spun-widget:spun-1");
    monitor.processUmbrielLayersJson(layersEvent({layerEntry(frameNs), layerEntry(QStringLiteral("spun-widget"))}));
    CHECK(raised == 0);

    // Frame appears above own surface -> raise once, do not loop on duplicate snapshots.
    monitor.processUmbrielLayersJson(layersEvent({layerEntry(QStringLiteral("spun-widget")), layerEntry(frameNs)}));
    monitor.processUmbrielLayersJson(layersEvent({layerEntry(QStringLiteral("spun-widget")), layerEntry(frameNs)}));
    CHECK(raised == 1);

    // After raising (frame below own), a future frame-above triggers raise again.
    monitor.processUmbrielLayersJson(layersEvent({layerEntry(frameNs), layerEntry(QStringLiteral("spun-widget"))}));
    monitor.processUmbrielLayersJson(layersEvent({layerEntry(QStringLiteral("spun-widget")), layerEntry(frameNs)}));
    CHECK(raised == 2);

    // Editor opens and closes.
    monitor.processUmbrielLayersJson(layersEvent({layerEntry(QStringLiteral("noctalia-desktop-widgets-editor"))}));
    monitor.processUmbrielLayersJson(layersEvent({layerEntry(QStringLiteral("noctalia-desktop-widgets-editor"))}));
    CHECK(opened == 1 && closed == 0);

    monitor.processUmbrielLayersJson(layersEvent({layerEntry(frameNs), layerEntry(QStringLiteral("spun-widget"))}));
    CHECK(closed == 1);
    CHECK(raised == 2);
}

void testUrlHelpers() {
    CHECK(ActivePlayer::videoKey(QStringLiteral("https://www.youtube.com/watch?v=abc123&list=PL1"))
          == QLatin1String("youtube:abc123"));
    CHECK(ActivePlayer::videoKey(QStringLiteral("https://youtu.be/xyz789?t=10"))
          == QLatin1String("youtube:xyz789"));
    CHECK(ActivePlayer::videoKey(QStringLiteral("https://www.youtube.com/shorts/sh111"))
          == QLatin1String("youtube:sh111"));
    CHECK(ActivePlayer::videoKey(QStringLiteral("https://www.youtube.com/live/lv222"))
          == QLatin1String("youtube:lv222"));
    CHECK(ActivePlayer::videoKey(QStringLiteral("https://www.youtube.com/embed/em333"))
          == QLatin1String("youtube:em333"));
    CHECK(ActivePlayer::videoKey(QStringLiteral("https://music.example.com/track/1"))
          == QLatin1String("https://music.example.com/track/1"));

    CHECK(ActivePlayer::isYoutubePreview(QStringLiteral("https://www.youtube.com/")));
    CHECK(ActivePlayer::isYoutubePreview(QStringLiteral("https://www.youtube.com/results?search_query=test")));
    CHECK(!ActivePlayer::isYoutubePreview(QStringLiteral("https://www.youtube.com/watch?v=abc123")));
    CHECK(!ActivePlayer::isYoutubePreview(QStringLiteral("https://open.spotify.com/track/123")));
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    testPalette();
    testNoctaliaParser();
    testCompositorUmbriel();
    testUrlHelpers();
    if (g_failures > 0) {
        std::fprintf(stderr, "%d test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All C++ tests passed.\n");
    return 0;
}
