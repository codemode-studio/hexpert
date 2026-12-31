#include <toml++/toml.hpp>
#include "theme.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>
#include <optional>

namespace {

constexpr int kMaxCompositorOutputBytes = 64 * 1024;
constexpr float kDefaultPanelBlurAlpha = 0.88f;

const QHash<QString, QColor> &fallbackColors() {
    static const QHash<QString, QColor> colors{
        {"accent", QColor("#FFD60A")},  {"background", QColor("#0e0e10")}, {"foreground", QColor("#e6e6e9")},
    };
    return colors;
}

const QList<QStringList> &aliases() {
    static const QList<QStringList> aliases{
        {"background", "bg", "color0"}, {"foreground", "fg", "color7"},
    };
    return aliases;
}

toml::table readShell(const QString &path) {
    if (!QFileInfo::exists(path))
        return {};
    try {
        return toml::parse_file(path.toStdString());
    } catch (const toml::parse_error &) {
        return {};
    }
}

double luminance(const QColor &c) {
    auto linear = [](double v) { return v <= .04045 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4); };
    return .2126 * linear(c.redF()) + .7152 * linear(c.greenF()) + .0722 * linear(c.blueF());
}

QColor readable(const QColor &ink, const QColor &text, const QColor &background) {
    const double behind = luminance(background);
    for (float share = 0; share < 1; share += .1f) {
        const QColor mixed = QColor::fromRgbF(ink.redF() + (text.redF() - ink.redF()) * share,
            ink.greenF() + (text.greenF() - ink.greenF()) * share, ink.blueF() + (text.blueF() - ink.blueF()) * share);
        const double front = luminance(mixed);
        if ((std::max(front, behind) + .05) / (std::min(front, behind) + .05) >= 4.5)
            return mixed;
    }
    return text;
}

}

Theme::Theme()
    : m_directory(QDir::homePath() + "/.local/state/omarchy/current") {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(80);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_debounce.start(); });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, &Theme::reload);

    const bool hyprland = !qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE");
    if (hyprland)
        m_hyprctl = QStandardPaths::findExecutable("hyprctl");
    m_compositorTimeout.setSingleShot(true);
    m_compositorTimeout.setInterval(500);
    connect(&m_compositorTimeout, &QTimer::timeout, &m_compositorProcess, &QProcess::kill);
    connect(&m_compositorProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        m_compositorTimeout.stop();
        if (error == QProcess::FailedToStart)
            m_compositorAgain = false;
    });
    connect(&m_compositorProcess, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        m_compositorTimeout.stop();
        const auto output = m_compositorProcess.readAllStandardOutput();
        if (code == 0 && status == QProcess::NormalExit) {
            int nextRadius = m_radius;
            bool nextBlur = m_blur;
            if (output.size() <= kMaxCompositorOutputBytes) {
                for (const auto &line : output.split('\n')) {
                    const auto option = QJsonDocument::fromJson(line).object();
                    if (option["option"] == "decoration:rounding")
                        nextRadius = std::max(0, option["int"].toInt(m_radius));
                    if (option["option"] == "decoration:blur:enabled")
                        nextBlur = option["bool"].toBool(option["int"].toInt() == 1);
                }
            }
            if (nextRadius != m_radius || nextBlur != m_blur) {
                m_radius = nextRadius;
                m_blur = nextBlur;
                emit changed();
            }
        }
        if (m_compositorAgain) {
            m_compositorAgain = false;
            refreshCompositor();
        }
    });

    const QString events = hyprland ? qEnvironmentVariable("XDG_RUNTIME_DIR") + "/hypr/"
                                    + qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE") + "/.socket2.sock"
                                    : QString();
    connect(&m_events, &QLocalSocket::readyRead, this, [this] {
        while (m_events.canReadLine()) {
            const auto event = m_events.readLine().trimmed();
            if (event.startsWith("configreloaded>>")) {
                emit compositorReloaded();
                emit workAreaChanged();
                refreshCompositor();
            } else if ((event.startsWith("openlayer>>") || event.startsWith("closelayer>>"))
                && !event.endsWith(">>hexpert") && !event.endsWith(">>hexpert-ink")) {
                emit workAreaChanged();
            } else if (event.startsWith("activewindowv2>>"))
                emit activeWindowChanged();
            else if (event.startsWith("workspacev2>>") || event.startsWith("activespecialv2>>")
                     || event.startsWith("moveworkspacev2>>"))
                emit workspaceChanged();
            else if (event.startsWith("custom>>"))
                emit customEvent(event.mid(8));
        }
    });
    connect(&m_events, &QLocalSocket::connected, this, [this] {
        m_reconnect.setInterval(1000);
        refreshCompositor();
    });
    m_reconnect.setSingleShot(true);
    m_reconnect.setInterval(1000);
    connect(&m_events, &QLocalSocket::disconnected, &m_reconnect, qOverload<>(&QTimer::start));
    connect(&m_events, &QLocalSocket::errorOccurred, &m_reconnect, qOverload<>(&QTimer::start));
    connect(&m_reconnect, &QTimer::timeout, this, [this, events] {
        m_reconnect.setInterval(std::min(m_reconnect.interval() * 2, 60000));
        m_events.abort();
        m_events.connectToServer(events, QIODevice::ReadOnly);
    });
    if (!events.isEmpty())
        m_events.connectToServer(events, QIODevice::ReadOnly);
    refreshCompositor();
    reload();
}

Theme::~Theme() {
    m_events.disconnect();
    m_compositorProcess.disconnect();
    if (m_compositorProcess.state() != QProcess::NotRunning) {
        m_compositorProcess.kill();
        m_compositorProcess.waitForFinished(1000);
    }
}

void Theme::refreshCompositor() {
    if (m_hyprctl.isEmpty())
        return;
    if (m_compositorProcess.state() != QProcess::NotRunning) {
        m_compositorAgain = true;
        return;
    }
    m_compositorProcess.start(m_hyprctl, {
        QStringLiteral("-j"),
        QStringLiteral("--batch"),
        QStringLiteral("getoption decoration:rounding ; getoption decoration:blur:enabled")
    });
    m_compositorTimeout.start();
}

Theme::Palette Theme::readThemeColors(const QString &path) {
    Palette palette;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return palette;
    static const QRegularExpression entry(R"re(^\s*([a-z0-9_]+)\s*=\s*(["']?)(#[0-9a-fA-F]{6}|light|dark)\2\s*(#.*)?$)re");
    QHash<QString, QString> modes;
    while (!file.atEnd()) {
        const auto match = entry.match(QString::fromUtf8(file.readLine()).trimmed());
        if (!match.hasMatch())
            continue;
        const QString key = match.captured(1), value = match.captured(3);
        if (value.startsWith('#'))
            palette.colors.insert(key, QColor(value));
        else
            modes.insert(key, value);
    }
    for (const QStringList &names : aliases())
        for (const QString &name : names.mid(1))
            if (!palette.colors.contains(names.first()) && palette.colors.contains(name))
                palette.colors.insert(names.first(), palette.colors.value(name));

    QString mode = modes.value("mode", modes.value("theme_type"));
    if (mode.isEmpty() && QFileInfo::exists(QFileInfo(path).absolutePath() + "/light.mode"))
        mode = "light";
    if (mode.isEmpty() && palette.colors.contains("background")) {
        const QColor background = palette.colors.value("background");
        mode = background.red() + background.green() + background.blue() > 382 ? "light" : "dark";
    }
    palette.light = mode == "light";
    return palette;
}

QColor Theme::color(const QString &key) const {
    if (const auto it = m_colors.constFind(key); it != m_colors.constEnd())
        return *it;
    return fallbackColors().value(key, fallbackColors().value("foreground"));
}

QColor Theme::panelBackground() const {
    QColor result = background();
    if (!m_blur) {
        result.setAlphaF(1.f);
        return result;
    }
    if (!m_hasPopupAlpha)
        result.setAlphaF(kDefaultPanelBlurAlpha);
    return result;
}

QColor Theme::accentForeground() const {
    return luminance(accent()) > .179 ? QColor("black") : QColor("white");
}

void Theme::reload() {
    const auto paths = m_watcher.files() + m_watcher.directories();
    if (!paths.isEmpty())
        m_watcher.removePaths(paths);

    const auto theme = m_directory + "/theme";
    const auto config = QDir::homePath() + "/.config/omarchy";
    QStringList candidates{m_directory, theme, theme + "/colors.toml", theme + "/shell.toml", config, config + "/shell.toml"};
    for (const auto &directory : {m_directory, config}) {
        QString ancestor = QFileInfo(directory).absolutePath();
        while (!QFileInfo::exists(ancestor) && ancestor != "/")
            ancestor = QFileInfo(ancestor).absolutePath();
        candidates.append(ancestor);
    }
    candidates.removeDuplicates();
    for (const auto &path : candidates)
        if (QFileInfo::exists(path))
            m_watcher.addPath(path);

    auto palette = readThemeColors(theme + "/colors.toml");
    const auto defaults = readShell(theme + "/shell.toml");
    const auto overrides = readShell(config + "/shell.toml");
    auto setting = [&](std::string_view key) {
        const auto value = overrides.at_path(key);
        return value ? value : defaults.at_path(key);
    };
    auto finiteAlpha = [&](std::string_view key) -> std::optional<double> {
        for (const auto *table : {&overrides, &defaults}) {
            if (const auto value = table->at_path(key).value<double>(); value && std::isfinite(*value))
                return std::clamp(*value, 0., 1.);
        }
        return std::nullopt;
    };
    auto paint = [&](std::string_view key, QColor fallback, std::string_view opacity = "", double alpha = 1) {
        auto value = setting(key).value_or(std::string{});
        if (value == "hyprland.active-border" || value == "hyprland.active-border-foreground")
            value = setting(value).value_or(std::string{});
        QColor color(QString::fromStdString(value));
        if (!color.isValid())
            color = fallback;
        if (!opacity.empty())
            color.setAlphaF(static_cast<float>(finiteAlpha(opacity).value_or(alpha)));
        return color;
    };

    auto &colors = palette.colors;
    const QColor background = colors.value("background", fallbackColors().value("background"));
    const QColor text = paint("popups.text", colors.value("foreground", fallbackColors().value("foreground")));
    const QColor accent = colors.value("accent", fallbackColors().value("accent"));
    const auto popupAlpha = finiteAlpha("popups.background-alpha");
    colors["background"] = paint("popups.background", background, "popups.background-alpha");
    colors["foreground"] = text;
    colors["warning"] = readable(colors.value("orange", QColor("#e8954a")), text, colors["background"]);
    colors["border"] = paint("popups.border", accent, "popups.border-alpha");
    colors["field"] = paint("controls.normal-color", text, "controls.normal-fill-alpha", 0.12);
    colors["focus"] = paint("controls.focus-color", text, "controls.focus-fill-alpha", 0.12);
    colors["focusBorder"] = paint("controls.focus-border", text, "controls.focus-border-alpha", 0.);
    const int borderWidth = std::max(0, setting("popups.border-width").value_or(1));
    const int textSize = std::max(1, setting("font.body").value_or(setting("font.base-size").value_or(14)));
    const bool hasPopupAlpha = popupAlpha.has_value();
    if (colors != m_colors || palette.light != m_light || borderWidth != m_borderWidth
        || textSize != m_textSize || hasPopupAlpha != m_hasPopupAlpha) {
        m_colors = colors;
        m_light = palette.light;
        m_borderWidth = borderWidth;
        m_textSize = textSize;
        m_hasPopupAlpha = hasPopupAlpha;
        emit changed();
    }
}
