#pragma once

#include <QString>
#include <QVariantMap>
#include <optional>

// Geometry and settings of the "<author>/spun-widget:spun" desktop widget in Noctalia's settings.
struct NoctaliaFrame {
    QString type;
    QString output;
    double cx = 0;
    double cy = 0;
    double width = 0;
    double height = 0;
    double placementWidth = 0;
    double placementHeight = 0;
    QVariantMap settings;
};

QString noctaliaSettingsPath();
QString publishedSettingsPath();
QString pluginDataDir(const QString &type);
QVariantMap publishedSettings();

// Pure parser for Noctalia's settings.toml (exported for unit tests).
std::optional<NoctaliaFrame> parseNoctaliaSettings(const QString &content);
std::optional<NoctaliaFrame> noctaliaFrame();
