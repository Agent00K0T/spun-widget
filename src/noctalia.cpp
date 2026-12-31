#include "noctalia.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <algorithm>

namespace {

// Strip a TOML '#' comment outside quoted string literals.
QString stripTomlComment(const QString &line) {
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (qsizetype i = 0; i < line.size(); ++i) {
        const QChar ch = line[i];
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                inDouble = false;
            }
        } else if (inSingle) {
            if (ch == '\'') {
                inSingle = false;
            }
        } else if (ch == '"') {
            inDouble = true;
        } else if (ch == '\'') {
            inSingle = true;
        } else if (ch == '#') {
            return line.left(i);
        }
    }
    return line;
}

// Parse a TOML basic ("...") or literal ('...') string starting at pos.
// Advances pos past the closing quote on success.
bool parseQuotedString(const QString &text, qsizetype &pos, QString &out) {
    if (pos >= text.size()) {
        return false;
    }
    const QChar quote = text[pos];
    if (quote != '"' && quote != '\'') {
        return false;
    }
    ++pos;
    out.clear();
    while (pos < text.size()) {
        const QChar ch = text[pos++];
        if (quote == '"') {
            if (ch == '\\' && pos < text.size()) {
                const QChar esc = text[pos++];
                switch (esc.unicode()) {
                case '"': out.append('"'); break;
                case '\\': out.append('\\'); break;
                case 'n': out.append('\n'); break;
                case 't': out.append('\t'); break;
                case 'r': out.append('\r'); break;
                case 'b': out.append('\b'); break;
                case 'f': out.append('\f'); break;
                default: out.append(esc); break;
                }
                continue;
            }
            if (ch == '"') {
                return true;
            }
        } else {
            // Literal TOML strings have no escape sequences.
            if (ch == '\'') {
                return true;
            }
        }
        out.append(ch);
    }
    return false;
}

// Locate the closing ']' of a TOML array outside quoted strings, or -1 if incomplete.
qsizetype findArrayEnd(const QString &text) {
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar ch = text[i];
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                inDouble = false;
            }
        } else if (inSingle) {
            if (ch == '\'') {
                inSingle = false;
            }
        } else if (ch == '"') {
            inDouble = true;
        } else if (ch == '\'') {
            inSingle = true;
        } else if (ch == ']') {
            return i;
        }
    }
    return -1;
}

QStringList parseStringArray(const QString &body) {
    QStringList items;
    qsizetype pos = 0;
    while (pos < body.size()) {
        const QChar ch = body[pos];
        if (ch == '"' || ch == '\'') {
            QString item;
            if (!parseQuotedString(body, pos, item)) {
                break;
            }
            items.append(item);
        } else {
            ++pos;
        }
    }
    return items;
}

QVariant parseScalar(const QString &raw, bool &isString) {
    isString = false;
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    if (trimmed[0] == '"' || trimmed[0] == '\'') {
        qsizetype pos = 0;
        QString parsed;
        if (parseQuotedString(trimmed, pos, parsed) && trimmed.mid(pos).trimmed().isEmpty()) {
            isString = true;
            return parsed;
        }
        return {};
    }
    if (trimmed == QLatin1String("true")) {
        return true;
    }
    if (trimmed == QLatin1String("false")) {
        return false;
    }
    bool ok = false;
    const double number = trimmed.toDouble(&ok);
    if (ok) {
        return number;
    }
    return {};
}

} // namespace

QString noctaliaSettingsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation)
           + QStringLiteral("/noctalia/settings.toml");
}

// Noctalia saves widget settings to settings.toml only when its settings menu closes; the
// plugin's script (anchor.luau) publishes them here at once, and these values win.
// The plugin's data directory is named after its id (<author>/spun-widget); take the newest file.
QString publishedSettingsPath() {
    const QDir data(QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation)
                    + QStringLiteral("/noctalia/plugins/data"));
    QString newest;
    QDateTime newestTime;
    for (const auto &author : data.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QFileInfo file(data.filePath(author + QStringLiteral("/spun-widget/settings.json")));
        if (file.exists() && (newest.isEmpty() || file.lastModified() > newestTime)) {
            newest = file.filePath();
            newestTime = file.lastModified();
        }
    }
    return newest;
}

// The plugin's data directory (noctalia.pluginDataDir() of "<author>/spun-widget").
QString pluginDataDir(const QString &type) {
    return QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation)
           + QStringLiteral("/noctalia/plugins/data/")
           + type.section('/', 0, 0)
           + QStringLiteral("/spun-widget");
}

QVariantMap publishedSettings() {
    const QString path = publishedSettingsPath();
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QJsonDocument::fromJson(file.readAll()).object().toVariantMap();
}

std::optional<NoctaliaFrame> parseNoctaliaSettings(const QString &content) {
    static const QRegularExpression header(
        QStringLiteral("^\\s*\\[desktop_widgets\\.widget\\.([^\\].]+)(\\.settings)?\\]\\s*$"));
    static const QRegularExpression keyValue(
        QStringLiteral("^\\s*([A-Za-z0-9_-]+)\\s*=\\s*(.*)$"));

    QHash<QString, QHash<QString, QString>> widgets;
    QHash<QString, QVariantMap> settings;
    QString id;
    bool inSettings = false;

    const auto lines = content.split('\n');
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QString line = stripTomlComment(lines[i]);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty()) {
            continue;
        }
        if (const auto match = header.match(line); match.hasMatch()) {
            id = match.captured(1);
            inSettings = !match.captured(2).isEmpty();
            continue;
        }
        if (trimmed.startsWith('[')) {
            id.clear();
            continue;
        }
        if (id.isEmpty()) {
            continue;
        }

        const auto match = keyValue.match(line);
        if (!match.hasMatch()) {
            continue;
        }
        const QString key = match.captured(1);
        const QString rhs = match.captured(2).trimmed();

        // A list of strings, on one line or spread across several lines: key = [ "a", 'b' ]
        if (rhs.startsWith('[')) {
            QString text = rhs.mid(1);
            qsizetype end = findArrayEnd(text);
            while (end < 0 && i + 1 < lines.size()) {
                text.append('\n');
                text.append(stripTomlComment(lines[++i]));
                end = findArrayEnd(text);
            }
            if (inSettings && end >= 0) {
                settings[id].insert(key, parseStringArray(text.left(end)));
            }
            continue;
        }

        bool isString = false;
        const QVariant value = parseScalar(rhs, isString);
        if (!value.isValid()) {
            continue;
        }
        if (!inSettings) {
            widgets[id].insert(key, isString ? value.toString() : rhs);
        } else {
            settings[id].insert(key, value);
        }
    }

    // Sort widget ids so the choice is deterministic when more than one frame exists.
    QStringList ids = widgets.keys();
    ids.sort();
    for (const QString &widgetId : ids) {
        const auto &current = widgets.value(widgetId);
        // The plugin's id depends on where it was installed from ("local/...", "<author>/...").
        if (!current.value(QStringLiteral("type")).endsWith(QStringLiteral("/spun-widget:spun"))) {
            continue;
        }
        NoctaliaFrame frame;
        frame.type = current.value(QStringLiteral("type"));
        frame.output = current.value(QStringLiteral("output"));
        frame.cx = current.value(QStringLiteral("cx")).toDouble();
        frame.cy = current.value(QStringLiteral("cy")).toDouble();
        frame.width = current.value(QStringLiteral("box_width")).toDouble();
        frame.height = current.value(QStringLiteral("box_height")).toDouble();
        frame.placementWidth = current.value(QStringLiteral("placement_width")).toDouble();
        frame.placementHeight = current.value(QStringLiteral("placement_height")).toDouble();
        frame.settings = settings.value(widgetId);
        if (frame.width > 0 && frame.height > 0) {
            return frame;
        }
    }
    return std::nullopt;
}

std::optional<NoctaliaFrame> noctaliaFrame() {
    QFile file(noctaliaSettingsPath());
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return std::nullopt;
    }
    return parseNoctaliaSettings(QString::fromUtf8(file.readAll()));
}
