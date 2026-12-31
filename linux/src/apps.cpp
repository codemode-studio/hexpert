#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <algorithm>
#include <limits>
#include "apps.h"
#include "desktop.h"
#include "vocabulary.h"
#include "windowdriver.h"

namespace {

bool isGenericLauncherName(const QString &raw) {
    const auto base = raw.trimmed().toLower();
    if (base.isEmpty())
        return true;
    static const QSet<QString> blocked = {
        QStringLiteral("sh"), QStringLiteral("bash"), QStringLiteral("dash"), QStringLiteral("zsh"),
        QStringLiteral("fish"), QStringLiteral("ash"), QStringLiteral("ksh"), QStringLiteral("mksh"),
        QStringLiteral("csh"), QStringLiteral("tcsh"), QStringLiteral("nu"), QStringLiteral("nushell"),
        QStringLiteral("pwsh"), QStringLiteral("busybox"),
        QStringLiteral("env"), QStringLiteral("flatpak"), QStringLiteral("snap"), QStringLiteral("xdg-open"),
        QStringLiteral("gio"), QStringLiteral("gtk-launch"), QStringLiteral("kioclient"), QStringLiteral("kioclient5"),
        QStringLiteral("dex"), QStringLiteral("setsid"), QStringLiteral("nohup"), QStringLiteral("dbus-launch"),
        QStringLiteral("dbus-run-session"), QStringLiteral("uwsm"), QStringLiteral("uwsm-app"),
        QStringLiteral("hyprctl"), QStringLiteral("systemd-run"), QStringLiteral("firejail"),
        QStringLiteral("bwrap"), QStringLiteral("bubblewrap"), QStringLiteral("gamemoderun"),
        QStringLiteral("prime-run"), QStringLiteral("mangohud"), QStringLiteral("distrobox"),
        QStringLiteral("distrobox-enter"), QStringLiteral("toolbox"), QStringLiteral("podman"),
        QStringLiteral("docker"), QStringLiteral("appimage-run"), QStringLiteral("run-parts"),
        QStringLiteral("xargs"), QStringLiteral("exec"), QStringLiteral("timeout"), QStringLiteral("nice"),
        QStringLiteral("ionice"), QStringLiteral("chrt"), QStringLiteral("taskset"),
        QStringLiteral("sudo"), QStringLiteral("doas"), QStringLiteral("pkexec"), QStringLiteral("su"),
        QStringLiteral("ssh"), QStringLiteral("mosh"), QStringLiteral("tmux"), QStringLiteral("screen"),
        QStringLiteral("wine"), QStringLiteral("wine64"), QStringLiteral("proton"), QStringLiteral("steam-runtime"),
        QStringLiteral("python"), QStringLiteral("pypy"), QStringLiteral("node"), QStringLiteral("nodejs"),
        QStringLiteral("bun"), QStringLiteral("deno"), QStringLiteral("ruby"), QStringLiteral("perl"),
        QStringLiteral("php"), QStringLiteral("java"), QStringLiteral("javaw"), QStringLiteral("dotnet"),
        QStringLiteral("mono"), QStringLiteral("lua"), QStringLiteral("luajit"), QStringLiteral("tclsh"),
        QStringLiteral("wish"), QStringLiteral("guile"), QStringLiteral("rscript"), QStringLiteral("electron"),
        QStringLiteral("nw"), QStringLiteral("qml"), QStringLiteral("qml6"), QStringLiteral("qmlscene"),
        QStringLiteral("gjs"), QStringLiteral("cjs"), QStringLiteral("seed"), QStringLiteral("love"),
        QStringLiteral("godot"), QStringLiteral("awk"), QStringLiteral("gawk"), QStringLiteral("mawk"),
    };
    if (blocked.contains(base))
        return true;
    static const QRegularExpression versioned(
        QStringLiteral(R"(\A(?:python|pypy|node|nodejs|ruby|perl|php|java|javaw|lua|luajit|electron|qml|gjs|dotnet|godot|bash|zsh|fish)[0-9][0-9._-]*\z)"));
    return versioned.match(base).hasMatch();
}

bool isDangerousEnvAssignment(const QString &token) {
    const auto eq = token.indexOf(QLatin1Char('='));
    if (eq <= 0)
        return true;
    const auto name = token.left(eq);
    if (name.startsWith(QStringLiteral("LD_")))
        return true;
    static const QSet<QString> blocked = {
        QStringLiteral("PATH"), QStringLiteral("IFS"), QStringLiteral("ENV"), QStringLiteral("BASH_ENV"),
        QStringLiteral("GCONV_PATH"), QStringLiteral("HOSTALIASES"), QStringLiteral("LOCPATH"),
        QStringLiteral("GIO_EXTRA_MODULES"), QStringLiteral("GTK_MODULES"), QStringLiteral("GTK3_MODULES"),
        QStringLiteral("QT_PLUGIN_PATH"), QStringLiteral("QML_IMPORT_PATH"), QStringLiteral("QML2_IMPORT_PATH"),
        QStringLiteral("PYTHONPATH"), QStringLiteral("PYTHONSTARTUP"), QStringLiteral("NODE_OPTIONS"),
        QStringLiteral("PERL5OPT"), QStringLiteral("RUBYOPT"),
    };
    return blocked.contains(name);
}

enum class Launcher { Unsupported, Program, Wrapper };

// A script or an AppImage starts a program somewhere else, so the running program's path can't be known from it.
Launcher launcherKind(const QString &canonicalPath) {
    QFile file(canonicalPath);
    if (!file.open(QIODevice::ReadOnly))
        return Launcher::Unsupported;
    const auto head = file.read(11);
    if (head.startsWith("#!") || (head.startsWith("\x7f" "ELF") && head.mid(8, 2) == "AI"))
        return Launcher::Wrapper;
    return head.startsWith("\x7f" "ELF") ? Launcher::Program : Launcher::Unsupported;
}

bool hasCategory(GDesktopAppInfo *dapp, QLatin1String expected) {
    const auto *raw = g_desktop_app_info_get_categories(dapp);
    if (!raw)
        return false;
    const auto parts = QString::fromUtf8(raw).split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const auto &cat : parts) {
        if (cat.trimmed().compare(expected, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

bool supportsHttpSchemes(GAppInfo *app) {
    const char **types = g_app_info_get_supported_types(app);
    if (!types)
        return false;
    bool hasHttp = false;
    bool hasHttps = false;
    for (const char **it = types; *it; ++it) {
        const auto mime = QString::fromUtf8(*it).trimmed();
        if (mime.compare(QStringLiteral("x-scheme-handler/http"), Qt::CaseInsensitive) == 0)
            hasHttp = true;
        else if (mime.compare(QStringLiteral("x-scheme-handler/https"), Qt::CaseInsensitive) == 0)
            hasHttps = true;
    }
    return hasHttp && hasHttps;
}

bool execArgsSupportUris(gchar **argv, int startIdx, int argc) {
    for (int i = startIdx + 1; i < argc; ++i) {
        const auto token = QString::fromUtf8(argv[i]);
        for (qsizetype pos = 0; pos + 1 < token.size(); ++pos) {
            if (token.at(pos) != QLatin1Char('%'))
                continue;
            const auto next = token.at(pos + 1);
            if (next == QLatin1Char('u') || next == QLatin1Char('U'))
                return true;
            ++pos;
        }
    }
    return false;
}

bool resolveDesktopExec(GDesktopAppInfo *dapp, QString &executable, QString &rawExecOut, bool &uriCapable, bool &wrapper) {
    executable.clear();
    rawExecOut.clear();
    uriCapable = false;
    if (!dapp)
        return false;
    std::unique_ptr<char, decltype(&g_free)> rawExec(g_desktop_app_info_get_string(dapp, "Exec"), g_free);
    if (!rawExec || !*rawExec)
        return false;

    gint argc = 0;
    gchar **argv = nullptr;
    if (!g_shell_parse_argv(rawExec.get(), &argc, &argv, nullptr) || !argv)
        return false;
    std::unique_ptr<gchar *, decltype(&g_strfreev)> argvGuard(argv, g_strfreev);
    if (argc <= 0)
        return false;

    int idx = 0;
    const auto first = QString::fromUtf8(argv[0]);
    if (QFileInfo(first).fileName().compare(QStringLiteral("env"), Qt::CaseInsensitive) == 0) {
        if (QDir::isAbsolutePath(first)) {
            const auto envCanon = QFileInfo(first).canonicalFilePath();
            if (envCanon != QStringLiteral("/usr/bin/env") && envCanon != QStringLiteral("/bin/env"))
                return false;
        }
        ++idx;
        static const QRegularExpression envAssign(QStringLiteral(R"(\A[A-Za-z_][A-Za-z0-9_]*=)"));
        while (idx < argc) {
            const auto token = QString::fromUtf8(argv[idx]);
            if (envAssign.match(token).hasMatch()) {
                if (isDangerousEnvAssignment(token))
                    return false;
                ++idx;
                continue;
            }
            if (token == QStringLiteral("--")) {
                ++idx;
                break;
            }
            if (token.startsWith(QLatin1Char('-')))
                return false;
            break;
        }
    }
    if (idx >= argc)
        return false;

    const auto program = QString::fromUtf8(argv[idx]);
    if (program.isEmpty() || program.startsWith(QLatin1Char('%')) || program.contains(QChar::Null))
        return false;

    const auto rawBase = QFileInfo(program).fileName().toLower();
    if (isGenericLauncherName(rawBase) || WindowDriver::isProtectedName(rawBase)
        || WindowDriver::isTerminalName(rawBase)) {
        return false;
    }

    const auto candidate = QDir::isAbsolutePath(program) ? program : QStandardPaths::findExecutable(program);
    if (candidate.isEmpty())
        return false;

    const QFileInfo info(candidate);
    if (!info.exists() || !info.isFile() || !info.isExecutable())
        return false;

    const auto canonical = info.canonicalFilePath();
    if (canonical.isEmpty() || !canonical.startsWith(QLatin1Char('/')))
        return false;

    const auto canonBase = QFileInfo(canonical).fileName().toLower();
    if (isGenericLauncherName(canonBase) || WindowDriver::isProtectedName(canonBase)
        || WindowDriver::isTerminalName(canonBase)) {
        return false;
    }

    const auto kind = launcherKind(canonical);
    if (kind == Launcher::Unsupported)
        return false;
    wrapper = kind == Launcher::Wrapper;

    executable = canonical;
    rawExecOut = QString::fromUtf8(rawExec.get());
    uriCapable = execArgsSupportUris(argv, idx, argc);
    return true;
}

bool isSafeClassLabel(const QString &label) {
    return !label.isEmpty() && !isGenericLauncherName(label)
        && !WindowDriver::isProtectedName(label) && !WindowDriver::isTerminalName(label);
}

} // namespace

bool Apps::validDesktopId(const QString &id) {
    static const QRegularExpression re(QStringLiteral(R"(\A[A-Za-z0-9_][A-Za-z0-9_.+@-]*\.desktop\z)"));
    return id.size() <= 255 && re.match(id).hasMatch();
}

bool Apps::inspectDesktopEntry(GDesktopAppInfo *dapp, const QString &id, ControllableApp &out) {
    out = {};
    if (!dapp || !validDesktopId(id))
        return false;
    auto *app = G_APP_INFO(dapp);
    if (!g_app_info_should_show(app))
        return false;

    const auto stem = id.chopped(8).toLower();
    const auto startup = QString::fromUtf8(g_desktop_app_info_get_startup_wm_class(dapp)).trimmed().toLower();
    const auto displayName = QString::fromUtf8(g_app_info_get_name(app)).simplified();
    const auto combined = id + QLatin1Char(' ') + stem + QLatin1Char(' ') + displayName
        + QLatin1Char(' ') + startup;
    if (Desktop::protectedWindow({{"class", id}}) || WindowDriver::isProtectedName(combined))
        return false;
    if (WindowDriver::isTerminalName(combined) || g_desktop_app_info_get_boolean(dapp, "Terminal") != FALSE
        || hasCategory(dapp, QLatin1String("TerminalEmulator")))
        return false;

    QString execPath;
    QString rawExec;
    bool uriCapable = false;
    if (!resolveDesktopExec(dapp, execPath, rawExec, uriCapable, out.wrapper))
        return false;

    out.id = id;
    out.name = displayName.isEmpty() ? id : displayName;
    out.executable = execPath;
    out.exec = rawExec;
    if (const auto *filename = g_desktop_app_info_get_filename(dapp); filename && *filename)
        out.desktopFile = QFileInfo(QString::fromUtf8(filename)).canonicalFilePath();
    out.webBrowser = uriCapable && g_app_info_supports_uris(app) != FALSE
        && hasCategory(dapp, QLatin1String("WebBrowser")) && supportsHttpSchemes(app);
    return true;
}

Apps::Apps() {
    struct Candidate {
        ControllableApp entry;
        QString stem;
        QString startup;
    };
    QList<Candidate> candidates;

    GList *all = g_app_info_get_all();
    for (auto *item = all; item; item = item->next) {
        auto *app = G_APP_INFO(item->data);
        const auto id = QString::fromUtf8(g_app_info_get_id(app));
        const bool visibleDesktop = id.endsWith(QStringLiteral(".desktop")) && g_app_info_should_show(app);
        const auto stem = visibleDesktop ? id.chopped(8).toLower() : QString{};
        const auto startup = (visibleDesktop && G_IS_DESKTOP_APP_INFO(app))
            ? QString::fromUtf8(g_desktop_app_info_get_startup_wm_class(G_DESKTOP_APP_INFO(app))).trimmed().toLower()
            : QString{};
        const auto displayName = visibleDesktop ? QString::fromUtf8(g_app_info_get_name(app)).simplified() : QString{};

        if (visibleDesktop) {
            for (const auto &label : {stem, startup}) {
                if (!label.isEmpty())
                    m_classOwners.insert(label, m_classOwners.contains(label) && m_classOwners.value(label) != id
                                                    ? QString{}
                                                    : id);
            }
            const auto shortName = stem.section(QLatin1Char('.'), -1);
            m_shortOwners.insert(shortName, m_shortOwners.contains(shortName) && m_shortOwners.value(shortName) != id
                                                ? QString{}
                                                : id);
            const auto lowerName = displayName.toLower();
            if (!lowerName.isEmpty())
                m_nameOwners.insert(lowerName, m_nameOwners.contains(lowerName) && m_nameOwners.value(lowerName) != id
                                                   ? QString{}
                                                   : id);

            auto *dapp = G_IS_DESKTOP_APP_INFO(app) ? G_DESKTOP_APP_INFO(app) : nullptr;
            const auto combined = id + QLatin1Char(' ') + stem + QLatin1Char(' ') + displayName
                + QLatin1Char(' ') + startup;
            const bool isProtectedEntry = Desktop::protectedWindow({{"class", id}})
                || WindowDriver::isProtectedName(combined);
            const bool isTerminalEntry = WindowDriver::isTerminalName(combined)
                || (dapp && (g_desktop_app_info_get_boolean(dapp, "Terminal") != FALSE
                             || hasCategory(dapp, QLatin1String("TerminalEmulator"))));

            if (isProtectedEntry || isTerminalEntry) {
                if (!stem.isEmpty())
                    m_blockedClasses.insert(stem);
                if (!startup.isEmpty())
                    m_blockedClasses.insert(startup);
            } else if (dapp) {
                ControllableApp entry;
                if (inspectDesktopEntry(dapp, id, entry))
                    candidates.append({std::move(entry), stem, startup});
            }
        }

        if (visibleDesktop && !Desktop::protectedWindow({{"class", id}})) {
            m_apps.insert(id, std::shared_ptr<GAppInfo>(app, g_object_unref));
        } else {
            g_object_unref(app);
        }
    }
    g_list_free(all);

    for (const auto &c : candidates) {
        const bool hasUniqueSafeBinding = (safeClassOwner(c.stem) == c.entry.id) || (safeClassOwner(c.startup) == c.entry.id);
        if (hasUniqueSafeBinding)
            m_controllable.insert(c.entry.id, c.entry);
    }

    const auto liveWindows = Desktop::windows();
    for (const auto &window : liveWindows) {
        const auto id = classOwner(window[QStringLiteral("class")].toString().toLower());
        if (m_apps.contains(id)) {
            const auto current = m_windows.value(id);
            if (current.isEmpty() || window[QStringLiteral("focusHistoryID")].toInt() < current[QStringLiteral("focusHistoryID")].toInt())
                m_windows.insert(id, window);
        }

        if (WindowDriver::isSafeWindowMetadata(window)) {
            const auto proc = WindowDriver::verifyProcess(window[QStringLiteral("pid")].toInteger());
            if (proc.valid) {
                const auto matchedId = matchControllableId(window, proc.executable);
                if (!matchedId.isEmpty())
                    m_runningControllable.insert(matchedId);
            }
        }
    }
}

// Windows are often named a little differently than their launcher: com.t3tools.T3Code for t3code.desktop, or unblock for
// studio.codemode.unblock.desktop.
QString Apps::classOwner(const QString &label) const {
    if (m_classOwners.contains(label))
        return m_classOwners.value(label);
    const auto last = label.section(QLatin1Char('.'), -1);
    return m_classOwners.contains(last) ? m_classOwners.value(last) : m_shortOwners.value(label);
}

QString Apps::safeClassOwner(const QString &label) const {
    if (!isSafeClassLabel(label) || m_blockedClasses.contains(label) || m_blockedClasses.contains(label.section(QLatin1Char('.'), -1)))
        return {};
    return classOwner(label);
}

QString Apps::matchControllableId(const QJsonObject &window, const QString &executable) const {
    const auto cls = window[QStringLiteral("class")].toString().trimmed().toLower();
    const auto initCls = window[QStringLiteral("initialClass")].toString().trimmed().toLower();
    if (cls.isEmpty() || m_blockedClasses.contains(cls) || (!initCls.isEmpty() && m_blockedClasses.contains(initCls)))
        return {};

    const auto owner = safeClassOwner(cls);
    if (owner.isEmpty() || !m_controllable.contains(owner))
        return {};

    if (!initCls.isEmpty() && initCls != cls && safeClassOwner(initCls) != owner)
        return {};

    const auto entry = m_controllable.value(owner);
    if (!entry.wrapper && entry.executable != executable)
        return {};

    return owner;
}

QString Apps::name(const QString &id) const {
    const auto app = m_apps.value(id);
    return app ? QString::fromUtf8(g_app_info_get_name(app.get())) : QString{};
}

QJsonArray Apps::choices() const {
    QJsonArray choices;
    for (auto it = m_apps.cbegin(); it != m_apps.cend(); ++it)
        choices.append(QJsonObject{{"id", it.key()}, {"name", name(it.key())}, {"running", m_windows.contains(it.key())}});
    return Vocabulary::attach(choices);
}

QJsonArray Apps::controllable() const {
    QList<ControllableApp> items = m_controllable.values();
    std::sort(items.begin(), items.end(), [](const ControllableApp &a, const ControllableApp &b) {
        const int byName = a.name.localeAwareCompare(b.name);
        return byName != 0 ? byName < 0 : a.id < b.id;
    });
    QJsonArray out;
    for (const auto &item : items) {
        out.append(QJsonObject{
            {"id", item.id},
            {"name", item.name},
            {"running", m_runningControllable.contains(item.id)},
        });
    }
    return out;
}

QList<QJsonObject> Apps::targets(const QJsonObject &policy) const {
    if (!policy[QStringLiteral("enabled")].toBool())
        return {};

    const bool autonomous = policy[QStringLiteral("autonomy")].toString() == QStringLiteral("autonomous");
    QSet<QString> allowed;
    if (!autonomous) {
        const auto rawAllowed = policy[QStringLiteral("allowedApps")];
        if (!rawAllowed.isArray())
            return {};
        for (const auto &entry : rawAllowed.toArray()) {
            if (!entry.isString())
                continue;
            const auto id = entry.toString();
            if (validDesktopId(id) && m_controllable.contains(id))
                allowed.insert(id);
        }
        if (allowed.isEmpty())
            return {};
    }

    const auto liveWindows = Desktop::windows();
    if (liveWindows.isEmpty())
        return {};

    const auto activeWin = WindowDriver::activeWindow();
    const auto activeAddr = activeWin[QStringLiteral("address")].toString();
    const qint64 activePid = activeWin[QStringLiteral("pid")].toInteger();
    const auto activeClass = activeWin[QStringLiteral("class")].toString();

    QList<QJsonObject> result;
    for (const auto &window : liveWindows) {
        if (!WindowDriver::isSafeWindowMetadata(window))
            continue;
        const auto cls = window[QStringLiteral("class")].toString().trimmed().toLower();
        const auto initCls = window[QStringLiteral("initialClass")].toString().trimmed().toLower();
        if (m_blockedClasses.contains(cls) || (!initCls.isEmpty() && m_blockedClasses.contains(initCls)))
            continue;

        const auto proc = WindowDriver::verifyProcess(window[QStringLiteral("pid")].toInteger());
        if (!proc.valid)
            continue;

        const auto desktopId = matchControllableId(window, proc.executable);
        if (!autonomous && (desktopId.isEmpty() || !allowed.contains(desktopId)))
            continue;

        const QString friendlyApp = !desktopId.isEmpty()
            ? m_controllable.value(desktopId).name
            : window[QStringLiteral("class")].toString();
        const bool isActive = !activeAddr.isEmpty() && activePid > 1
            && window[QStringLiteral("address")].toString() == activeAddr
            && window[QStringLiteral("pid")].toInteger() == activePid
            && window[QStringLiteral("class")].toString() == activeClass;

        QJsonObject enriched = window;
        enriched.insert(QStringLiteral("desktopId"), desktopId);
        enriched.insert(QStringLiteral("app"), friendlyApp);
        enriched.insert(QStringLiteral("executable"), proc.executable);
        enriched.insert(QStringLiteral("start_time"), proc.startTime);
        enriched.insert(QStringLiteral("window_id"), WindowDriver::windowId(window, proc.startTime));
        enriched.insert(QStringLiteral("active"), isActive);
        result.append(std::move(enriched));
    }

    std::stable_sort(result.begin(), result.end(), [](const QJsonObject &a, const QJsonObject &b) {
        const bool aActive = a[QStringLiteral("active")].toBool();
        const bool bActive = b[QStringLiteral("active")].toBool();
        if (aActive != bActive)
            return aActive;
        const int aHist = a.contains(QStringLiteral("focusHistoryID"))
            ? a[QStringLiteral("focusHistoryID")].toInt(std::numeric_limits<int>::max())
            : std::numeric_limits<int>::max();
        const int bHist = b.contains(QStringLiteral("focusHistoryID"))
            ? b[QStringLiteral("focusHistoryID")].toInt(std::numeric_limits<int>::max())
            : std::numeric_limits<int>::max();
        return aHist < bHist;
    });

    return result;
}

QJsonObject Apps::activeWindow(const QString &id) const {
    if (!m_controllable.contains(id))
        return {};
    const auto active = WindowDriver::activeWindow();
    if (active.isEmpty())
        return {};
    const auto process = WindowDriver::verifyProcess(active["pid"].toInteger());
    if (!process.valid || matchControllableId(active, process.executable) != id)
        return {};
    return active;
}

bool Apps::controllableApp(const QString &id, ControllableApp &out) const {
    const auto it = m_controllable.constFind(id);
    if (it == m_controllable.constEnd()) {
        out = {};
        return false;
    }
    out = it.value();
    return true;
}

QString Apps::uniqueAppIdForName(const QString &displayName, bool *ambiguous) const {
    if (ambiguous)
        *ambiguous = false;
    const auto key = displayName.simplified().toLower();
    if (key.isEmpty())
        return {};
    const auto it = m_nameOwners.constFind(key);
    if (it == m_nameOwners.constEnd())
        return m_classOwners.value(key);
    if (it.value().isEmpty()) {
        if (ambiguous)
            *ambiguous = true;
        return {};
    }
    return it.value();
}

bool Apps::launch(const QString &id) const {
    if (m_windows.contains(id))
        return Desktop::activate(m_windows.value(id), false);
    const auto app = m_apps.value(id);
    return app && g_app_info_launch(app.get(), nullptr, nullptr, nullptr);
}
