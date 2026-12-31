#include "desktop.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRect>
#include <QRegularExpression>
#include <QCoreApplication>
#include <QUuid>
#include <algorithm>
#include <utility>

namespace {
const auto cleanup = QStringLiteral(R"(
    if hexpert_shortcuts then
        for _, key in ipairs(hexpert_shortcuts) do key:remove() end
        hexpert_shortcuts = nil
    end
)");

QByteArray control(const QStringList &args, int timeout = 1500) {
    QProcess process;
    process.start("hyprctl", args);
    if (!process.waitForFinished(timeout)) {
        process.kill();
        process.waitForFinished(250);
        return {};
    }
    return process.exitCode() ? QByteArray{} : process.readAllStandardOutput().trimmed();
}

bool apply(const QString &script) {
    return control({"eval", script}) == "ok";
}

bool windowRules(bool hide) {
    return apply(QStringLiteral(R"(
        if not hexpert_panel then
            if hexpert_overlay then hexpert_overlay:set_enabled(false) end
            if hexpert_settings then hexpert_settings:set_enabled(false) end
            hexpert_panel = hl.layer_rule({name="hexpert-panel", match={namespace="^hexpert(-cursor)?$"},
                no_anim=true, animation="none"})
            hexpert_dialog = hl.window_rule({name="hexpert-dialog", match={class="^hexpert$"},
                float=true, center=true})
            hexpert_hide_panel = hl.layer_rule({name="hexpert-hide-panel",
                match={namespace="^hexpert(-cursor)?$"}, no_screen_share=true})
            hexpert_hide_dialog = hl.window_rule({name="hexpert-hide-dialog",
                match={class="^hexpert$"}, no_screen_share=true})
        end
        if not hexpert_ink then
            hexpert_ink = hl.layer_rule({name="hexpert-ink", match={namespace="^hexpert-ink$"}, no_anim=true, animation="none"})
            hexpert_hide_ink = hl.layer_rule({name="hexpert-hide-ink", match={namespace="^hexpert-ink$"}, no_screen_share=true})
        end
        if not hexpert_blur_panel then
            hexpert_blur_panel = hl.layer_rule({name="hexpert-blur-panel",
                match={namespace="^hexpert$"}, blur=true, blur_popups=true, ignore_alpha=0.3})
            hexpert_dialog_opacity = hl.window_rule({name="hexpert-dialog-opacity",
                match={class="^hexpert$"}, opacity="1.0 override 1.0 override"})
        end
        if not hexpert_picker then
            local chooser = {class="^(folio-chooser|monodrive-chooser|xdg-desktop-portal-gtk)$", title="^Hexpert — .+$"}
            hexpert_picker = hl.window_rule({name="hexpert-picker", match=chooser, float=true, center=true})
            hexpert_hide_picker = hl.window_rule({name="hexpert-hide-picker", match=chooser, no_screen_share=true})
        end
        hexpert_hide_picker:set_enabled(%1)
        hexpert_hide_panel:set_enabled(%1)
        hexpert_hide_ink:set_enabled(%1)
        hexpert_hide_dialog:set_enabled(%1)
    )").arg(hide ? "true" : "false"));
}

struct Modifier { const char *id; const char *label; const char *hypr; int mask; Qt::KeyboardModifier flag; };
constexpr Modifier modifiers[] = {
    {"control", "Ctrl", "CTRL", 4, Qt::ControlModifier}, {"option", "Alt", "ALT", 8, Qt::AltModifier},
    {"shift", "Shift", "SHIFT", 1, Qt::ShiftModifier}, {"command", "Super", "SUPER", 64, Qt::MetaModifier},
};

struct KeySpec { const char *name; const char *keysym; int qtKey; quint32 scanCode; int ownMask; };
constexpr KeySpec specialKeys[] = {
    {"Space", "space", Qt::Key_Space, 0, 0},
    {"Left", "Left", Qt::Key_Left, 0, 0}, {"Right", "Right", Qt::Key_Right, 0, 0},
    {"Up", "Up", Qt::Key_Up, 0, 0}, {"Down", "Down", Qt::Key_Down, 0, 0},
    {"Home", "Home", Qt::Key_Home, 0, 0}, {"End", "End", Qt::Key_End, 0, 0},
    {"Page Up", "Page_Up", Qt::Key_PageUp, 0, 0}, {"Page Down", "Page_Down", Qt::Key_PageDown, 0, 0},
    {"Return", "Return", Qt::Key_Return, 0, 0}, {"Tab", "Tab", Qt::Key_Tab, 0, 0},
    {"Backspace", "BackSpace", Qt::Key_Backspace, 0, 0}, {"Delete", "Delete", Qt::Key_Delete, 0, 0},
    {"Insert", "Insert", Qt::Key_Insert, 0, 0},
    {"-", "minus", Qt::Key_Minus, 0, 0}, {"=", "equal", Qt::Key_Equal, 0, 0},
    {"[", "bracketleft", Qt::Key_BracketLeft, 0, 0}, {"]", "bracketright", Qt::Key_BracketRight, 0, 0},
    {"\\", "backslash", Qt::Key_Backslash, 0, 0}, {";", "semicolon", Qt::Key_Semicolon, 0, 0},
    {"'", "apostrophe", Qt::Key_Apostrophe, 0, 0}, {"`", "grave", Qt::Key_QuoteLeft, 0, 0},
    {",", "comma", Qt::Key_Comma, 0, 0}, {".", "period", Qt::Key_Period, 0, 0}, {"/", "slash", Qt::Key_Slash, 0, 0},
    {"Right Ctrl", "Control_R", Qt::Key_Control, 105, 4}, {"Right Alt", "Alt_R", Qt::Key_Alt, 108, 8},
    {"Right Super", "Super_R", Qt::Key_Meta, 134, 64}, {"Right Shift", "Shift_R", Qt::Key_Shift, 62, 1},
};

struct ResolvedKey { QStringList keysyms; bool functionKey = false; int ownMask = 0; };

std::optional<ResolvedKey> resolveKey(const QString &key) {
    if (key.size() == 1 && ((key[0] >= 'A' && key[0] <= 'Z') || (key[0] >= '0' && key[0] <= '9')))
        return ResolvedKey{{key}, false, 0};
    if (key.startsWith('F') && key.size() >= 2 && key.size() <= 3) {
        bool ok = false;
        const int n = key.mid(1).toInt(&ok);
        if (ok && n >= 1 && n <= 20 && QString::number(n) == key.mid(1))
            return ResolvedKey{{key}, true, 0};
    }
    for (const auto &spec : specialKeys)
        if (key == QLatin1String(spec.name)) {
            QStringList syms{QString::fromLatin1(spec.keysym)};
            if (spec.qtKey == Qt::Key_Alt)
                syms.append(QStringLiteral("ISO_Level3_Shift"));
            return ResolvedKey{syms, false, spec.ownMask};
        }
    return std::nullopt;
}

QString keyFromQt(int key, quint32 scanCode) {
    if ((key >= Qt::Key_A && key <= Qt::Key_Z) || (key >= Qt::Key_0 && key <= Qt::Key_9))
        return QString(QChar(key));
    if (key >= Qt::Key_F1 && key <= Qt::Key_F20)
        return "F" + QString::number(key - Qt::Key_F1 + 1);
    if (key == Qt::Key_Backtab) key = Qt::Key_Tab;
    if (key == Qt::Key_AltGr) return QStringLiteral("Right Alt");
    if (key == Qt::Key_Super_R) return QStringLiteral("Right Super");
    for (const auto &spec : specialKeys)
        if (spec.qtKey == key && (!spec.ownMask || spec.scanCode == scanCode))
            return QString::fromLatin1(spec.name);
    return {};
}

bool parseModifiers(const QJsonValue &value, int &mask, QStringList *labels = nullptr, QStringList *hypr = nullptr) {
    if (!value.isArray())
        return false;
    int seen = 0;
    for (const auto &entry : value.toArray()) {
        const auto *it = std::find_if(std::begin(modifiers), std::end(modifiers),
            [&](const Modifier &m) { return entry.isString() && entry.toString() == QLatin1String(m.id); });
        if (it == std::end(modifiers) || (seen & it->mask))
            return false;
        seen |= it->mask;
    }
    mask = seen;
    for (const auto &m : modifiers)
        if (seen & m.mask) {
            if (labels) labels->append(QString::fromLatin1(m.label));
            if (hypr) hypr->append(QString::fromLatin1(m.hypr));
        }
    return true;
}

QString label(const QJsonValue &shortcut) {
    int flags = 0;
    QStringList parts;
    parseModifiers(shortcut["modifiers"], flags, &parts);
    parts.append(shortcut["key"].toString());
    return parts.join(" + ");
}

}

bool Desktop::protectedWindow(const QJsonObject &window) {
    const auto name = (window["class"].toString() + " " + window["initialClass"].toString()
        + " " + window["title"].toString()).toLower();
    for (const auto *blocked : {"password", "passwort", "passphrase", "passkey", "bitwarden", "keepass", "keychain",
            "keyring", "proton pass", "protonpass", "polkit", "pinentry", "sudo", "authentication", "seahorse", "enpass",
            "dashlane", "1password", "securityagent", "scripteditor", "com.trycua.driver",
            "authenticator", "keypass", "kwallet", "keepassxc", "gcr-prompter", "gpg-agent", "proton-pass"})
        if (name.contains(blocked))
            return true;
    const auto app = window["class"].toString() + ' ' + window["initialClass"].toString();
    return app.contains("hexpert", Qt::CaseInsensitive) || window["pid"].toInteger() == QCoreApplication::applicationPid();
}

std::optional<QPointF> Desktop::dropPoint() {
    const auto cursor = QJsonDocument::fromJson(control({"-j", "cursorpos"}, 150)).object();
    if (!cursor["x"].isDouble() || !cursor["y"].isDouble())
        return std::nullopt;
    return QPointF(cursor["x"].toDouble(), cursor["y"].toDouble());
}

int Desktop::workspace(const QString &screen) {
    const auto monitors = QJsonDocument::fromJson(control({"-j", "monitors"}, 300)).array();
    for (const QJsonValue monitor : monitors) {
        if (monitor["name"] != screen && monitors.size() != 1)
            continue;
        const auto special = monitor["specialWorkspace"]["id"].toInt();
        return special ? special : monitor["activeWorkspace"]["id"].toInt();
    }
    return 0;
}

bool Desktop::onScreen(const QJsonObject &window) {
    const auto workspace = window["workspace"]["name"].toString();
    const auto monitors = QJsonDocument::fromJson(control({"-j", "monitors"}, 300)).array();
    return std::any_of(monitors.begin(), monitors.end(), [workspace](const QJsonValue &monitor) {
        return !workspace.isEmpty() && (monitor["activeWorkspace"]["name"] == workspace || monitor["specialWorkspace"]["name"] == workspace);
    });
}

bool Desktop::isOpen(const QJsonObject &window) {
    const auto clients = QJsonDocument::fromJson(control({"-j", "clients"}, 300)).array();
    return std::any_of(clients.begin(), clients.end(), [&window](const QJsonValue &other) {
        return other["address"] == window["address"] && other["pid"] == window["pid"] && other["class"] == window["class"];
    });
}

QMargins Desktop::reserved(const QString &screen) {
    const auto monitors = QJsonDocument::fromJson(control({"-j", "monitors"}, 300)).array();
    for (const QJsonValue monitor : monitors) {
        const auto margins = monitor["reserved"].toArray();
        if ((monitor["name"] == screen || monitors.size() == 1) && margins.size() == 4)
            return {margins[0].toInt(), margins[1].toInt(), margins[2].toInt(), margins[3].toInt()};
    }
    return {};
}

QList<QJsonObject> Desktop::windows() {
    QList<QJsonObject> result;
    if (qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"))
        return result;
    const auto clients = QJsonDocument::fromJson(control({"-j", "clients"}, 300)).array();
    static const QRegularExpression valid(R"(\A0x[0-9a-fA-F]+\z)");
    for (const QJsonValue value : clients) {
        const auto window = value.toObject();
        if (window["mapped"].toBool() && window["pid"].toInteger() > 1
            && valid.match(window["address"].toString()).hasMatch() && !protectedWindow(window))
            result.append(window);
    }
    return result;
}

QByteArray Desktop::query(const QStringList &args) {
    return control(args, 600);
}

namespace {
QImage tiny(const QImage &image) {
    return image.scaled(6, 6, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
}

// Layers report their full size even where they are see-through, so what is on the screen there settles it.
bool looksLike(const QPoint &at, const QImage &picture) {
    QProcess grim;
    grim.start("grim", {"-t", "ppm", "-g", QString("%1,%2 %3x%3").arg(at.x() - Desktop::patch / 2).arg(at.y() - Desktop::patch / 2)
                                              .arg(Desktop::patch), "-"});
    if (picture.isNull() || !grim.waitForFinished(1000) || grim.exitCode())
        return false;
    const auto screen = QImage::fromData(grim.readAllStandardOutput());
    if (screen.isNull())
        return false;
    const auto a = tiny(screen), b = tiny(picture);
    int difference = 0;
    for (int y = 0; y < a.height(); ++y)
        for (int x = 0; x < a.width(); ++x) {
            const auto p = a.pixel(x, y), q = b.pixel(x, y);
            difference += qAbs(qRed(p) - qRed(q)) + qAbs(qGreen(p) - qGreen(q)) + qAbs(qBlue(p) - qBlue(q));
        }
    return difference / (a.width() * a.height() * 3) < 24;
}
}

bool Desktop::covered(const QJsonObject &window, const QPoint &at, const QImage &picture) {
    const auto holds = [&at](const QJsonArray &position, const QJsonArray &size) {
        return QRect(position[0].toInt(), position[1].toInt(), size[0].toInt(), size[1].toInt()).contains(at);
    };
    const auto screens = QJsonDocument::fromJson(control({"-j", "layers"}, 300)).object();
    for (const QJsonValue screen : screens)
        for (const auto *level : {"2", "3"})
            for (const QJsonValue layer : screen["levels"][level].toArray())
                if (layer["namespace"] != "hexpert-cursor" && holds({layer["x"], layer["y"]}, {layer["w"], layer["h"]})
                    && (layer["namespace"] == "hexpert" || !looksLike(at, picture)))
                    return true;
    for (const auto &other : windows())
        if (other["address"] != window["address"] && other["workspace"]["id"] == window["workspace"]["id"]
            && !other["hidden"].toBool() && other["floating"].toBool()
            && (!window["floating"].toBool() || other["pinned"].toBool())
            && holds(other["at"].toArray(), other["size"].toArray()))
            return true;
    return false;
}

bool Desktop::activate(const QJsonObject &window, bool close) {
    for (const auto &current : windows()) {
        if (window["address"] != current["address"] || window["pid"] != current["pid"] || window["class"] != current["class"])
            continue;
        if (close && window["title"] != current["title"])
            return false;
        const auto operation = close ? "hl.dsp.window.close" : "hl.dsp.focus";
        return apply(QStringLiteral("local w=hl.get_window('address:%1'); assert(w and w.pid==%2); hl.dispatch(%3({window=w}))")
            .arg(current["address"].toString()).arg(current["pid"].toInteger()).arg(operation));
    }
    return false;
}

Desktop::Desktop(Settings &settings) : m_settings(settings) {
    m_prefix = "hexpert-" + QUuid::createUuid().toString(QUuid::Id128) + ':';
    connect(&m_settings, &Settings::changed, this, [this] {
        if (m_active && !configure())
            emit failed();
        emit changed();
    });
}

Desktop::~Desktop() {
    if (m_bound)
        apply(cleanup);
}

QJsonObject Desktop::shortcuts() {
    const auto key = [](const QString &name) {
        return QJsonObject{{"key", name}, {"modifiers", QJsonArray{"control", "option"}}};
    };
    return {{"talkKey", key("D")}, {"dictationKey", key("V")}, {"overlayKey", key("O")},
            {"recordKey", key("R")}, {"suggestKey", key("Space")}, {"annotationKey", key("A")}};
}

QJsonObject Desktop::shortcuts(const Settings &settings) {
    auto keys = shortcuts();
    for (const auto &key : keys.keys())
        if (settings.data().contains(key))
            keys.insert(key, settings.data()[key]);
    // It came after the others, so someone may already use it for one of them.
    for (const auto *spare : {"N", "M", "J", "K", "L", "B"}) {
        if (settings.data().contains("annotationKey") || uniqueShortcuts(keys))
            break;
        keys.insert("annotationKey", QJsonObject{{"key", spare}, {"modifiers", QJsonArray{"control", "option"}}});
    }
    return keys;
}

bool Desktop::validShortcut(const QJsonValue &value) {
    if (!value.isObject() || value.toObject().size() != 2 || !value["key"].isString())
        return false;
    const auto resolved = resolveKey(value["key"].toString());
    int mask = 0;
    if (!resolved || !parseModifiers(value["modifiers"], mask))
        return false;
    return resolved->ownMask ? mask == 0 : ((mask & ~1) || resolved->functionKey);
}

bool Desktop::uniqueShortcuts(const QJsonObject &keys) {
    QSet<QString> used;
    for (const auto &key : shortcuts().keys()) {
        const auto shortcut = keys.value(key);
        if (!validShortcut(shortcut) || used.contains(label(shortcut)))
            return false;
        used.insert(label(shortcut));
    }
    return true;
}

QVariantMap Desktop::labels() const {
    const auto keys = shortcuts(m_settings);
    QVariantMap map;
    for (auto it = keys.begin(); it != keys.end(); ++it)
        map.insert(it.key(), validShortcut(it.value()) ? label(it.value()) : tr("Unavailable"));
    return map;
}

bool Desktop::assign(const QString &action, int key, int flags, quint32 scanCode) {
    if (!shortcuts().contains(action))
        return false;
    QJsonArray mods;
    for (const auto &modifier : modifiers)
        if (flags & modifier.flag)
            mods.append(modifier.id);
    const QJsonObject shortcut{{"key", keyFromQt(key, scanCode)}, {"modifiers", mods}};
    auto keys = shortcuts(m_settings);
    keys.insert(action, shortcut);
    return uniqueShortcuts(keys) && m_settings.save({{action, shortcut}});
}

void Desktop::restore() {
    m_settings.save(shortcuts());
}

void Desktop::refreshPrivacy() {
    if (!m_active)
        return;
    const auto plugins = QJsonDocument::fromJson(control({"-j", "plugin", "list"}, 400)).array();
    bool exclusion = false;
    for (const auto plugin : plugins) {
        const auto name = plugin.toObject()["name"].toString();
        exclusion |= name == "hexpert-privacy";
    }
    if (exclusion != m_captureExclusion) {
        m_captureExclusion = exclusion;
        emit changed();
    }
}

void Desktop::setInterruptible(bool active) {
    if (m_interruptible == active)
        return;
    m_interruptible = active;
    m_escape.invalidate();
    if (m_active && !configure())
        emit failed();
}

void Desktop::setAnnotating(bool active) {
    if (std::exchange(m_annotating, active) != active && m_active && !configure())
        emit failed();
}

bool Desktop::configure(bool force) {
    const bool hide = m_settings.hideFromSharing();
    if ((force || !m_active || hide != m_hide) && !windowRules(hide))
        return false;
    m_hide = hide;
    auto keys = m_settings.data().value("shortcutsEnabled").toBool() ? shortcuts(m_settings) : QJsonObject{};
    if (!m_settings.meetingsEnabled()) {
        keys.remove("recordKey");
        keys.remove("suggestKey");
    }
    if (!m_settings.data()["annotations"].toBool())
        keys.remove("annotationKey");
    if (!keys.isEmpty() || m_interruptible || m_settings.section("computerUse")["enabled"].toBool())
        keys.insert("hold", m_settings.data().value("talkMode") == "hold");
    if (m_annotating)
        keys.insert("annotating", true);
    if (force || !m_active || keys != m_keys) {
        m_keys = keys;
        applyShortcuts(keys);
        emit changed();
    }
    const bool probePlugins = !m_active || force;
    m_active = true;
    if (probePlugins)
        refreshPrivacy();
    return true;
}

void Desktop::applyShortcuts(const QJsonObject &keys) {
    m_actions.clear();
    m_problem.clear();
    if (!apply(cleanup)) {
        m_problem = tr("Could not update Hyprland shortcuts.");
        return;
    }
    m_bound = false;
    if (keys.isEmpty())
        return;
    const auto shortcuts = QJsonDocument::fromJson(control({"-j", "binds"}));
    if (!shortcuts.isArray()) {
        m_problem = tr("Could not update Hyprland shortcuts.");
        return;
    }
    QString code = QStringLiteral(R"(
        hexpert_shortcuts = {}
        local held = {}
        local function shortcut(action)
            local releaseOf = action:match('^(.+):up$')
            local event = hl.dsp.event('%1' .. action)
            return function()
                if releaseOf and not held[releaseOf] then return end
                held[releaseOf or action] = not releaseOf
                hl.dispatch(event)
            end
        end
    )").arg(m_prefix);
    auto bind = [&](const QString &keys, const QString &action, const QString &options) {
        m_actions.insert(action);
        code += QStringLiteral("table.insert(hexpert_shortcuts, hl.bind('%1', shortcut('%2'),"
            " {description='Hexpert %2',%3}))\n").arg(keys, action, options);
    };
    QSet<QString> used;
    QStringList unavailable;
    auto occupiedByDesktop = [&](const QString &sym, int expectedMask, int ownMask) {
        for (const QJsonValue current : shortcuts.array()) {
            if (current["key"].toString().section(" + ", -1).compare(sym, Qt::CaseInsensitive) != 0)
                continue;
            const int currentMask = current["modmask"].toInt();
            if (ownMask ? (currentMask == 0 || currentMask == ownMask
                    || (sym == "ISO_Level3_Shift" && currentMask == 128) || current["ignore_mods"].toBool())
                : currentMask == expectedMask)
                return true;
        }
        return false;
    };
    for (auto it = keys.constBegin(); it != keys.constEnd(); ++it) {
        if (it.key() == "hold" || it.key() == "annotating")
            continue;
        if (!validShortcut(it.value())) {
            unavailable.append(it.key());
            continue;
        }
        int mask = 0;
        QStringList hyprMods;
        const auto shortcut = it.value().toObject();
        parseModifiers(shortcut["modifiers"], mask, nullptr, &hyprMods);
        const auto name = label(shortcut);
        const auto resolved = resolveKey(shortcut["key"].toString());
        bool occupied = used.contains(name);
        for (const auto &sym : resolved->keysyms)
            occupied = occupied || occupiedByDesktop(sym, mask, resolved->ownMask);
        if (occupied) {
            unavailable.append(name);
            continue;
        }
        used.insert(name);
        const bool holdAction = keys["hold"].toBool() && (it.key() == "talkKey" || it.key() == "dictationKey");
        for (const auto &sym : resolved->keysyms) {
            const auto spec = (hyprMods + QStringList{sym}).join(" + ");
            bind(spec, it.key(), resolved->ownMask
                ? (holdAction ? "ignore_mods=true,non_consuming=true,long_press=true"
                              : "release=true,ignore_mods=true,non_consuming=true")
                : "");
            if (holdAction)
                bind(spec, it.key() + ":up", "release=true,ignore_mods=true,non_consuming=true,transparent=true");
        }
    }
    bind("Escape", "escape", "non_consuming=true,transparent=true");
    if (keys["annotating"].toBool()) {
        bind("mouse:272", "annotationClick", "non_consuming=true,transparent=true");
        bind("ALT + mouse:272", "annotationDraw", "");
        bind("ALT + mouse:272", "annotationDraw:up", "release=true,ignore_mods=true,transparent=true");
    }
    m_bound = true;
    if (!apply(code)) {
        apply(cleanup);
        m_actions.clear();
        m_problem = tr("Could not update Hyprland shortcuts.");
    } else if (!unavailable.isEmpty()) {
        m_problem = tr("Unavailable shortcuts: %1").arg(unavailable.join(", "));
    }
}

void Desktop::event(const QByteArray &name) {
    const auto text = QString::fromUtf8(name);
    if (!text.startsWith(m_prefix))
        return;
    const auto action = text.mid(m_prefix.size());
    if (!m_actions.contains(action))
        return;
    if (action == "escape") {
        if (!m_escape.isValid() || m_escape.elapsed() > 650) {
            m_escape.start();
            return;
        }
        m_escape.invalidate();
    }
    emit activated(action.section(':', 0, 0), action.endsWith(":up"));
}
