#include <atspi/atspi.h>
#include "windowdriver.h"
#include "accessibility.h"
#include "actionjob.h"
#include "desktop.h"
#include "webfield.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QThread>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits.h>
#include <memory>
#include <unistd.h>

namespace {

template <typename T>
auto gRef(T *ptr) {
    return std::unique_ptr<T, decltype(&g_object_unref)>(ptr, g_object_unref);
}

using Accessible = decltype(gRef(static_cast<AtspiAccessible *>(nullptr)));

struct GFreeDeleter {
    void operator()(void *ptr) const { g_free(ptr); }
};

struct GErrorGuard {
    GError *err = nullptr;
    ~GErrorGuard() {
        if (err)
            g_error_free(err);
    }
    GError **slot() {
        if (err) {
            g_error_free(err);
            err = nullptr;
        }
        return &err;
    }
    bool failed() const { return err != nullptr; }
    QString message() const { return err && err->message ? QString::fromUtf8(err->message) : QString{}; }
};

QString takeGString(gchar *raw) {
    std::unique_ptr<gchar, GFreeDeleter> guard(raw);
    return raw ? QString::fromUtf8(raw) : QString{};
}

QJsonObject fail(const QString &error) {
    return {{"error", error}};
}

bool containsBlockedSubstring(const QString &haystack, const std::initializer_list<const char *> &needles) {
    for (const auto *needle : needles) {
        if (haystack.contains(QLatin1String(needle)))
            return true;
    }
    return false;
}

bool containsBlockedToken(const QString &text, const std::initializer_list<const char *> &tokens) {
    static const QRegularExpression splitter(QStringLiteral(R"([^a-z0-9_+-]+)"));
    const auto parts = text.split(splitter, Qt::SkipEmptyParts);
    for (const auto &part : parts) {
        for (const auto *token : tokens) {
            if (part == QLatin1String(token))
                return true;
        }
    }
    return false;
}

bool isProtectedTitle(const QString &raw) {
    return containsBlockedSubstring(raw.toLower(), {
        "password", "passwort", "passphrase", "passkey", "bitwarden", "keepass", "keychain",
        "keyring", "proton pass", "protonpass", "proton-pass", "polkit", "pinentry", "authentication",
        "seahorse", "enpass", "dashlane", "1password", "lastpass", "nordpass", "vaultwarden",
        "kleopatra", "gcr-prompter", "kwallet", "askpass", "hyprlock", "swaylock", "gtklock",
        "waylock", "pkexec", "yubico", "yubikey", "authenticator", "otpclient",
        "wineserver", "wineboot", "winecfg", "protonvpn", "securityagent", "scripteditor",
        "com.trycua.driver", "keypass", "gpg-agent",
    });
}

bool isProtectedName(const QString &raw) {
    return isProtectedTitle(raw) || raw.contains(QStringLiteral("hexpert"), Qt::CaseInsensitive)
        || containsBlockedToken(raw.toLower(), {
        "sudo", "doas", "su", "passwd", "gpg", "gpg2", "kgpg", "slock", "i3lock", "xlock",
        "wine", "wine64", "authy",
    });
}

bool isTerminalName(const QString &raw) {
    const auto lower = raw.toLower();
    static constexpr std::initializer_list<const char *> substrings = {
        "terminal", "alacritty", "ghostty", "kitty", "wezterm", "konsole", "xterm",
        "terminator", "tilix", "urxvt", "rxvt", "ptyxis", "sakura", "guake", "tilda",
        "yakuake", "qterminal", "lxterminal", "cool-retro-term", "tabby", "zutty", "mlterm",
        "blackbox-terminal",
    };
    static constexpr std::initializer_list<const char *> exactTokens = {
        "foot", "footclient", "st", "kgx", "rio", "contour", "warp", "tmux", "screen", "vte",
    };
    return containsBlockedSubstring(lower, substrings) || containsBlockedToken(lower, exactTokens);
}

bool isSecretFieldText(const QString &raw) {
    const auto lower = raw.toLower();
    if (lower.isEmpty())
        return false;
    static constexpr std::initializer_list<const char *> substrings = {
        "password", "passwort", "passphrase", "passkey", "passcode", "secret", "verification code",
        "one-time", "api key", "apikey", "private key", "master key", "senha", "contraseña",
        "security code", "recovery code", "2fa", "totp",
    };
    static constexpr std::initializer_list<const char *> exactTokens = {
        "pin", "otp", "cvv", "cvc", "pwd", "token",
    };
    return containsBlockedSubstring(lower, substrings) || containsBlockedToken(lower, exactTokens);
}

using ProcessIdentity = WindowDriver::ProcessIdentity;
using PinnedTarget = WindowDriver::PinnedTarget;

ProcessIdentity readProcessIdentity(qint64 pid) {
    ProcessIdentity id;
    if (pid <= 1)
        return id;
    const auto myPid = static_cast<qint64>(::getpid());
    const auto parentPid = static_cast<qint64>(::getppid());
    if (pid == myPid || pid == parentPid)
        return id;

    const auto procDir = QStringLiteral("/proc/%1").arg(pid);

    QFile statusFile(procDir + QStringLiteral("/status"));
    if (!statusFile.open(QIODevice::ReadOnly))
        return id;
    bool uidMatched = false;
    const auto myUid = ::getuid();
    const auto myEuid = ::geteuid();
    for (const auto &line : statusFile.readAll().split('\n')) {
        if (line.startsWith("Uid:")) {
            const auto parts = QString::fromLatin1(line.mid(4)).trimmed().split(QRegularExpression(QStringLiteral("\\s+")));
            if (parts.size() >= 4) {
                bool ok1 = false;
                bool ok2 = false;
                bool ok3 = false;
                bool ok4 = false;
                const auto ruid = parts[0].toUInt(&ok1);
                const auto euid = parts[1].toUInt(&ok2);
                const auto suid = parts[2].toUInt(&ok3);
                const auto fsuid = parts[3].toUInt(&ok4);
                if (ok1 && ok2 && ok3 && ok4 && ruid == myUid && euid == myEuid
                    && suid == myUid && fsuid == myEuid) {
                    uidMatched = true;
                }
            }
            break;
        }
    }
    if (!uidMatched)
        return id;

    char linkBuf[PATH_MAX + 1] = {};
    const auto exePath = (procDir + QStringLiteral("/exe")).toUtf8();
    const ssize_t n = ::readlink(exePath.constData(), linkBuf, PATH_MAX);
    if (n <= 0 || n >= PATH_MAX)
        return id;
    linkBuf[n] = '\0';
    const auto rawExe = QString::fromUtf8(linkBuf, static_cast<int>(n));
    if (!rawExe.startsWith(QLatin1Char('/')) || rawExe.endsWith(QStringLiteral(" (deleted)")))
        return id;
    const auto canonicalExe = QFileInfo(rawExe).canonicalFilePath();
    if (canonicalExe.isEmpty() || !canonicalExe.startsWith(QLatin1Char('/')))
        return id;

    QFile statFile(procDir + QStringLiteral("/stat"));
    if (!statFile.open(QIODevice::ReadOnly))
        return id;
    const auto statBytes = statFile.readAll().trimmed();
    const auto closeParen = statBytes.lastIndexOf(')');
    if (closeParen < 0)
        return id;
    const auto afterComm = QString::fromLatin1(statBytes.mid(closeParen + 1)).trimmed()
                               .split(QLatin1Char(' '), Qt::SkipEmptyParts);
    // Field 22 (starttime) is index 19 after the closing ')' of field 2 (comm).
    if (afterComm.size() <= 19)
        return id;
    bool okStart = false;
    const qint64 startTicks = afterComm[19].toLongLong(&okStart);
    if (!okStart || startTicks <= 0)
        return id;

    QFile commFile(procDir + QStringLiteral("/comm"));
    QString comm;
    if (commFile.open(QIODevice::ReadOnly))
        comm = QString::fromUtf8(commFile.readAll()).trimmed();

    id.pid = pid;
    id.startTime = startTicks;
    id.executable = canonicalExe;
    id.comm = comm;
    id.valid = true;
    return id;
}

bool runHyprctl(const QStringList &args, QByteArray &out, QString &errText, int timeoutMs = 450) {
    if (qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE")) {
        errText = QStringLiteral("Hyprland session is unavailable.");
        return false;
    }
    QProcess proc;
    proc.start(QStringLiteral("hyprctl"), args);
    if (!proc.waitForFinished(timeoutMs)) {
        proc.kill();
        proc.waitForFinished(200);
        errText = QStringLiteral("Timed out contacting Hyprland.");
        return false;
    }
    out = proc.readAllStandardOutput().trimmed();
    if (proc.exitCode() != 0) {
        const auto stderrText = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        errText = stderrText.isEmpty() ? QString::fromUtf8(out) : stderrText;
        if (errText.isEmpty())
            errText = QStringLiteral("Hyprland command failed.");
        return false;
    }
    return true;
}

bool validAddress(const QString &address) {
    static const QRegularExpression re(QStringLiteral(R"(\A0x[0-9a-fA-F]+\z)"));
    return re.match(address).hasMatch();
}

bool parsePositiveInteger(const QJsonValue &value, qint64 &out) {
    if (!value.isDouble())
        return false;
    const double raw = value.toDouble();
    // 2^63 cannot fit in signed qint64.
    if (!std::isfinite(raw) || std::trunc(raw) != raw || raw < 1.0 || raw >= 9223372036854775808.0)
        return false;
    const qint64 parsed = value.toInteger(-1);
    if (parsed <= 0)
        return false;
    out = parsed;
    return true;
}

bool checkWindowSafety(const QJsonObject &win, QString &error) {
    if ((win.contains(QStringLiteral("initialClass")) && !win[QStringLiteral("initialClass")].isString())
        || (win.contains(QStringLiteral("initialTitle")) && !win[QStringLiteral("initialTitle")].isString())
        || (win.contains(QStringLiteral("stableId")) && !win[QStringLiteral("stableId")].isString())
        || (win.contains(QStringLiteral("stable_id")) && !win[QStringLiteral("stable_id")].isString())) {
        error = QStringLiteral("Target window metadata is incomplete or invalid.");
        return false;
    }
    const auto camelStable = win[QStringLiteral("stableId")].toString();
    const auto snakeStable = win[QStringLiteral("stable_id")].toString();
    if (!camelStable.isEmpty() && !snakeStable.isEmpty() && camelStable != snakeStable) {
        error = QStringLiteral("Target window stable identifier metadata is inconsistent.");
        return false;
    }

    const auto names = win[QStringLiteral("class")].toString() + QLatin1Char(' ')
        + win[QStringLiteral("initialClass")].toString();
    const auto titles = win[QStringLiteral("title")].toString() + QLatin1Char(' ')
        + win[QStringLiteral("initialTitle")].toString();
    if (isProtectedName(names) || isProtectedTitle(titles)) {
        error = QStringLiteral("Protected security application is blocked.");
        return false;
    }
    if (isTerminalName(names)) {
        error = QStringLiteral("Terminal windows are blocked.");
        return false;
    }
    if (!win.contains(QStringLiteral("xwayland")) || !win[QStringLiteral("xwayland")].isBool()
        || win[QStringLiteral("xwayland")].toBool()) {
        error = QStringLiteral("XWayland or unverified windows are not supported.");
        return false;
    }
    if (!win.contains(QStringLiteral("mapped")) || !win[QStringLiteral("mapped")].isBool()
        || !win[QStringLiteral("mapped")].toBool()) {
        error = QStringLiteral("Target window is not mapped.");
        return false;
    }
    if (!win.contains(QStringLiteral("hidden")) || !win[QStringLiteral("hidden")].isBool()
        || win[QStringLiteral("hidden")].toBool()) {
        error = QStringLiteral("Target window is hidden.");
        return false;
    }
    if (win.contains(QStringLiteral("visible"))
        && (!win[QStringLiteral("visible")].isBool() || !win[QStringLiteral("visible")].toBool())) {
        error = QStringLiteral("Target window is not visible.");
        return false;
    }
    if (win.contains(QStringLiteral("acceptsInput"))
        && (!win[QStringLiteral("acceptsInput")].isBool() || !win[QStringLiteral("acceptsInput")].toBool())) {
        error = QStringLiteral("Target window does not accept input.");
        return false;
    }
    return true;
}

bool checkProcessSafety(const ProcessIdentity &proc, QString &error) {
    const auto exeBase = QFileInfo(proc.executable).fileName();
    const auto procInfo = exeBase + QLatin1Char(' ') + proc.comm;
    if (isProtectedName(procInfo)) {
        error = QStringLiteral("Protected security process is blocked.");
        return false;
    }
    if (isTerminalName(procInfo)) {
        error = QStringLiteral("Terminal processes are blocked.");
        return false;
    }
    return true;
}

bool fetchVerifiedActiveWindow(QJsonObject &activeOut, QString &error, bool allowNameless = false) {
    activeOut = WindowDriver::activeWindow(&error);
    if (activeOut.isEmpty()) {
        if (error.isEmpty())
            error = QStringLiteral("Could not verify active Hyprland window.");
        return false;
    }
    return WindowDriver::isSafeWindowMetadata(activeOut, &error, allowNameless);
}

bool activeMatchesIdentity(const QJsonObject &active, const QString &address, qint64 pid,
                           const QString &windowClass, const QString &initialClass,
                           const QString &title, const QString &initialTitle,
                           const QString &stableId, bool exactStableId) {
    qint64 activePid = 0;
    if (!parsePositiveInteger(active[QStringLiteral("pid")], activePid))
        return false;
    const auto activeStableId = WindowDriver::extractStableId(active);
    const bool stableMatches = exactStableId
        ? (activeStableId == stableId)
        : (stableId.isEmpty() || activeStableId == stableId);
    return active[QStringLiteral("address")].toString() == address
        && activePid == pid
        && active[QStringLiteral("class")].toString() == windowClass
        && WindowDriver::sameWindowTitle(active[QStringLiteral("title")].toString(), title)
        && (initialClass.isEmpty() || active[QStringLiteral("initialClass")].toString() == initialClass)
        && (initialTitle.isEmpty() || active[QStringLiteral("initialTitle")].toString() == initialTitle)
        && stableMatches;
}

bool recheckTargetLive(const PinnedTarget &pinned, QString *liveTitleOut, QString *error) {
    auto failRecheck = [&](const QString &msg) {
        if (error)
            *error = msg;
        return false;
    };
    QString localErr;
    const auto proc = WindowDriver::verifyProcess(pinned.pid, &localErr);
    if (!proc.valid)
        return failRecheck(localErr);
    if (proc.executable != pinned.executable || proc.startTime != pinned.startTime)
        return failRecheck(QStringLiteral("Target process changed before completion."));

    QJsonObject active;
    if (!fetchVerifiedActiveWindow(active, localErr, pinned.windowClass.isEmpty()))
        return failRecheck(localErr);

    if (!activeMatchesIdentity(active, pinned.address, pinned.pid, pinned.windowClass, pinned.initialClass,
                               pinned.title, pinned.initialTitle, pinned.stableId, true)) {
        return failRecheck(QStringLiteral("Active target window changed."));
    }
    if (liveTitleOut)
        *liveTitleOut = active[QStringLiteral("title")].toString();
    return true;
}

bool recheckTarget(const PinnedTarget &pinned, QString &error) {
    return recheckTargetLive(pinned, nullptr, &error);
}

bool ensureAtspi(QString &error) {
    if (!Accessibility::connect()) {
        error = QStringLiteral("Accessibility service is unavailable.");
        return false;
    }
    atspi_set_timeout(250, 350);
    return true;
}

struct NodeMeta {
    AtspiRole role = ATSPI_ROLE_INVALID;
    QString roleName;
    QString name;
    QString description;
    QString accessibleId;
    QString placeholder;
    QString labelFromRelation;
    QString busName;
    QString objectPath;
    bool active = false;
    bool focused = false;
    bool editable = false;
    bool enabled = false;
    bool sensitive = false;
    bool visible = false;
    bool showing = false;
    bool readOnly = false;
    bool defunct = false;
    bool singleLine = false;
    bool multiLine = false;
    bool checkable = false;
    bool checked = false;
    bool selectable = false;
    bool selected = false;
    bool expandable = false;
    bool expanded = false;
    bool focusable = false;
    bool vertical = false;
    bool horizontal = false;
    bool hasEditableIface = false;
    bool hasTextIface = false;
    bool hasActionIface = false;
    bool hasValueIface = false;
    bool hasComponentIface = false;
    bool secretAttribute = false;
    bool hiddenAttribute = false;

    QString displayName() const {
        if (!name.isEmpty())
            return name;
        if (!labelFromRelation.isEmpty())
            return labelFromRelation;
        if (!placeholder.isEmpty())
            return placeholder;
        return description;
    }
};

bool isTextRole(AtspiRole role) {
    return role == ATSPI_ROLE_TEXT || role == ATSPI_ROLE_ENTRY || role == ATSPI_ROLE_PARAGRAPH;
}

bool isToolkitQt(const QString &toolkit) {
    return toolkit.compare(QStringLiteral("qt"), Qt::CaseInsensitive) == 0;
}

bool isWebField(const NodeMeta &m, const QString &toolkit) {
    return toolkit == QStringLiteral("Chromium") && m.editable && !m.hasEditableIface
        && (isTextRole(m.role) || m.role == ATSPI_ROLE_COMBO_BOX);
}

bool isNodeEnabled(const NodeMeta &m, const QString &toolkit) {
    if (m.defunct || !m.sensitive)
        return false;
    // GTK4 exposes SENSITIVE without setting ENABLED; Qt and GTK3 set both.
    if (isToolkitQt(toolkit) || toolkit == QStringLiteral("gtk"))
        return m.enabled;
    return true;
}

bool isUnverifiableSingleLineEditable(const NodeMeta &m, const QString &toolkit) {
    if (!isTextRole(m.role))
        return false;
    if (!m.editable && !m.hasEditableIface)
        return false;
    // GTK3/GTK4 expose masked GtkEntry(visibility=false) with ordinary text role and no MULTI_LINE.
    // Qt and Chromium give masked fields the password role.
    if (!isToolkitQt(toolkit) && toolkit != QStringLiteral("Chromium"))
        return m.singleLine || !m.multiLine;
    return false;
}

bool isExplicitSecretNode(const NodeMeta &m) {
    if (m.role == ATSPI_ROLE_PASSWORD_TEXT || m.secretAttribute)
        return true;
    if (isTextRole(m.role) || m.editable || m.hasEditableIface) {
        const auto combined = m.name + QLatin1Char(' ') + m.description + QLatin1Char(' ')
            + m.accessibleId + QLatin1Char(' ') + m.placeholder + QLatin1Char(' ') + m.labelFromRelation;
        if (isSecretFieldText(combined))
            return true;
    }
    return false;
}

bool isSecretOrMaskedNode(const NodeMeta &m, const QString &toolkit) {
    if (isExplicitSecretNode(m))
        return true;
    if (m.hiddenAttribute)
        return true;
    if (isUnverifiableSingleLineEditable(m, toolkit))
        return true;
    return false;
}

bool isSafeEditableField(const NodeMeta &m, const QString &toolkit) {
    const bool web = isWebField(m, toolkit);
    if (!web && !isTextRole(m.role))
        return false;
    if (isSecretOrMaskedNode(m, toolkit))
        return false;
    if (!m.editable || !(web || m.hasEditableIface) || !m.hasTextIface)
        return false;
    if (m.readOnly || !isNodeEnabled(m, toolkit) || !m.visible)
        return false;
    return true;
}

NodeMeta inspectNode(AtspiAccessible *node) {
    NodeMeta m;
    if (!node)
        return m;
    atspi_accessible_clear_cache_single(node);

    GErrorGuard err;
    m.role = atspi_accessible_get_role(node, err.slot());
    if (err.failed() || m.role == ATSPI_ROLE_INVALID) {
        m.role = ATSPI_ROLE_INVALID;
        return m;
    }
    m.roleName = takeGString(atspi_accessible_get_role_name(node, err.slot()));
    m.name = takeGString(atspi_accessible_get_name(node, err.slot())).simplified();
    m.description = takeGString(atspi_accessible_get_description(node, err.slot())).simplified();
    m.accessibleId = takeGString(atspi_accessible_get_accessible_id(node, err.slot())).trimmed();

    const auto *obj = ATSPI_OBJECT(node);
    if (obj && obj->path)
        m.objectPath = QString::fromUtf8(obj->path);
    if (obj && obj->app && obj->app->bus_name)
        m.busName = QString::fromUtf8(obj->app->bus_name);

    if (const auto states = gRef(atspi_accessible_get_state_set(node))) {
        auto has = [&](AtspiStateType s) { return atspi_state_set_contains(states.get(), s) != FALSE; };
        m.active = has(ATSPI_STATE_ACTIVE);
        m.focused = has(ATSPI_STATE_FOCUSED);
        m.editable = has(ATSPI_STATE_EDITABLE);
        m.enabled = has(ATSPI_STATE_ENABLED);
        m.sensitive = has(ATSPI_STATE_SENSITIVE);
        m.visible = has(ATSPI_STATE_VISIBLE);
        m.showing = has(ATSPI_STATE_SHOWING);
        m.readOnly = has(ATSPI_STATE_READ_ONLY);
        m.defunct = has(ATSPI_STATE_DEFUNCT);
        m.singleLine = has(ATSPI_STATE_SINGLE_LINE);
        m.multiLine = has(ATSPI_STATE_MULTI_LINE);
        m.checkable = has(ATSPI_STATE_CHECKABLE);
        m.checked = has(ATSPI_STATE_CHECKED);
        m.selectable = has(ATSPI_STATE_SELECTABLE);
        m.selected = has(ATSPI_STATE_SELECTED);
        m.expandable = has(ATSPI_STATE_EXPANDABLE);
        m.expanded = has(ATSPI_STATE_EXPANDED);
        m.focusable = has(ATSPI_STATE_FOCUSABLE);
        m.vertical = has(ATSPI_STATE_VERTICAL);
        m.horizontal = has(ATSPI_STATE_HORIZONTAL);
    }

    m.hasEditableIface = atspi_accessible_is_editable_text(node) != FALSE;
    m.hasTextIface = atspi_accessible_is_text(node) != FALSE;
    m.hasActionIface = atspi_accessible_is_action(node) != FALSE;
    m.hasValueIface = atspi_accessible_is_value(node) != FALSE;
    m.hasComponentIface = atspi_accessible_is_component(node) != FALSE;

    if (isTextRole(m.role) || m.editable || m.hasEditableIface || m.role == ATSPI_ROLE_PASSWORD_TEXT) {
        if (GHashTable *attrs = atspi_accessible_get_attributes(node, err.slot())) {
            GHashTableIter iter;
            gpointer k = nullptr;
            gpointer v = nullptr;
            g_hash_table_iter_init(&iter, attrs);
            while (g_hash_table_iter_next(&iter, &k, &v)) {
                const auto key = k ? QString::fromUtf8(static_cast<const char *>(k)).toLower() : QString{};
                const auto val = v ? QString::fromUtf8(static_cast<const char *>(v)) : QString{};
                const auto lowerVal = val.toLower();
                if (key == QStringLiteral("placeholder-text") || key == QStringLiteral("placeholder"))
                    m.placeholder = val.simplified();
                if ((key.contains(QStringLiteral("input-type")) || key == QStringLiteral("type")
                     || key == QStringLiteral("purpose") || key == QStringLiteral("text-input-type"))
                    && (lowerVal.contains(QStringLiteral("password")) || lowerVal.contains(QStringLiteral("pin"))
                        || lowerVal.contains(QStringLiteral("secret")))) {
                    m.secretAttribute = true;
                }
                if ((key == QStringLiteral("masked") || key == QStringLiteral("secret"))
                    && (lowerVal == QStringLiteral("true") || lowerVal == QStringLiteral("1"))) {
                    m.secretAttribute = true;
                }
                if (key == QStringLiteral("hidden")
                    && (lowerVal == QStringLiteral("true") || lowerVal == QStringLiteral("1"))) {
                    m.hiddenAttribute = true;
                }
            }
            g_hash_table_unref(attrs);
        }

        if (GArray *rels = atspi_accessible_get_relation_set(node, err.slot())) {
            QStringList labels;
            for (guint i = 0; i < rels->len; ++i) {
                auto *rel = g_array_index(rels, AtspiRelation *, i);
                if (!rel)
                    continue;
                if (atspi_relation_get_relation_type(rel) == ATSPI_RELATION_LABELLED_BY) {
                    const int nTargets = atspi_relation_get_n_targets(rel);
                    for (int j = 0; j < nTargets; ++j) {
                        if (auto tgt = gRef(atspi_relation_get_target(rel, j))) {
                            const auto lbl = takeGString(atspi_accessible_get_name(tgt.get(), err.slot())).simplified();
                            if (!lbl.isEmpty())
                                labels.append(lbl);
                        }
                    }
                }
                g_object_unref(rel);
            }
            g_array_unref(rels);
            if (!labels.isEmpty())
                m.labelFromRelation = labels.join(QLatin1Char(' '));
        }
    }

    return m;
}

QString stableControlId(const PinnedTarget &pinned, const NodeMeta &m, const QString &ancestorContext) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    auto feed = [&](const QString &s) {
        const auto utf8 = s.toUtf8();
        hash.addData(utf8);
        hash.addData(QByteArrayView("\0", 1));
    };
    feed(pinned.address);
    feed(QString::number(pinned.pid));
    feed(QString::number(pinned.startTime));
    feed(pinned.executable);
    feed(m.busName);
    feed(m.objectPath);
    feed(QString::number(static_cast<int>(m.role)));
    feed(m.name);
    feed(m.description);
    feed(m.accessibleId);
    feed(m.placeholder);
    feed(m.labelFromRelation);
    feed(ancestorContext);
    return QString::fromLatin1(hash.result().toHex().left(16));
}

bool isWindowRole(AtspiRole role) {
    return role == ATSPI_ROLE_FRAME || role == ATSPI_ROLE_DIALOG || role == ATSPI_ROLE_WINDOW
        || role == ATSPI_ROLE_ALERT || role == ATSPI_ROLE_FILE_CHOOSER;
}

struct AtspiWindowMatch {
    Accessible window{nullptr, g_object_unref};
    QString toolkit;
    bool missing = false;
};

bool hidesPage(const AtspiWindowMatch &match) {
    if (match.toolkit != QStringLiteral("Chromium"))
        return false;
    const auto collection = gRef(atspi_accessible_get_collection_iface(match.window.get()));
    if (!collection)
        return false;
    GArray *states = g_array_new(FALSE, FALSE, sizeof(AtspiStateType));
    const auto anyState = gRef(atspi_state_set_new(states));
    g_array_unref(states);
    GHashTable *attributes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    GArray *roles = g_array_new(FALSE, FALSE, sizeof(AtspiRole));
    const AtspiRole page = ATSPI_ROLE_DOCUMENT_WEB;
    g_array_append_val(roles, page);
    GArray *interfaces = g_array_new(TRUE, TRUE, sizeof(gchar *));
    const auto rule = gRef(atspi_match_rule_new(anyState.get(), ATSPI_Collection_MATCH_ALL, attributes, ATSPI_Collection_MATCH_ALL,
        roles, ATSPI_Collection_MATCH_ANY, interfaces, ATSPI_Collection_MATCH_ALL, FALSE));
    g_hash_table_unref(attributes);
    g_array_unref(roles);
    g_array_unref(interfaces);
    GErrorGuard err;
    GArray *found = atspi_collection_get_matches(collection.get(), rule.get(), ATSPI_Collection_SORT_ORDER_CANONICAL, 1, TRUE, err.slot());
    const bool visible = found && found->len > 0;
    for (guint i = 0; found && i < found->len; ++i)
        g_object_unref(g_array_index(found, AtspiAccessible *, i));
    if (found)
        g_array_unref(found);
    return !visible;
}

bool resolveAtspiWindow(const PinnedTarget &pinned, AtspiWindowMatch &match, QString &error) {
    const auto desktop = gRef(atspi_get_desktop(0));
    if (!desktop) {
        error = QStringLiteral("Accessibility desktop is unavailable.");
        return false;
    }
    atspi_accessible_clear_cache_single(desktop.get());

    GErrorGuard err;
    const int appCount = atspi_accessible_get_child_count(desktop.get(), err.slot());
    if (err.failed() || appCount <= 0) {
        error = QStringLiteral("No accessible applications found.");
        match.missing = true;
        return false;
    }

    struct Candidate {
        Accessible node{nullptr, g_object_unref};
        QString toolkit;
        QString name;
        bool active = false;
        bool showing = false;
        bool titleExact = false;
        bool titleMatches = false;
    };
    std::vector<Candidate> candidates;

    for (int i = 0; i < appCount; ++i) {
        auto app = gRef(atspi_accessible_get_child_at_index(desktop.get(), i, err.slot()));
        if (!app)
            continue;
        atspi_accessible_clear_cache_single(app.get());
        const guint appPid = atspi_accessible_get_process_id(app.get(), err.slot());
        if (err.failed() || static_cast<qint64>(appPid) != pinned.pid)
            continue;

        const auto toolkit = takeGString(atspi_accessible_get_toolkit_name(app.get(), err.slot())).trimmed();
        const int winCount = atspi_accessible_get_child_count(app.get(), err.slot());
        if (err.failed() || winCount <= 0)
            continue;

        for (int j = 0; j < winCount; ++j) {
            auto win = gRef(atspi_accessible_get_child_at_index(app.get(), j, err.slot()));
            if (!win)
                continue;
            const auto meta = inspectNode(win.get());
            if (meta.role == ATSPI_ROLE_INVALID || meta.defunct)
                continue;
            if (!isWindowRole(meta.role))
                continue;
            const guint winPid = atspi_accessible_get_process_id(win.get(), err.slot());
            if (err.failed() || static_cast<qint64>(winPid) != pinned.pid)
                continue;
            if (!meta.visible && !meta.showing && !meta.active)
                continue;

            Candidate c;
            c.node = std::move(win);
            c.toolkit = toolkit;
            c.name = meta.name;
            c.active = meta.active;
            c.showing = meta.showing || meta.visible;
            c.titleExact = !pinned.title.isEmpty() && meta.name == pinned.title;
            c.titleMatches = c.titleExact
                || (!pinned.title.isEmpty() && WindowDriver::sameWindowTitle(meta.name, pinned.title));
            candidates.push_back(std::move(c));
        }
    }

    if (candidates.empty()) {
        error = QStringLiteral("Target window does not expose an accessibility tree.");
        match.missing = true;
        return false;
    }

    auto pickSingle = [&](const std::vector<size_t> &indices) -> bool {
        if (indices.size() != 1)
            return false;
        auto &chosen = candidates[indices[0]];
        if (isProtectedTitle(chosen.name)) {
            error = QStringLiteral("Target window is protected.");
            return false;
        }
        match.window = std::move(chosen.node);
        match.toolkit = chosen.toolkit;
        return true;
    };

    std::vector<size_t> activeExact;
    std::vector<size_t> activeMatches;
    std::vector<size_t> activeAny;
    std::vector<size_t> titleExact;
    std::vector<size_t> titleMatches;
    std::vector<size_t> showingAll;

    for (size_t i = 0; i < candidates.size(); ++i) {
        if (candidates[i].showing)
            showingAll.push_back(i);
        if (candidates[i].titleExact)
            titleExact.push_back(i);
        if (candidates[i].titleMatches)
            titleMatches.push_back(i);
        if (candidates[i].active) {
            activeAny.push_back(i);
            if (candidates[i].titleExact)
                activeExact.push_back(i);
            if (candidates[i].titleMatches)
                activeMatches.push_back(i);
        }
    }

    if (activeExact.size() == 1)
        return pickSingle(activeExact);
    if (activeExact.size() > 1) {
        error = QStringLiteral("Multiple active accessible windows match target.");
        return false;
    }

    if (pinned.samePidSameTitleCount > 1) {
        error = QStringLiteral("Target window is ambiguous: multiple windows share the same title.");
        return false;
    }

    if (activeMatches.size() == 1 && titleMatches.size() == 1)
        return pickSingle(activeMatches);
    if (activeMatches.size() > 1) {
        error = QStringLiteral("Multiple active accessible windows match target.");
        return false;
    }

    if (activeAny.size() == 1) {
        const auto &c = candidates[activeAny[0]];
        if (c.name.isEmpty() || (c.titleMatches && titleMatches.size() == 1) || pinned.samePidClientCount == 1)
            return pickSingle(activeAny);
    }

    if (titleExact.size() == 1 && pinned.samePidSameTitleCount == 1)
        return pickSingle(titleExact);

    if (titleExact.size() > 1) {
        error = QStringLiteral("Target window is ambiguous in accessibility.");
        return false;
    }

    if (titleMatches.size() == 1 && pinned.samePidSameTitleCount == 1)
        return pickSingle(titleMatches);

    if (titleMatches.size() > 1) {
        error = QStringLiteral("Target window is ambiguous in accessibility.");
        return false;
    }

    if (showingAll.size() == 1 && pinned.samePidClientCount == 1) {
        const auto &c = candidates[showingAll[0]];
        if (c.name.isEmpty() || c.titleMatches)
            return pickSingle(showingAll);
    }

    error = QStringLiteral("Target window is ambiguous or unverifiable in accessibility.");
    return false;
}

QStringList actionNames(AtspiAccessible *node) {
    QStringList out;
    const auto act = gRef(atspi_accessible_get_action_iface(node));
    if (!act)
        return out;
    GErrorGuard err;
    const int n = atspi_action_get_n_actions(act.get(), err.slot());
    if (err.failed() || n <= 0)
        return out;
    for (int i = 0; i < n && i < 24; ++i) {
        const auto name = takeGString(atspi_action_get_action_name(act.get(), i, err.slot())).trimmed();
        if (!name.isEmpty())
            out.append(name);
    }
    return out;
}

bool isHousekeepingAction(const QString &name) {
    const auto lower = name.toLower();
    return lower.startsWith(QStringLiteral("clipboard."))
        || lower.startsWith(QStringLiteral("selection."))
        || lower.startsWith(QStringLiteral("window."))
        || lower.startsWith(QStringLiteral("misc."))
        || lower.startsWith(QStringLiteral("text."))
        || lower == QStringLiteral("default.activate")
        || lower == QStringLiteral("menu.popup")
        || lower == QStringLiteral("set focus")
        || lower == QStringLiteral("show menu")
        || lower == QStringLiteral("link.copy");
}

int chooseSemanticClickAction(const QStringList &actions) {
    static const QStringList preferred = {
        QStringLiteral("click"), QStringLiteral("press"), QStringLiteral("activate"),
        QStringLiteral("toggle"), QStringLiteral("trigger"), QStringLiteral("jump"),
        QStringLiteral("open"), QStringLiteral("select"), QStringLiteral("push"),
        QStringLiteral("invoke"), QStringLiteral("check"), QStringLiteral("link.open"),
    };
    for (const auto &wanted : preferred) {
        for (int i = 0; i < actions.size(); ++i) {
            if (actions[i].compare(wanted, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}

bool isMeaningfulControlRole(AtspiRole role) {
    switch (role) {
    case ATSPI_ROLE_PUSH_BUTTON:
    case ATSPI_ROLE_TOGGLE_BUTTON:
    case ATSPI_ROLE_CHECK_BOX:
    case ATSPI_ROLE_RADIO_BUTTON:
    case ATSPI_ROLE_MENU_ITEM:
    case ATSPI_ROLE_CHECK_MENU_ITEM:
    case ATSPI_ROLE_RADIO_MENU_ITEM:
    case ATSPI_ROLE_MENU:
    case ATSPI_ROLE_PUSH_BUTTON_MENU:
    case ATSPI_ROLE_COMBO_BOX:
    case ATSPI_ROLE_LINK:
    case ATSPI_ROLE_PAGE_TAB:
    case ATSPI_ROLE_LIST_ITEM:
    case ATSPI_ROLE_TREE_ITEM:
    case ATSPI_ROLE_SLIDER:
    case ATSPI_ROLE_SPIN_BUTTON:
    case ATSPI_ROLE_SCROLL_BAR:
    case ATSPI_ROLE_SCROLL_PANE:
        return true;
    default:
        return false;
    }
}

bool isContainerFocusRole(AtspiRole role) {
    return role == ATSPI_ROLE_FILLER || role == ATSPI_ROLE_PANEL || role == ATSPI_ROLE_SCROLL_PANE
        || role == ATSPI_ROLE_FRAME || role == ATSPI_ROLE_WINDOW || role == ATSPI_ROLE_DIALOG
        || role == ATSPI_ROLE_SECTION || role == ATSPI_ROLE_FORM;
}

bool readBounds(AtspiAccessible *node, QJsonObject &boundsOut) {
    const auto comp = gRef(atspi_accessible_get_component_iface(node));
    if (!comp)
        return false;
    GErrorGuard err;
    std::unique_ptr<AtspiRect, GFreeDeleter> rect(
        atspi_component_get_extents(comp.get(), ATSPI_COORD_TYPE_WINDOW, err.slot()));
    if (err.failed() || !rect || rect->width <= 0 || rect->height <= 0)
        return false;
    boundsOut = {
        {"x", rect->x},
        {"y", rect->y},
        {"w", rect->width},
        {"h", rect->height},
    };
    return true;
}

QString readTextContent(AtspiAccessible *node, int maxChars, int *caretOut = nullptr, int *lenOut = nullptr) {
    const auto txt = gRef(atspi_accessible_get_text_iface(node));
    if (!txt)
        return {};
    GErrorGuard err;
    const int count = atspi_text_get_character_count(txt.get(), err.slot());
    if (err.failed() || count < 0)
        return {};
    if (lenOut)
        *lenOut = count;
    if (caretOut) {
        const int caret = atspi_text_get_caret_offset(txt.get(), err.slot());
        *caretOut = err.failed() ? -1 : caret;
    }
    if (count == 0)
        return {};
    const int end = std::min(count, maxChars);
    gchar *raw = atspi_text_get_text(txt.get(), 0, end, err.slot());
    if (err.failed() || !raw) {
        if (lenOut)
            *lenOut = -1;
        return {};
    }
    return takeGString(raw);
}

QString readFieldContent(AtspiAccessible *node, const NodeMeta &meta, const QString &toolkit, int maxChars,
                         int *caretOut = nullptr, int *lenOut = nullptr) {
    auto value = readTextContent(node, maxChars, caretOut, lenOut);
    if (!isWebField(meta, toolkit) || !value.contains(QChar::ObjectReplacementCharacter))
        return value;
    value = WebField::text(node);
    if (caretOut)
        *caretOut = -1;
    if (lenOut)
        *lenOut = static_cast<int>(value.size());
    return value.left(maxChars);
}

struct WalkedNode {
    Accessible node{nullptr, g_object_unref};
    NodeMeta meta;
    QString id;
    QStringList actions;
    double valMin = 0.0;
    double valMax = 0.0;
    double valCur = 0.0;
    double valInc = 0.0;
    bool hasValidValue = false;
    QJsonObject bounds;
    bool hasBounds = false;
    bool includeInControls = false;
    bool collectAsEditableText = false;
    bool collectAsStaticText = false;
    int depth = 0;
};

enum class Scope {
    Nearby,
    Showing,
    Whole,
};

struct TreeScan {
    std::vector<WalkedNode> nodes;
    QString blockedError;
    int focusedIndex = -1;
    bool ambiguousFocus = false;
    bool truncated = false;
    bool focusChecked = false;
    bool hasVisibleSecret = false;
    bool hasVisibleTerminal = false;
};

QString stripEmptyEditorText(const QString &value) {
    qsizetype start = 0;
    qsizetype end = value.size();
    auto isBlank = [](QChar ch) {
        return ch.isSpace() || ch == QChar(0x200B) || ch == QChar(0xFEFF);
    };
    while (start < end && isBlank(value.at(start)))
        ++start;
    while (end > start && isBlank(value.at(end - 1)))
        --end;
    return value.mid(start, end - start);
}

QString normalizeQueryText(const QString &raw) {
    QString out = raw.toLower();
    out.replace(QStringLiteral("…"), QStringLiteral("..."));
    return out;
}

QString normalizeComparableLabel(const QString &raw) {
    return normalizeQueryText(stripEmptyEditorText(raw)).simplified();
}

int maxEmptyCandidateLen(const NodeMeta &meta) {
    int longest = 0;
    for (const auto *s : {&meta.placeholder, &meta.name, &meta.description, &meta.labelFromRelation})
        longest = std::max(longest, static_cast<int>(s->size()));
    return std::min(1000, longest + 32);
}

bool isEmptyEditorText(const NodeMeta &meta, const QString &value) {
    const auto stripped = stripEmptyEditorText(value);
    if (stripped.isEmpty())
        return true;
    const auto normalized = normalizeComparableLabel(stripped);
    for (const auto *candidate : {&meta.placeholder, &meta.name, &meta.description, &meta.labelFromRelation}) {
        if (candidate->isEmpty())
            continue;
        if (normalizeComparableLabel(*candidate) == normalized)
            return true;
    }
    return false;
}

bool matchesQuery(const WalkedNode &wn, const QString &toolkit, const QStringList &terms) {
    if (terms.isEmpty())
        return true;
    const auto hay = normalizeQueryText(
        wn.meta.name + QLatin1Char(' ') + wn.meta.labelFromRelation + QLatin1Char(' ')
        + wn.meta.placeholder + QLatin1Char(' ') + wn.meta.description + QLatin1Char(' ')
        + wn.meta.roleName + QLatin1Char(' ') + wn.meta.accessibleId + QLatin1Char(' ') + wn.id);
    for (const auto &term : terms) {
        if (hay.contains(term))
            return true;
    }
    // Some browsers expose an empty web editor's placeholder only as its text value.
    if (isSafeEditableField(wn.meta, toolkit)) {
        int len = -1;
        const auto val = readTextContent(wn.node.get(), 81, nullptr, &len);
        if (len > 0 && len <= 80 && !val.isEmpty()) {
            const auto normVal = normalizeQueryText(val);
            for (const auto &term : terms) {
                if (normVal.contains(term))
                    return true;
            }
        }
    }
    return false;
}

void scanTreeRecursive(
    const PinnedTarget &pinned,
    const QString &toolkit,
    AtspiAccessible *node,
    const QString &ancestorCtx,
    bool collectText,
    const QDeadlineTimer &deadline,
    int &budget,
    int depth,
    Scope scope,
    TreeScan &scan) {
    if (!node || !scan.blockedError.isEmpty())
        return;
    if (deadline.hasExpired() || --budget < 0 || depth > 40) {
        scan.truncated = true;
        return;
    }

    const auto meta = inspectNode(node);
    if (meta.role == ATSPI_ROLE_INVALID || meta.defunct)
        return;

    if (meta.role == ATSPI_ROLE_TERMINAL) {
        if (meta.focused)
            scan.blockedError = QStringLiteral("Focused terminal control is blocked.");
        else if (meta.visible && meta.showing)
            scan.hasVisibleTerminal = true;
        return;
    }

    if (isSecretOrMaskedNode(meta, toolkit)) {
        if (meta.focused)
            scan.blockedError = QStringLiteral("Password or masked field is focused.");
        else if (meta.visible && meta.showing && isExplicitSecretNode(meta))
            scan.hasVisibleSecret = true;
        return;
    }

    const bool safeEditable = isSafeEditableField(meta, toolkit);
    const QString id = stableControlId(pinned, meta, ancestorCtx);

    WalkedNode wn;
    g_object_ref(node);
    wn.node = gRef(node);
    wn.meta = meta;
    wn.id = id;
    wn.depth = depth;
    if (meta.hasActionIface)
        wn.actions = actionNames(node);

    if (meta.hasValueIface && (meta.role == ATSPI_ROLE_SCROLL_BAR || meta.role == ATSPI_ROLE_SLIDER
                               || meta.role == ATSPI_ROLE_SPIN_BUTTON)) {
        if (const auto val = gRef(atspi_accessible_get_value_iface(node))) {
            GErrorGuard err;
            const double mn = atspi_value_get_minimum_value(val.get(), err.slot());
            const double mx = err.failed() ? 0.0 : atspi_value_get_maximum_value(val.get(), err.slot());
            const double cur = err.failed() ? 0.0 : atspi_value_get_current_value(val.get(), err.slot());
            const double inc = err.failed() ? 0.0 : atspi_value_get_minimum_increment(val.get(), err.slot());
            if (!err.failed() && std::isfinite(mn) && std::isfinite(mx) && std::isfinite(cur) && mx > mn) {
                wn.valMin = mn;
                wn.valMax = mx;
                wn.valCur = cur;
                wn.valInc = (std::isfinite(inc) && inc > 0.0) ? inc : 0.0;
                wn.hasValidValue = true;
            }
        }
    }

    if (meta.hasComponentIface)
        wn.hasBounds = readBounds(node, wn.bounds);

    bool hasSemanticAction = false;
    for (const auto &a : wn.actions) {
        if (!isHousekeepingAction(a)) {
            hasSemanticAction = true;
            break;
        }
    }

    const bool visibleShowing = meta.visible && meta.showing;
    if (safeEditable) {
        wn.includeInControls = visibleShowing;
    } else if (meta.role == ATSPI_ROLE_SCROLL_BAR) {
        wn.includeInControls = visibleShowing && wn.hasValidValue;
    } else if (meta.role == ATSPI_ROLE_MENU_ITEM || meta.role == ATSPI_ROLE_CHECK_MENU_ITEM
               || meta.role == ATSPI_ROLE_RADIO_MENU_ITEM || meta.role == ATSPI_ROLE_MENU) {
        wn.includeInControls = visibleShowing && !meta.displayName().isEmpty();
    } else if (isMeaningfulControlRole(meta.role)) {
        wn.includeInControls = visibleShowing;
    } else if (visibleShowing && hasSemanticAction && meta.role != ATSPI_ROLE_LABEL
               && meta.role != ATSPI_ROLE_STATIC && !isWindowRole(meta.role)
               && !isContainerFocusRole(meta.role)) {
        wn.includeInControls = true;
    }

    const int myIdx = static_cast<int>(scan.nodes.size());
    if (meta.focused) {
        if (scan.focusedIndex < 0) {
            scan.focusedIndex = myIdx;
        } else if (isContainerFocusRole(scan.nodes[scan.focusedIndex].meta.role)
                   && !isContainerFocusRole(meta.role)) {
            scan.focusedIndex = myIdx;
            scan.ambiguousFocus = false;
        } else if (!isContainerFocusRole(meta.role)
                   && !isContainerFocusRole(scan.nodes[scan.focusedIndex].meta.role)) {
            scan.ambiguousFocus = true;
        }
    }

    if (collectText && visibleShowing) {
        if (safeEditable) {
            wn.collectAsEditableText = true;
        } else if (meta.role == ATSPI_ROLE_LABEL || meta.role == ATSPI_ROLE_HEADING
                   || meta.role == ATSPI_ROLE_STATIC || meta.role == ATSPI_ROLE_DOCUMENT_TEXT
                   || meta.role == ATSPI_ROLE_DOCUMENT_WEB || meta.role == ATSPI_ROLE_PARAGRAPH) {
            wn.collectAsStaticText = true;
        }
    }

    scan.nodes.push_back(std::move(wn));

    QString nextCtx = ancestorCtx;
    if (!meta.name.isEmpty() && (isWindowRole(meta.role) || meta.role == ATSPI_ROLE_PANEL
                                 || meta.role == ATSPI_ROLE_MENU_BAR || meta.role == ATSPI_ROLE_MENU
                                 || meta.role == ATSPI_ROLE_SCROLL_PANE || meta.role == ATSPI_ROLE_PAGE_TAB)) {
        nextCtx += QStringLiteral("/%1:%2").arg(static_cast<int>(meta.role)).arg(meta.name);
        if (nextCtx.size() > 160)
            nextCtx = nextCtx.right(160);
    }

    GErrorGuard err;
    const int childCount = atspi_accessible_get_child_count(node, err.slot());
    if (err.failed() || childCount <= 0)
        return;

    const int capped = std::min(childCount, scope == Scope::Nearby ? 200 : 5000);
    if (childCount > capped)
        scan.truncated = true;
    for (int i = 0; i < capped && scan.blockedError.isEmpty(); ++i) {
        if (deadline.hasExpired() || budget <= 0) {
            scan.truncated = true;
            break;
        }
        if (auto child = gRef(atspi_accessible_get_child_at_index(node, i, err.slot()))) {
            if (scope == Scope::Showing) {
                const auto states = gRef(atspi_accessible_get_state_set(child.get()));
                if (states && !atspi_state_set_contains(states.get(), ATSPI_STATE_SHOWING)
                    && !atspi_state_set_contains(states.get(), ATSPI_STATE_FOCUSED))
                    continue;
            }
            scanTreeRecursive(pinned, toolkit, child.get(), nextCtx, collectText, deadline, budget, depth + 1,
                              scope, scan);
        }
    }
}

bool scanWindowTree(const PinnedTarget &pinned, const AtspiWindowMatch &winMatch, bool collectText,
                    int timeoutMs, TreeScan &scan, QString &error, Scope scope = Scope::Nearby) {
    QDeadlineTimer deadline(timeoutMs);
    int budget = scope == Scope::Whole ? 3000 : 1500;
    const bool web = winMatch.toolkit == QStringLiteral("Chromium");
    if (web && scope == Scope::Nearby)
        scope = Scope::Showing;
    scanTreeRecursive(pinned, winMatch.toolkit, winMatch.window.get(), {}, collectText, deadline, budget, 0,
                      scope, scan);
    if (web && scan.blockedError.isEmpty()) {
        const auto focused = gRef(WebField::focused(winMatch.window.get(), &scan.focusChecked));
        if (focused && isSecretOrMaskedNode(inspectNode(focused.get()), winMatch.toolkit))
            scan.blockedError = QStringLiteral("Password or masked field is focused.");
    }
    if (!scan.blockedError.isEmpty()) {
        error = scan.blockedError;
        return false;
    }
    return true;
}

bool rescanShowing(const PinnedTarget &pinned, const AtspiWindowMatch &winMatch, int timeoutMs, TreeScan &scan, QString &error) {
    if (!scan.truncated || scan.hasVisibleSecret || scan.hasVisibleTerminal)
        return true;
    scan = {};
    return scanWindowTree(pinned, winMatch, false, timeoutMs, scan, error, Scope::Showing);
}

bool hasFocusedControl(const TreeScan &scan) {
    return scan.focusedIndex >= 0 && !isContainerFocusRole(scan.nodes[scan.focusedIndex].meta.role);
}

QString computeSnapshotDigest(const PinnedTarget &pinned, const TreeScan &scan) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    auto feed = [&](const QString &s) {
        hash.addData(s.toUtf8());
        hash.addData(QByteArrayView("\0", 1));
    };
    feed(pinned.address);
    feed(pinned.stableId);
    feed(QString::number(pinned.pid));
    feed(QString::number(pinned.startTime));
    feed(pinned.executable);
    const auto titleKey = WindowDriver::lastingTitle(pinned.title);
    feed(titleKey.isEmpty() ? pinned.title : titleKey);
    if (scan.focusedIndex >= 0 && scan.focusedIndex < static_cast<int>(scan.nodes.size()))
        feed(scan.nodes[scan.focusedIndex].id);
    for (const auto &wn : scan.nodes) {
        if (wn.includeInControls)
            feed(wn.id);
    }
    return QString::fromLatin1(hash.result().toHex().left(16));
}

QJsonObject serializeControl(const WalkedNode &wn, const QString &toolkit, int longestValue) {
    QJsonObject obj{
        {"id", wn.id},
        {"name", wn.meta.displayName()},
        {"role", wn.meta.roleName},
        {"enabled", isNodeEnabled(wn.meta, toolkit)},
        {"focused", wn.meta.focused},
        {"visible", wn.meta.visible && wn.meta.showing},
    };
    if (!wn.meta.description.isEmpty() && wn.meta.description != wn.meta.displayName())
        obj.insert(QStringLiteral("description"), wn.meta.description);

    const bool safeEditable = isSafeEditableField(wn.meta, toolkit);
    if (safeEditable) {
        obj.insert(QStringLiteral("editable"), true);
        obj.insert(QStringLiteral("multiline"), wn.meta.multiLine);
        int caret = -1;
        int len = -1;
        const auto val = readFieldContent(wn.node.get(), wn.meta, toolkit, longestValue, &caret, &len);
        obj.insert(QStringLiteral("value"), val);
        if (!wn.meta.placeholder.isEmpty())
            obj.insert(QStringLiteral("placeholder"), wn.meta.placeholder);
        const bool fullValueRead = len >= 0 && len <= longestValue;
        obj.insert(QStringLiteral("empty"), fullValueRead && isEmptyEditorText(wn.meta, val));
        if (caret >= 0)
            obj.insert(QStringLiteral("caret"), caret);
        if (len >= 0)
            obj.insert(QStringLiteral("length"), len);
    }
    if (wn.meta.checkable || wn.meta.role == ATSPI_ROLE_CHECK_BOX || wn.meta.role == ATSPI_ROLE_RADIO_BUTTON
        || wn.meta.role == ATSPI_ROLE_TOGGLE_BUTTON) {
        obj.insert(QStringLiteral("checked"), wn.meta.checked);
    }
    if (wn.meta.selectable)
        obj.insert(QStringLiteral("selected"), wn.meta.selected);
    if (wn.meta.expandable)
        obj.insert(QStringLiteral("expanded"), wn.meta.expanded);
    if (wn.hasValidValue) {
        obj.insert(QStringLiteral("value"), wn.valCur);
        obj.insert(QStringLiteral("min"), wn.valMin);
        obj.insert(QStringLiteral("max"), wn.valMax);
        if (wn.meta.role == ATSPI_ROLE_SCROLL_BAR) {
            obj.insert(QStringLiteral("orientation"),
                       wn.meta.vertical ? QStringLiteral("vertical") : QStringLiteral("horizontal"));
        }
    }
    if (!wn.actions.isEmpty()) {
        QJsonArray actArr;
        for (const auto &a : wn.actions) {
            if (!isHousekeepingAction(a))
                actArr.append(a);
        }
        if (!actArr.isEmpty())
            obj.insert(QStringLiteral("actions"), actArr);
    }
    if (wn.hasBounds)
        obj.insert(QStringLiteral("bounds"), wn.bounds);
    return obj;
}

const WalkedNode *findUniqueControlById(const TreeScan &scan, const QString &id, QString &error) {
    if (id.isEmpty()) {
        error = QStringLiteral("Missing control id.");
        return nullptr;
    }
    const WalkedNode *found = nullptr;
    int matches = 0;
    for (const auto &wn : scan.nodes) {
        if (wn.id == id) {
            found = &wn;
            ++matches;
        }
    }
    if (matches == 0) {
        error = QStringLiteral("Control no longer exists or changed. Read the window again.");
        return nullptr;
    }
    if (matches > 1) {
        error = QStringLiteral("Control id is ambiguous.");
        return nullptr;
    }
    return found;
}

bool verifyOptionalExpectations(
    const PinnedTarget &pinned,
    const TreeScan &scan,
    const WalkedNode *control,
    const QJsonObject &arguments,
    QString &error) {
    if (arguments.contains(QStringLiteral("snapshot"))) {
        const auto expectedSnap = arguments[QStringLiteral("snapshot")].toString();
        if (expectedSnap.isEmpty() || expectedSnap != computeSnapshotDigest(pinned, scan)) {
            error = QStringLiteral("Window state changed since snapshot. Read the window again.");
            return false;
        }
    }
    if (control && arguments.contains(QStringLiteral("expected_name"))) {
        if (control->meta.displayName() != arguments[QStringLiteral("expected_name")].toString()) {
            error = QStringLiteral("Control name changed.");
            return false;
        }
    }
    if (control && arguments.contains(QStringLiteral("expected_role"))) {
        if (control->meta.roleName != arguments[QStringLiteral("expected_role")].toString()) {
            error = QStringLiteral("Control role changed.");
            return false;
        }
    }
    return true;
}

QJsonObject handleRead(const PinnedTarget &pinned, const AtspiWindowMatch &winMatch, const QJsonObject &arguments) {
    const auto query = arguments[QStringLiteral("query")].toString().trimmed();
    if (query.size() > 256)
        return fail(QStringLiteral("Query is too long."));
    const int maxControls = std::clamp(arguments[QStringLiteral("max_controls")].toInt(120), 1, 300);
    const int maxText = std::clamp(arguments[QStringLiteral("max_text")].toInt(16000), 256, 30000);

    QStringList terms;
    if (!query.isEmpty()) {
        for (const auto &part : normalizeQueryText(query).split(QLatin1Char('|'), Qt::SkipEmptyParts)) {
            const auto t = part.trimmed();
            if (!t.isEmpty())
                terms.append(t);
        }
    }

    TreeScan scan;
    QString scanErr;
    if (!scanWindowTree(pinned, winMatch, true, 1500, scan, scanErr))
        return fail(scanErr);

    QString recheckErr;
    if (!recheckTarget(pinned, recheckErr))
        return fail(recheckErr);

    QStringList textPieces;
    int textChars = 0;
    bool truncated = scan.truncated;
    for (const auto &wn : scan.nodes) {
        if (textChars >= maxText) {
            truncated = true;
            break;
        }
        QString piece;
        if (wn.collectAsEditableText) {
            piece = readFieldContent(wn.node.get(), wn.meta, winMatch.toolkit, std::min(4000, maxText - textChars)).trimmed();
        } else if (wn.collectAsStaticText) {
            if (wn.meta.hasTextIface)
                piece = readTextContent(wn.node.get(), std::min(2000, maxText - textChars)).trimmed();
            if (piece.isEmpty())
                piece = wn.meta.name;
        }
        if (!piece.isEmpty() && (textPieces.isEmpty() || textPieces.last() != piece)) {
            textPieces.append(piece);
            textChars += piece.size() + 1;
        }
    }

    QJsonArray controls;
    for (const auto &wn : scan.nodes) {
        if (!wn.includeInControls)
            continue;
        if (!matchesQuery(wn, winMatch.toolkit, terms))
            continue;
        if (controls.size() >= maxControls) {
            truncated = true;
            break;
        }
        // Asking for a single field by its id returns everything in it, so a long text can be checked.
        controls.append(serializeControl(wn, winMatch.toolkit, wn.id == query ? int(WindowDriver::longestText) : 1000));
    }

    if (!recheckTarget(pinned, recheckErr))
        return fail(recheckErr);

    QString text = textPieces.join(QLatin1Char('\n'));
    if (arguments[QStringLiteral("whole_page")].toBool()) {
        const auto document = std::find_if(scan.nodes.begin(), scan.nodes.end(), [](const WalkedNode &wn) {
            return wn.meta.role == ATSPI_ROLE_DOCUMENT_WEB && wn.meta.visible && wn.meta.showing;
        });
        if (document != scan.nodes.end())
            text = WebField::page(document->node.get(), maxText);
    }
    if (text.size() > maxText) {
        text = text.left(maxText);
        truncated = true;
    }

    QJsonValue focusedVal = QJsonValue::Null;
    if (!scan.ambiguousFocus && scan.focusedIndex >= 0 && scan.focusedIndex < static_cast<int>(scan.nodes.size())) {
        const auto &fn = scan.nodes[scan.focusedIndex];
        focusedVal = QJsonObject{
            {"id", fn.id},
            {"name", fn.meta.displayName()},
            {"role", fn.meta.roleName},
            {"editable", isSafeEditableField(fn.meta, winMatch.toolkit)},
        };
    }

    return {
        {"ok", true},
        {"snapshot", computeSnapshotDigest(pinned, scan)},
        {"window", pinned.summary()},
        {"toolkit", winMatch.toolkit},
        {"focused", focusedVal},
        {"controls", controls},
        {"text", text},
        {"truncated", truncated},
    };
}

// Focusing a field wakes the input method, which the desktop reports as someone typing.
bool grabFocus(AtspiAccessible *node) {
    const auto component = gRef(atspi_accessible_get_component_iface(node));
    GErrorGuard gerr;
    const OwnInput input;
    return component && atspi_component_grab_focus(component.get(), gerr.slot()) && !gerr.failed();
}

QJsonObject handleClick(const PinnedTarget &pinned, const AtspiWindowMatch &winMatch, const QJsonObject &arguments) {
    const auto id = arguments[QStringLiteral("id")].toString().trimmed();
    if (id.isEmpty())
        return fail(QStringLiteral("computer_click requires a control id."));

    TreeScan scan;
    QString err;
    if (!scanWindowTree(pinned, winMatch, false, 1500, scan, err))
        return fail(err);

    const auto *target = findUniqueControlById(scan, id, err);
    if (!target)
        return fail(err);
    if (!verifyOptionalExpectations(pinned, scan, target, arguments, err))
        return fail(err);

    if (isWindowRole(target->meta.role) || target->meta.role == ATSPI_ROLE_MENU_BAR)
        return fail(QStringLiteral("Choose a control inside the window."));
    if (isSecretOrMaskedNode(target->meta, winMatch.toolkit) || target->meta.role == ATSPI_ROLE_TERMINAL)
        return fail(QStringLiteral("Control is protected."));
    if (!isNodeEnabled(target->meta, winMatch.toolkit) || !target->meta.visible || !target->meta.showing)
        return fail(QStringLiteral("Control is not enabled and visible."));

    GErrorGuard gerr;
    if (static_cast<qint64>(atspi_accessible_get_process_id(target->node.get(), gerr.slot())) != pinned.pid
        || gerr.failed()) {
        return fail(QStringLiteral("Control process mismatch."));
    }

    const int actionIdx = chooseSemanticClickAction(target->actions);
    if (!recheckTarget(pinned, err))
        return fail(err);

    if (actionIdx >= 0) {
        const auto act = gRef(atspi_accessible_get_action_iface(target->node.get()));
        if (!act)
            return fail(QStringLiteral("Control action interface is unavailable."));
        const gboolean ok = atspi_action_do_action(act.get(), actionIdx, gerr.slot());
        if (!ok || gerr.failed())
            return fail(QStringLiteral("Semantic click failed."));
        return {{"ok", true}, {"id", id}, {"action", target->actions[actionIdx]}};
    }

    if (target->meta.selectable) {
        if (auto parent = gRef(atspi_accessible_get_parent(target->node.get(), gerr.slot()))) {
            if (auto sel = gRef(atspi_accessible_get_selection_iface(parent.get()))) {
                const int idx = atspi_accessible_get_index_in_parent(target->node.get(), gerr.slot());
                if (!gerr.failed() && idx >= 0 && atspi_selection_select_child(sel.get(), idx, gerr.slot())
                    && !gerr.failed()) {
                    return {{"ok", true}, {"id", id}, {"action", QStringLiteral("select")}};
                }
            }
        }
    }

    if (isSafeEditableField(target->meta, winMatch.toolkit) && target->meta.focusable) {
        if (grabFocus(target->node.get()))
            return {{"ok", true}, {"id", id}, {"action", QStringLiteral("focus")}};
    }

    return fail(QStringLiteral("Control does not support semantic click."));
}

QJsonObject pasteIntoField(const PinnedTarget &pinned, const QString &toolkit, const WalkedNode &target,
                           const NodeMeta &meta, const QString &text, bool replace) {
    auto *node = target.node.get();
    QString error;
    const auto press = [&](const QString &mods, const QString &key) {
        return recheckTarget(pinned, error) && WindowDriver::focusedField(node, toolkit)
            && WindowDriver::pressKey(pinned.address, pinned.pid, mods, key);
    };
    if (!WebField::insert(node, text, replace, press, &error))
        return fail(error);
    int caret = -1;
    int length = -1;
    readFieldContent(node, meta, toolkit, 1024 * 1024, &caret, &length);
    QJsonObject result{{"ok", true}, {"id", target.id}, {"length", length}};
    if (caret >= 0)
        result.insert(QStringLiteral("caret"), caret);
    return result;
}

QJsonObject typeIntoWebField(const PinnedTarget &pinned, const AtspiWindowMatch &winMatch, const WalkedNode &target,
                             const QJsonObject &arguments, const QString &text, bool replace) {
    auto *node = target.node.get();
    GErrorGuard gerr;
    int caret = -1;
    int length = -1;
    const auto before = readFieldContent(node, target.meta, winMatch.toolkit, 1024 * 1024, &caret, &length);
    if (length < 0)
        return fail(QStringLiteral("Could not inspect text field contents."));
    if (arguments.contains(QStringLiteral("expected_length")) && arguments[QStringLiteral("expected_length")].toInt(-1) != length)
        return fail(QStringLiteral("Field length changed before typing."));
    if (arguments.contains(QStringLiteral("expected_text")) && arguments[QStringLiteral("expected_text")].toString() != before)
        return fail(QStringLiteral("Field contents changed before typing."));
    if (caret >= 0 && target.meta.focused && arguments.contains(QStringLiteral("expected_caret"))
        && arguments[QStringLiteral("expected_caret")].toInt(-1) != caret)
        return fail(QStringLiteral("Field caret changed before typing."));
    const bool empty = isEmptyEditorText(target.meta, before);
    if (replace && !empty && !arguments.contains(QStringLiteral("expected_text")))
        return fail(QStringLiteral("replace requires expected_text when the field is non-empty."));
    if (!replace) {
        const auto readable = gRef(atspi_accessible_get_text_iface(node));
        if (!readable || atspi_text_get_n_selections(readable.get(), gerr.slot()) != 0 || gerr.failed())
            return fail(QStringLiteral("Refusing to insert while text is selected."));
    }
    if (!target.meta.focused) {
        if (!grabFocus(node))
            return fail(QStringLiteral("Could not focus target text field."));
        for (int attempt = 0; attempt < 20 && !WindowDriver::focusedField(node); ++attempt)
            QThread::msleep(50);
        if (!empty && !replace && !WindowDriver::pressKey(pinned.address, pinned.pid, "CTRL", "End"))
            return fail(QStringLiteral("Could not focus target text field."));
    }
    const auto fresh = inspectNode(node);
    if (fresh.displayName() != target.meta.displayName() || fresh.role != target.meta.role
        || fresh.accessibleId != target.meta.accessibleId)
        return fail(QStringLiteral("Target field changed before typing."));
    return pasteIntoField(pinned, winMatch.toolkit, target, fresh, text, replace && !empty);
}

QJsonObject handleType(const PinnedTarget &pinned, const AtspiWindowMatch &winMatch, const QJsonObject &arguments) {
    if (!arguments[QStringLiteral("text")].isString())
        return fail(QStringLiteral("computer_type requires text."));
    const auto text = arguments[QStringLiteral("text")].toString();
    const auto utf8 = text.toUtf8();
    if (text.isEmpty() || text.size() > WindowDriver::longestText)
        return fail(QStringLiteral("Pass between 1 and %1 characters of text.").arg(WindowDriver::longestText));

    const bool replace = arguments[QStringLiteral("replace")].toBool(false);
    const auto id = arguments[QStringLiteral("id")].toString().trimmed();

    TreeScan scan;
    QString err;
    if (!scanWindowTree(pinned, winMatch, false, 1500, scan, err))
        return fail(err);

    const WalkedNode *target = nullptr;
    if (!id.isEmpty()) {
        target = findUniqueControlById(scan, id, err);
        if (!target)
            return fail(err);
    } else {
        if (scan.ambiguousFocus)
            return fail(QStringLiteral("Multiple controls report focus; pass a specific control id."));
        if (scan.focusedIndex < 0 || scan.focusedIndex >= static_cast<int>(scan.nodes.size()))
            return fail(QStringLiteral("No safe editable text field is focused."));
        target = &scan.nodes[scan.focusedIndex];
    }

    if (!verifyOptionalExpectations(pinned, scan, target, arguments, err))
        return fail(err);

    if (!isSafeEditableField(target->meta, winMatch.toolkit))
        return fail(QStringLiteral("Target field is not a verified safe editable text field."));

    for (QChar ch : text) {
        const ushort code = ch.unicode();
        if (code == 0 || code == 0x7f)
            return fail(QStringLiteral("Text contains disallowed control characters."));
        if (code < 0x20) {
            if (!target->meta.multiLine)
                return fail(QStringLiteral("Control characters are not allowed in single-line text fields."));
            if (ch != QLatin1Char('\n') && ch != QLatin1Char('\t'))
                return fail(QStringLiteral("Text contains disallowed control characters."));
        }
    }

    GErrorGuard gerr;
    if (static_cast<qint64>(atspi_accessible_get_process_id(target->node.get(), gerr.slot())) != pinned.pid
        || gerr.failed()) {
        return fail(QStringLiteral("Control process mismatch."));
    }

    if (isWebField(target->meta, winMatch.toolkit))
        return typeIntoWebField(pinned, winMatch, *target, arguments, text, replace);

    const auto readable = gRef(atspi_accessible_get_text_iface(target->node.get()));
    const auto editable = gRef(atspi_accessible_get_editable_text_iface(target->node.get()));
    if (!readable || !editable)
        return fail(QStringLiteral("Field does not expose editable text interface."));

    const int beforeLen = atspi_text_get_character_count(readable.get(), gerr.slot());
    if (gerr.failed() || beforeLen < 0)
        return fail(QStringLiteral("Could not inspect text field length."));

    const int beforeCaret = atspi_text_get_caret_offset(readable.get(), gerr.slot());
    if (gerr.failed() || beforeCaret < 0 || beforeCaret > beforeLen)
        return fail(QStringLiteral("Could not inspect text field caret."));

    const bool needBeforeText = arguments.contains(QStringLiteral("expected_text"))
        || (beforeLen > 0 && beforeLen <= maxEmptyCandidateLen(target->meta));
    QString beforeText;
    if (needBeforeText && beforeLen > 0) {
        beforeText = takeGString(atspi_text_get_text(readable.get(), 0, beforeLen, gerr.slot()));
        if (gerr.failed())
            return fail(QStringLiteral("Could not inspect text field contents."));
    }
    const bool placeholderOnly = beforeLen > 0 && needBeforeText && isEmptyEditorText(target->meta, beforeText);

    if (arguments.contains(QStringLiteral("expected_length"))
        && arguments[QStringLiteral("expected_length")].toInt(-1) != beforeLen) {
        return fail(QStringLiteral("Field length changed before typing."));
    }
    if (arguments.contains(QStringLiteral("expected_caret"))
        && arguments[QStringLiteral("expected_caret")].toInt(-1) != beforeCaret) {
        return fail(QStringLiteral("Field caret changed before typing."));
    }
    if (arguments.contains(QStringLiteral("expected_text"))
        && beforeText != arguments[QStringLiteral("expected_text")].toString()) {
        return fail(QStringLiteral("Field contents changed before typing."));
    }

    if (!replace) {
        const int nSel = atspi_text_get_n_selections(readable.get(), gerr.slot());
        if (gerr.failed() || nSel != 0)
            return fail(QStringLiteral("Refusing to insert while text is selected."));
    } else if (beforeLen > 0 && !placeholderOnly && !arguments.contains(QStringLiteral("expected_text"))) {
        return fail(QStringLiteral("replace requires expected_text when the field is non-empty."));
    }

    bool grabbedFocus = false;
    if (!target->meta.focused && target->meta.focusable && gRef(atspi_accessible_get_component_iface(target->node.get()))) {
        grabbedFocus = grabFocus(target->node.get());
        if (!grabbedFocus)
            return fail(QStringLiteral("Could not focus target text field."));
    }

    // Re-check node metadata, focus, target window, and executable immediately before writing.
    const auto freshMeta = inspectNode(target->node.get());
    if (!isSafeEditableField(freshMeta, winMatch.toolkit)
        || freshMeta.role != target->meta.role
        || freshMeta.displayName() != target->meta.displayName()
        || freshMeta.placeholder != target->meta.placeholder
        || freshMeta.description != target->meta.description
        || freshMeta.labelFromRelation != target->meta.labelFromRelation
        || freshMeta.accessibleId != target->meta.accessibleId
        || freshMeta.multiLine != target->meta.multiLine) {
        return fail(QStringLiteral("Target field changed before typing."));
    }
    if (id.isEmpty() && !freshMeta.focused)
        return fail(QStringLiteral("Focused field changed before typing."));
    if (!recheckTarget(pinned, err))
        return fail(err);

    const int liveLen = atspi_text_get_character_count(readable.get(), gerr.slot());
    const int liveCaret = atspi_text_get_caret_offset(readable.get(), gerr.slot());
    const bool placeholderClearedOnFocus = grabbedFocus && placeholderOnly && liveLen == 0 && liveCaret == 0;
    if (gerr.failed()
        || (!placeholderClearedOnFocus && (liveLen != beforeLen || (!replace && liveCaret != beforeCaret)))) {
        return fail(QStringLiteral("Text field changed before write."));
    }

    const int addedChars = static_cast<int>(g_utf8_strlen(utf8.constData(), utf8.size()));
    bool writeOk = false;
    if (replace) {
        writeOk = atspi_editable_text_set_text_contents(editable.get(), utf8.constData(), gerr.slot()) != FALSE
            && !gerr.failed();
    } else {
        writeOk = atspi_editable_text_insert_text(
                      editable.get(), liveCaret, utf8.constData(), utf8.size(), gerr.slot()) != FALSE
            && !gerr.failed();
    }
    if (!writeOk) {
        if (atspi_text_get_character_count(readable.get(), gerr.slot()) != liveLen || gerr.failed()
            || (!replace && (atspi_text_get_caret_offset(readable.get(), gerr.slot()) != liveCaret || gerr.failed())))
            return fail(QStringLiteral("Text insertion could not be verified."));
        // Rune before anomalyco/rune#13004 lists fields as editable and then refuses the edit.
        for (int attempt = 0; attempt < 20 && !WindowDriver::focusedField(target->node.get(), winMatch.toolkit); ++attempt)
            QThread::msleep(50);
        return pasteIntoField(pinned, winMatch.toolkit, *target, freshMeta, text, replace && liveLen > 0);
    }

    // Some toolkits accept an edit now and apply it a frame later.
    int afterLen = atspi_text_get_character_count(readable.get(), gerr.slot());
    for (int attempt = 0; attempt < 20 && !gerr.failed() && afterLen == liveLen && !(replace && liveLen == addedChars); ++attempt) {
        QThread::msleep(50);
        afterLen = atspi_text_get_character_count(readable.get(), gerr.slot());
    }
    int afterCaret = atspi_text_get_caret_offset(readable.get(), gerr.slot());
    const bool normalInsert = !replace && afterLen == liveLen + addedChars;
    bool ghostClearedInsert = false;
    if (!replace && placeholderOnly && !placeholderClearedOnFocus) {
        if (afterLen == addedChars) {
            const auto afterText = takeGString(atspi_text_get_text(readable.get(), 0, afterLen, gerr.slot()));
            ghostClearedInsert = !gerr.failed() && afterText == text;
        } else if (afterLen == addedChars + 1 && stripEmptyEditorText(beforeText).isEmpty()) {
            const auto afterText = takeGString(atspi_text_get_text(readable.get(), 0, afterLen, gerr.slot()));
            ghostClearedInsert = !gerr.failed() && afterText == text + QLatin1Char('\n');
        }
    }
    if (!replace && !gerr.failed() && normalInsert && afterCaret == liveCaret) {
        if (atspi_text_set_caret_offset(readable.get(), liveCaret + addedChars, gerr.slot()) && !gerr.failed())
            afterCaret = liveCaret + addedChars;
    } else if (ghostClearedInsert && !gerr.failed() && afterCaret == 0) {
        if (atspi_text_set_caret_offset(readable.get(), addedChars, gerr.slot()) && !gerr.failed())
            afterCaret = addedChars;
    }

    const bool verified = replace ? (afterLen == addedChars) : (normalInsert || ghostClearedInsert);
    if (!verified)
        return fail(QStringLiteral("Text insertion could not be verified."));

    return {
        {"ok", true},
        {"id", target->id},
        {"caret", afterCaret},
        {"length", afterLen},
    };
}

QString luaEscapeBytes(const QString &value) {
    const auto utf8 = value.toUtf8();
    QString out;
    out.reserve(utf8.size() * 4 + 2);
    out.append(QLatin1Char('"'));
    for (unsigned char byte : utf8) {
        if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z')
            || (byte >= '0' && byte <= '9') || byte == '_' || byte == '-' || byte == '.' || byte == ' ') {
            out.append(QLatin1Char(static_cast<char>(byte)));
        } else {
            out.append(QStringLiteral("\\%1").arg(static_cast<int>(byte), 3, 10, QLatin1Char('0')));
        }
    }
    out.append(QLatin1Char('"'));
    return out;
}

QString normalizeHyprKey(const QString &raw) {
    const auto k = raw.trimmed().toLower();
    if (k == QStringLiteral("return") || k == QStringLiteral("enter"))
        return QStringLiteral("Return");
    if (k == QStringLiteral("escape") || k == QStringLiteral("esc"))
        return QStringLiteral("Escape");
    if (k == QStringLiteral("tab"))
        return QStringLiteral("Tab");
    if (k == QStringLiteral("space"))
        return QStringLiteral("space");
    if (k == "=")
        return QStringLiteral("equal");
    if (k == "-")
        return QStringLiteral("minus");
    if (k == "+")
        return QStringLiteral("KP_Add");
    if (k == "*")
        return QStringLiteral("KP_Multiply");
    if (k == "/")
        return QStringLiteral("KP_Divide");
    if (k == QStringLiteral("backspace"))
        return QStringLiteral("BackSpace");
    if (k == QStringLiteral("delete") || k == QStringLiteral("del"))
        return QStringLiteral("Delete");
    if (k == QStringLiteral("up"))
        return QStringLiteral("Up");
    if (k == QStringLiteral("down"))
        return QStringLiteral("Down");
    if (k == QStringLiteral("left"))
        return QStringLiteral("Left");
    if (k == QStringLiteral("right"))
        return QStringLiteral("Right");
    if (k == QStringLiteral("home"))
        return QStringLiteral("Home");
    if (k == QStringLiteral("end"))
        return QStringLiteral("End");
    if (k == QStringLiteral("page_up") || k == QStringLiteral("pageup"))
        return QStringLiteral("Prior");
    if (k == QStringLiteral("page_down") || k == QStringLiteral("pagedown"))
        return QStringLiteral("Next");
    static const QRegularExpression singleAlphaNum(QStringLiteral(R"(\A[a-z0-9]\z)"));
    if (singleAlphaNum.match(k).hasMatch())
        return k;
    static const QRegularExpression fnKey(QStringLiteral(R"(\Af([1-9]|1[0-2])\z)"));
    if (fnKey.match(k).hasMatch())
        return QStringLiteral("F") + k.mid(1);
    return {};
}

QJsonObject handleKey(const PinnedTarget &pinned, const AtspiWindowMatch &winMatch, const QJsonObject &arguments, bool blind) {
    const auto keyName = normalizeHyprKey(arguments[QStringLiteral("key")].toString());
    if (keyName.isEmpty())
        return fail(QStringLiteral("Unsupported or invalid key name."));

    QStringList mods;
    bool hasCtrl = false;
    bool hasAlt = false;
    bool hasShift = false;
    if (arguments.contains(QStringLiteral("modifiers"))) {
        if (!arguments[QStringLiteral("modifiers")].isArray())
            return fail(QStringLiteral("modifiers must be an array."));
        for (const auto &item : arguments[QStringLiteral("modifiers")].toArray()) {
            const auto m = item.toString().trimmed().toLower();
            if (m == QStringLiteral("ctrl") || m == QStringLiteral("control")) {
                if (!hasCtrl) {
                    mods.append(QStringLiteral("CTRL"));
                    hasCtrl = true;
                }
            } else if (m == QStringLiteral("shift")) {
                if (!hasShift) {
                    mods.append(QStringLiteral("SHIFT"));
                    hasShift = true;
                }
            } else if (m == QStringLiteral("alt") || m == QStringLiteral("option")) {
                if (!hasAlt) {
                    mods.append(QStringLiteral("ALT"));
                    hasAlt = true;
                }
            } else {
                // Super/Meta and unknown modifiers are blocked to prevent compositor-global shortcuts.
                return fail(QStringLiteral("Modifier is not permitted for window-targeted keys."));
            }
        }
    }

    if ((hasAlt && keyName == QStringLiteral("F4"))
        || (hasCtrl && hasAlt && (keyName == QStringLiteral("Delete") || keyName == QStringLiteral("BackSpace")))) {
        return fail(QStringLiteral("Key combination is blocked."));
    }

    TreeScan scan;
    QString err;
    if (!blind && !scanWindowTree(pinned, winMatch, false, 1200, scan, err))
        return fail(err);
    if (!blind && !hasFocusedControl(scan) && scan.truncated && !scan.focusChecked) {
        TreeScan showing;
        showing.truncated = true;
        if (!rescanShowing(pinned, winMatch, 1200, showing, err))
            return fail(err);
        if (!hasFocusedControl(showing))
            return fail(QStringLiteral("Could not check which field has focus. Click a control first."));
    }

    if (!blind && !verifyOptionalExpectations(pinned, scan, nullptr, arguments, err))
        return fail(err);
    QString liveTitle;
    if (!recheckTargetLive(pinned, &liveTitle, &err))
        return fail(err);

    // Atomic compositor-side verification + window-scoped key delivery in one Hyprland Lua eval.
    const auto lua = QStringLiteral(
                         "local w=hl.get_window('address:%1'); "
                         "local a=hl.get_active_window(); "
                         "assert(w and a and w==a and w.pid==%2 and w.class==%3 and w.title==%4); "
                         "hl.dispatch(hl.dsp.send_shortcut({mods='%5', key='%6', window=w}))")
                         .arg(pinned.address)
                         .arg(pinned.pid)
                         .arg(luaEscapeBytes(pinned.windowClass))
                         .arg(luaEscapeBytes(liveTitle))
                         .arg(mods.join(QLatin1Char(' ')))
                         .arg(keyName);

    const OwnInput input;
    QByteArray out;
    if (!runHyprctl({QStringLiteral("eval"), lua}, out, err, 600) || out != "ok") {
        return fail(err.isEmpty() ? QStringLiteral("Targeted key delivery failed.") : err);
    }

    return {{"ok", true}, {"key", keyName}, {"modifiers", QJsonArray::fromStringList(mods)}};
}

bool scrollBarMatchesAxis(const WalkedNode &wn, bool vertical) {
    if (wn.meta.role != ATSPI_ROLE_SCROLL_BAR || !wn.hasValidValue)
        return false;
    if (!wn.meta.visible || !wn.meta.showing)
        return false;
    if (wn.meta.vertical != wn.meta.horizontal)
        return vertical ? wn.meta.vertical : wn.meta.horizontal;
    if (wn.hasBounds) {
        const int w = wn.bounds[QStringLiteral("w")].toInt();
        const int h = wn.bounds[QStringLiteral("h")].toInt();
        if (w != h)
            return vertical ? (h > w) : (w > h);
    }
    return vertical;
}

bool isDescendantOf(AtspiAccessible *candidate, AtspiAccessible *ancestor) {
    if (!candidate || !ancestor)
        return false;
    const auto *aObj = ATSPI_OBJECT(ancestor);
    if (!aObj || !aObj->path)
        return false;
    GErrorGuard err;
    g_object_ref(candidate);
    auto cur = gRef(candidate);
    for (int depth = 0; depth < 32 && cur; ++depth) {
        const auto *cObj = ATSPI_OBJECT(cur.get());
        if (cObj && cObj->path && g_strcmp0(cObj->path, aObj->path) == 0)
            return true;
        cur = gRef(atspi_accessible_get_parent(cur.get(), err.slot()));
        if (err.failed())
            break;
    }
    return false;
}

// A web page has no scroll bar to set. Moving something in it to a new spot scrolls whatever holds it.
QJsonObject scrollPage(const TreeScan &scan, const WalkedNode *wanted, const QString &direction, int amount) {
    const WalkedNode *anchor = wanted;
    const auto page = std::find_if(scan.nodes.begin(), scan.nodes.end(), [](const WalkedNode &wn) {
        return wn.meta.role == ATSPI_ROLE_DOCUMENT_WEB && wn.meta.visible && wn.meta.showing && wn.hasBounds;
    });
    if (!anchor && page != scan.nodes.end()) {
        const auto middle = [](const QJsonObject &box) {
            return QPoint(box["x"].toInt() + box["w"].toInt() / 2, box["y"].toInt() + box["h"].toInt() / 2);
        };
        // Something small near the middle is the most likely to sit inside the part that scrolls.
        const auto fit = [&](const QJsonObject &box) {
            return std::pair{box["h"].toInt() * 2 >= page->bounds["h"].toInt(), (middle(box) - middle(page->bounds)).manhattanLength()};
        };
        for (auto wn = page + 1; wn != scan.nodes.end() && wn->depth > page->depth; ++wn)
            if (wn->hasBounds && wn->meta.showing && (!anchor || fit(wn->bounds) < fit(anchor->bounds)))
                anchor = &*wn;
    }
    const auto component = anchor && anchor->hasBounds ? gRef(atspi_accessible_get_component_iface(anchor->node.get())) : gRef<AtspiComponent>(nullptr);
    if (!component)
        return fail(QStringLiteral("No semantic scrollable control found."));
    constexpr int notch = 100;
    const int distance = direction == QStringLiteral("down") || direction == QStringLiteral("right") ? -notch * amount : notch * amount;
    const bool vertical = direction == QStringLiteral("up") || direction == QStringLiteral("down");
    const int x = anchor->bounds["x"].toInt(), y = anchor->bounds["y"].toInt();
    GErrorGuard err;
    atspi_component_scroll_to_point(component.get(), ATSPI_COORD_TYPE_WINDOW, vertical ? x : x + distance, vertical ? y + distance : y, err.slot());
    for (int attempt = 0; !err.failed() && attempt < 10; ++attempt) {
        QJsonObject now;
        if (readBounds(anchor->node.get(), now) && (now["x"].toInt() != x || now["y"].toInt() != y))
            return {{"ok", true}, {"direction", direction}};
        QThread::msleep(30);
    }
    return fail(QStringLiteral("The page didn't move. It may already be at the end."));
}

QJsonObject handleScroll(const PinnedTarget &pinned, const AtspiWindowMatch &winMatch, const QJsonObject &arguments) {
    const auto dir = arguments[QStringLiteral("direction")].toString().trimmed().toLower();
    if (dir != QStringLiteral("up") && dir != QStringLiteral("down")
        && dir != QStringLiteral("left") && dir != QStringLiteral("right")) {
        return fail(QStringLiteral("direction must be up, down, left, or right."));
    }
    const bool vertical = (dir == QStringLiteral("up") || dir == QStringLiteral("down"));
    const bool forward = (dir == QStringLiteral("down") || dir == QStringLiteral("right"));
    const int amount = arguments.contains(QStringLiteral("amount"))
        ? arguments[QStringLiteral("amount")].toInt(-1)
        : 3;
    if (amount < 1 || amount > 50)
        return fail(QStringLiteral("amount must be an integer from 1 to 50."));

    TreeScan scan;
    QString err;
    if (!scanWindowTree(pinned, winMatch, false, 1500, scan, err))
        return fail(err);

    const WalkedNode *explicitTarget = nullptr;
    const auto id = arguments[QStringLiteral("id")].toString().trimmed();
    if (!id.isEmpty()) {
        explicitTarget = findUniqueControlById(scan, id, err);
        if (!explicitTarget)
            return fail(err);
    }
    if (!verifyOptionalExpectations(pinned, scan, explicitTarget, arguments, err))
        return fail(err);

    const WalkedNode *scrollBar = nullptr;
    if (explicitTarget && scrollBarMatchesAxis(*explicitTarget, vertical)) {
        scrollBar = explicitTarget;
    } else if (explicitTarget) {
        std::vector<const WalkedNode *> matching;
        for (const auto &wn : scan.nodes) {
            if (scrollBarMatchesAxis(wn, vertical) && isDescendantOf(wn.node.get(), explicitTarget->node.get()))
                matching.push_back(&wn);
        }
        if (matching.size() == 1)
            scrollBar = matching[0];
        else if (matching.size() > 1)
            return fail(QStringLiteral("Multiple scroll bars match that container; pass a specific scroll bar id."));
    } else {
        std::vector<const WalkedNode *> matching;
        for (const auto &wn : scan.nodes) {
            if (scrollBarMatchesAxis(wn, vertical))
                matching.push_back(&wn);
        }
        if (matching.size() == 1)
            scrollBar = matching[0];
        else if (matching.size() > 1)
            return fail(QStringLiteral("Multiple scroll bars exist; pass a specific control id."));
    }

    if (!recheckTarget(pinned, err))
        return fail(err);

    GErrorGuard gerr;
    if (scrollBar) {
        if (!isNodeEnabled(scrollBar->meta, winMatch.toolkit))
            return fail(QStringLiteral("Scroll bar is disabled."));
        const auto val = gRef(atspi_accessible_get_value_iface(scrollBar->node.get()));
        if (!val)
            return fail(QStringLiteral("Scroll bar value interface is unavailable."));
        const double step = scrollBar->valInc > 0.0
            ? scrollBar->valInc
            : std::max(1.0, (scrollBar->valMax - scrollBar->valMin) * 0.1);
        const double delta = (forward ? 1.0 : -1.0) * step * static_cast<double>(amount);
        const double desired = std::clamp(scrollBar->valCur + delta, scrollBar->valMin, scrollBar->valMax);
        const gboolean ok = atspi_value_set_current_value(val.get(), desired, gerr.slot());
        if (!ok || gerr.failed())
            return fail(QStringLiteral("Semantic scroll failed."));
        const double updated = atspi_value_get_current_value(val.get(), gerr.slot());
        return {
            {"ok", true},
            {"id", scrollBar->id},
            {"direction", dir},
            {"value", gerr.failed() ? desired : updated},
            {"min", scrollBar->valMin},
            {"max", scrollBar->valMax},
        };
    }

    if (winMatch.toolkit == QStringLiteral("Chromium"))
        return scrollPage(scan, explicitTarget, dir, amount);

    if (explicitTarget && explicitTarget->meta.hasComponentIface) {
        if (auto comp = gRef(atspi_accessible_get_component_iface(explicitTarget->node.get()))) {
            const AtspiScrollType st = dir == QStringLiteral("up")
                ? ATSPI_SCROLL_TOP_EDGE
                : dir == QStringLiteral("down") ? ATSPI_SCROLL_BOTTOM_EDGE
                : dir == QStringLiteral("left") ? ATSPI_SCROLL_LEFT_EDGE
                                                : ATSPI_SCROLL_RIGHT_EDGE;
            if (atspi_component_scroll_to(comp.get(), st, gerr.slot()) && !gerr.failed())
                return {{"ok", true}, {"id", explicitTarget->id}, {"direction", dir}};
        }
    }

    return fail(QStringLiteral("No semantic scrollable control found."));
}

QString normalizeMenuLabel(const QString &raw) {
    QString s = raw;
    s.remove(QLatin1Char('&'));
    s.remove(QLatin1Char('_'));
    s.replace(QStringLiteral("…"), QStringLiteral("..."));
    return s.simplified().toLower();
}

void collectMenuBars(AtspiAccessible *node, std::vector<Accessible> &bars, const QDeadlineTimer &deadline, int &budget, int depth) {
    if (!node || deadline.hasExpired() || --budget < 0 || depth > 20)
        return;
    atspi_accessible_clear_cache_single(node);
    GErrorGuard err;
    const auto role = atspi_accessible_get_role(node, err.slot());
    if (err.failed() || role == ATSPI_ROLE_INVALID)
        return;
    if (role == ATSPI_ROLE_MENU_BAR) {
        g_object_ref(node);
        bars.push_back(gRef(node));
        return;
    }
    const int count = atspi_accessible_get_child_count(node, err.slot());
    for (int i = 0; i < count && budget > 0 && !deadline.hasExpired(); ++i) {
        if (auto child = gRef(atspi_accessible_get_child_at_index(node, i, err.slot())))
            collectMenuBars(child.get(), bars, deadline, budget, depth + 1);
    }
}

bool isMenuItemRole(AtspiRole role) {
    return role == ATSPI_ROLE_MENU || role == ATSPI_ROLE_MENU_ITEM
        || role == ATSPI_ROLE_CHECK_MENU_ITEM || role == ATSPI_ROLE_RADIO_MENU_ITEM
        || role == ATSPI_ROLE_PUSH_BUTTON_MENU;
}

void collectDirectMenuItems(AtspiAccessible *container, std::vector<Accessible> &items, int depth = 0) {
    if (!container || depth > 3)
        return;
    atspi_accessible_clear_cache_single(container);
    GErrorGuard err;
    const int count = atspi_accessible_get_child_count(container, err.slot());
    if (err.failed() || count <= 0)
        return;
    for (int i = 0; i < count && i < 120; ++i) {
        auto child = gRef(atspi_accessible_get_child_at_index(container, i, err.slot()));
        if (!child)
            continue;
        atspi_accessible_clear_cache_single(child.get());
        const auto role = atspi_accessible_get_role(child.get(), err.slot());
        if (err.failed())
            continue;
        if (isMenuItemRole(role)) {
            items.push_back(std::move(child));
        } else if (role == ATSPI_ROLE_POPUP_MENU || role == ATSPI_ROLE_PANEL || role == ATSPI_ROLE_FILLER) {
            collectDirectMenuItems(child.get(), items, depth + 1);
        }
    }
}

QJsonObject handleMenu(const PinnedTarget &pinned, const AtspiWindowMatch &winMatch, const QJsonObject &arguments) {
    const auto pathArr = arguments[QStringLiteral("path")].toArray();
    if (pathArr.isEmpty() || pathArr.size() > 16)
        return fail(QStringLiteral("computer_menu requires a non-empty path array (1..16 items)."));

    QStringList path;
    for (const auto &v : pathArr) {
        const auto item = v.toString().simplified();
        if (item.isEmpty() || item.size() > 200)
            return fail(QStringLiteral("Each menu path segment must be a non-empty string."));
        path.append(item);
    }

    TreeScan scan;
    QString err;
    if (!scanWindowTree(pinned, winMatch, false, 1200, scan, err))
        return fail(err);

    if (!verifyOptionalExpectations(pinned, scan, nullptr, arguments, err))
        return fail(err);

    std::vector<Accessible> containers;
    QDeadlineTimer menuDeadline(1000);
    int menuBudget = 500;
    collectMenuBars(winMatch.window.get(), containers, menuDeadline, menuBudget, 0);
    if (containers.empty())
        return fail(QStringLiteral("Window does not expose a menu bar."));

    Accessible current{nullptr, g_object_unref};
    for (int level = 0; level < path.size(); ++level) {
        const auto wanted = normalizeMenuLabel(path[level]);
        std::vector<Accessible> items;
        if (level == 0) {
            for (const auto &bar : containers)
                collectDirectMenuItems(bar.get(), items);
        } else {
            collectDirectMenuItems(current.get(), items);
        }

        std::vector<Accessible> matches;
        for (auto &item : items) {
            const auto meta = inspectNode(item.get());
            if (meta.defunct)
                continue;
            if (normalizeMenuLabel(meta.displayName()) == wanted)
                matches.push_back(std::move(item));
        }

        if (matches.empty())
            return fail(QStringLiteral("Menu item '%1' was not found.").arg(path[level]));
        if (matches.size() > 1)
            return fail(QStringLiteral("Menu item '%1' is ambiguous.").arg(path[level]));

        current = std::move(matches[0]);
        const auto meta = inspectNode(current.get());
        if (!isNodeEnabled(meta, winMatch.toolkit))
            return fail(QStringLiteral("Menu item '%1' is disabled.").arg(path[level]));
        if (isProtectedName(meta.displayName()))
            return fail(QStringLiteral("Menu item is protected."));
    }

    const auto leafMeta = inspectNode(current.get());
    const auto acts = actionNames(current.get());
    const int actIdx = chooseSemanticClickAction(acts);
    if (actIdx < 0)
        return fail(QStringLiteral("Menu item does not support semantic invocation."));

    GErrorGuard gerr;
    if (static_cast<qint64>(atspi_accessible_get_process_id(current.get(), gerr.slot())) != pinned.pid
        || gerr.failed()) {
        return fail(QStringLiteral("Menu item process mismatch."));
    }
    if (!recheckTarget(pinned, err))
        return fail(err);

    const auto act = gRef(atspi_accessible_get_action_iface(current.get()));
    if (!act || !atspi_action_do_action(act.get(), actIdx, gerr.slot()) || gerr.failed())
        return fail(QStringLiteral("Failed to invoke menu item."));

    return {
        {"ok", true},
        {"path", QJsonArray::fromStringList(path)},
        {"id", stableControlId(pinned, leafMeta, {})},
        {"action", acts[actIdx]},
    };
}

QJsonObject handleHighlight(const PinnedTarget &pinned, const AtspiWindowMatch &winMatch, const QJsonObject &arguments) {
    const auto id = arguments[QStringLiteral("id")].toString().trimmed();
    if (id.isEmpty())
        return fail(QStringLiteral("computer_highlight requires a control id."));

    TreeScan scan;
    QString err;
    if (!scanWindowTree(pinned, winMatch, false, 1500, scan, err))
        return fail(err);

    const auto *target = findUniqueControlById(scan, id, err);
    if (!target)
        return fail(err);
    if (!verifyOptionalExpectations(pinned, scan, target, arguments, err))
        return fail(err);

    if (isWindowRole(target->meta.role) || target->meta.role == ATSPI_ROLE_MENU_BAR)
        return fail(QStringLiteral("Choose a visible control inside the window."));
    if (isSecretOrMaskedNode(target->meta, winMatch.toolkit) || target->meta.role == ATSPI_ROLE_TERMINAL)
        return fail(QStringLiteral("Control is protected."));
    if (!target->meta.visible || !target->meta.showing || !target->hasBounds)
        return fail(QStringLiteral("Control does not have visible bounds."));

    const int rx = target->bounds[QStringLiteral("x")].toInt();
    const int ry = target->bounds[QStringLiteral("y")].toInt();
    const int rw = target->bounds[QStringLiteral("w")].toInt();
    const int rh = target->bounds[QStringLiteral("h")].toInt();
    if (rw <= 0 || rh <= 0)
        return fail(QStringLiteral("Control bounds are empty."));
    if (pinned.winW > 0 && pinned.winH > 0) {
        if (rx + rw <= 0 || ry + rh <= 0 || rx >= pinned.winW || ry >= pinned.winH)
            return fail(QStringLiteral("Control is outside the visible window area."));
    }

    if (!recheckTarget(pinned, err))
        return fail(err);

    const QJsonObject screenBounds{
        {"x", pinned.winX + rx},
        {"y", pinned.winY + ry},
        {"w", rw},
        {"h", rh},
    };
    return {
        {"ok", true},
        {"id", target->id},
        {"name", target->meta.displayName()},
        {"role", target->meta.roleName},
        {"window_bounds", target->bounds},
        {"screen_bounds", screenBounds},
    };
}

} // namespace

namespace WindowDriver {

QJsonObject PinnedTarget::summary() const {
    QJsonObject obj{
        {"address", address},
        {"pid", pid},
        {"class", windowClass},
        {"title", title},
        {"executable", executable},
        {"start_time", startTime},
    };
    if (!stableId.isEmpty())
        obj.insert(QStringLiteral("stable_id"), stableId);
    return obj;
}

bool isProtectedName(const QString &raw) {
    return ::isProtectedName(raw);
}

bool isProtectedTitle(const QString &raw) {
    return ::isProtectedTitle(raw);
}

bool isTerminalName(const QString &raw) {
    return ::isTerminalName(raw);
}

QString lastingTitle(const QString &title) {
    static const QRegularExpression unreadCount(
        QStringLiteral(R"(\s*[-\x{2013}\x{2014}|\x{00B7}]?\s*\b\d+\+?\s+(?:new|unread)\s+(?:items?|messages?|notifications?)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression leadingOrnament(
        QStringLiteral(R"(^(?:[\s*\x{2022}\x{25CF}!]|\(\d+\+?\))+)"));
    QString out = title;
    out.replace(unreadCount, QString{});
    out.replace(leadingOrnament, QString{});
    return out.trimmed();
}

bool sameWindowTitle(const QString &a, const QString &b) {
    if (a == b)
        return true;
    const auto la = lastingTitle(a);
    return !la.isEmpty() && la == lastingTitle(b);
}

bool sameWindow(const QJsonObject &a, const QJsonObject &b, bool requireSameTitle) {
    if (a["window_id"].toString().isEmpty())
        return false;
    for (const auto *key : {"window_id", "desktopId", "address", "pid", "class", "initialClass",
                            "initialTitle", "start_time", "executable", "stableId", "stable_id"}) {
        if (a[key] != b[key])
            return false;
    }
    return !requireSameTitle || sameWindowTitle(a["title"].toString(), b["title"].toString());
}

bool isSafeWindowMetadata(const QJsonObject &window, QString *error, bool allowNameless) {
    QString localErr;
    const auto addrVal = window[QStringLiteral("address")];
    const auto clsVal = window[QStringLiteral("class")];
    const auto titleVal = window[QStringLiteral("title")];
    const auto address = addrVal.toString();
    const auto windowClass = clsVal.toString();
    qint64 pid = 0;
    if (!addrVal.isString() || !validAddress(address)
        || !parsePositiveInteger(window[QStringLiteral("pid")], pid) || pid <= 1
        || !clsVal.isString() || (windowClass.isEmpty() && !allowNameless)
        || !titleVal.isString()) {
        if (error)
            *error = QStringLiteral("Target window metadata is incomplete or invalid.");
        return false;
    }
    const auto myPid = static_cast<qint64>(::getpid());
    const auto parentPid = static_cast<qint64>(::getppid());
    if (pid == myPid || pid == parentPid) {
        if (error)
            *error = QStringLiteral("Could not verify target process identity.");
        return false;
    }
    if (!checkWindowSafety(window, localErr)) {
        if (error)
            *error = localErr;
        return false;
    }
    return true;
}

ProcessIdentity verifyProcess(qint64 pid, QString *error) {
    auto proc = readProcessIdentity(pid);
    if (!proc.valid) {
        if (error)
            *error = QStringLiteral("Could not verify target process identity.");
        return {};
    }
    QString localErr;
    if (!checkProcessSafety(proc, localErr)) {
        if (error)
            *error = localErr;
        return {};
    }
    return proc;
}

QJsonObject activeWindow(QString *error) {
    QByteArray raw;
    QString localErr;
    if (!runHyprctl({QStringLiteral("-j"), QStringLiteral("activewindow")}, raw, localErr)) {
        if (error)
            *error = localErr;
        return {};
    }
    const auto doc = QJsonDocument::fromJson(raw);
    if (!doc.isObject()) {
        if (error)
            *error = QStringLiteral("Could not verify active Hyprland window.");
        return {};
    }
    return doc.object();
}

QString extractStableId(const QJsonObject &window) {
    const auto camel = window[QStringLiteral("stableId")].toString();
    if (!camel.isEmpty())
        return camel;
    return window[QStringLiteral("stable_id")].toString();
}

QString windowId(const QJsonObject &window, qint64 startTime) {
    static const QRegularExpression safeStableId(QStringLiteral(R"(\A[A-Za-z0-9_.:-]{1,128}\z)"));
    const auto stable = extractStableId(window);
    if (safeStableId.match(stable).hasMatch())
        return stable;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    auto feed = [&](const QString &s) {
        hash.addData(s.toUtf8());
        hash.addData(QByteArrayView("\0", 1));
    };
    feed(QStringLiteral("win"));
    feed(window[QStringLiteral("address")].toString());
    feed(QString::number(window[QStringLiteral("pid")].toInteger()));
    feed(QString::number(startTime));
    return QString::fromLatin1(hash.result().toHex().left(32));
}

bool pinTarget(const QJsonObject &window, PinnedTarget &out, QString *error, const PinOptions &options) {
    out = {};
    auto failPin = [&](const QString &msg) {
        if (error)
            *error = msg;
        return false;
    };

    QString localErr;
    if (!isSafeWindowMetadata(window, &localErr, options.allowNameless))
        return failPin(localErr);

    const auto address = window[QStringLiteral("address")].toString();
    qint64 pid = 0;
    if (!parsePositiveInteger(window[QStringLiteral("pid")], pid))
        return failPin(QStringLiteral("Target window metadata is incomplete or invalid."));
    const auto windowClass = window[QStringLiteral("class")].toString();
    const auto initialClass = window[QStringLiteral("initialClass")].toString();
    const auto title = window[QStringLiteral("title")].toString();
    const auto initialTitle = window[QStringLiteral("initialTitle")].toString();
    const auto requestedStableId = extractStableId(window);

    const bool hasExe = window.contains(QStringLiteral("executable"));
    const bool hasStart = window.contains(QStringLiteral("start_time"));
    QString expectedExe;
    qint64 expectedStart = 0;
    if (options.requireProcessIdentity) {
        const auto exeVal = window[QStringLiteral("executable")];
        expectedExe = exeVal.toString();
        if (!hasExe || !exeVal.isString() || expectedExe.isEmpty() || !expectedExe.startsWith(QLatin1Char('/'))
            || !hasStart || !parsePositiveInteger(window[QStringLiteral("start_time")], expectedStart)) {
            return failPin(QStringLiteral("Target window process identity (executable and start_time) is required."));
        }
    } else {
        if (hasExe) {
            const auto exeVal = window[QStringLiteral("executable")];
            expectedExe = exeVal.toString();
            if (!exeVal.isString() || expectedExe.isEmpty() || !expectedExe.startsWith(QLatin1Char('/')))
                return failPin(QStringLiteral("Target window executable metadata is invalid."));
        }
        if (hasStart) {
            if (!parsePositiveInteger(window[QStringLiteral("start_time")], expectedStart))
                return failPin(QStringLiteral("Target window start_time metadata is invalid."));
        }
    }

    const auto proc = verifyProcess(pid, &localErr);
    if (!proc.valid)
        return failPin(localErr);

    if (hasExe && expectedExe != proc.executable)
        return failPin(QStringLiteral("Target process executable no longer matches."));
    if (hasStart && expectedStart != proc.startTime)
        return failPin(QStringLiteral("Target process restarted or PID was reused."));

    const bool hasWindowId = window.contains(QStringLiteral("window_id"));
    QString expectedWindowId;
    if (hasWindowId) {
        const auto idVal = window[QStringLiteral("window_id")];
        expectedWindowId = idVal.toString();
        if (!idVal.isString() || expectedWindowId.isEmpty() || expectedWindowId != windowId(window, proc.startTime))
            return failPin(QStringLiteral("Target window_id metadata no longer matches."));
    }

    if (options.requireWaylandDisplay
        && (qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")
            || qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"))) {
        return failPin(QStringLiteral("Wayland/Hyprland session is unavailable."));
    }

    QJsonObject active;
    if (!fetchVerifiedActiveWindow(active, localErr, options.allowNameless))
        return failPin(localErr);

    if (!activeMatchesIdentity(active, address, pid, windowClass, initialClass, title, initialTitle,
                               requestedStableId, false)) {
        return failPin(QStringLiteral("Target window is no longer the exact active window."));
    }
    if (hasWindowId && expectedWindowId != windowId(active, proc.startTime))
        return failPin(QStringLiteral("Target window is no longer the exact active window."));

    const auto activeTitle = active[QStringLiteral("title")].toString();
    const auto activeStableId = extractStableId(active);
    const auto activeInitialClass = active[QStringLiteral("initialClass")].toString();
    const auto activeInitialTitle = active[QStringLiteral("initialTitle")].toString();

    QByteArray clientsRaw;
    if (!runHyprctl({QStringLiteral("-j"), QStringLiteral("clients")}, clientsRaw, localErr))
        return failPin(localErr);
    const auto clientsDoc = QJsonDocument::fromJson(clientsRaw);
    if (!clientsDoc.isArray())
        return failPin(QStringLiteral("Could not list Hyprland windows."));

    int addressMatches = 0;
    int stableIdMatches = 0;
    int samePidClients = 0;
    int samePidSameTitle = 0;
    int sameClassSameTitle = 0;
    for (const auto &item : clientsDoc.array()) {
        if (!item.isObject())
            continue;
        const auto obj = item.toObject();
        const auto objTitle = obj[QStringLiteral("title")].toString();
        if (obj[QStringLiteral("address")].toString() == address) {
            ++addressMatches;
            if (!isSafeWindowMetadata(obj, &localErr, options.allowNameless))
                return failPin(localErr);
            qint64 objPid = 0;
            if (!parsePositiveInteger(obj[QStringLiteral("pid")], objPid)
                || objPid != pid
                || obj[QStringLiteral("class")].toString() != windowClass
                || !sameWindowTitle(objTitle, title)
                || !sameWindowTitle(objTitle, activeTitle)
                || (!activeInitialClass.isEmpty() && obj[QStringLiteral("initialClass")].toString() != activeInitialClass)
                || (!activeInitialTitle.isEmpty() && obj[QStringLiteral("initialTitle")].toString() != activeInitialTitle)
                || extractStableId(obj) != activeStableId) {
                return failPin(QStringLiteral("Pinned window metadata disagrees with Hyprland client list."));
            }
        }

        const bool mapped = obj[QStringLiteral("mapped")].isBool() && obj[QStringLiteral("mapped")].toBool();
        const bool hidden = !obj[QStringLiteral("hidden")].isBool() || obj[QStringLiteral("hidden")].toBool();
        if (!mapped)
            continue;

        if (!activeStableId.isEmpty() && extractStableId(obj) == activeStableId)
            ++stableIdMatches;
        if (obj[QStringLiteral("class")].toString() == windowClass
            && sameWindowTitle(objTitle, activeTitle)) {
            ++sameClassSameTitle;
        }

        if (hidden)
            continue;

        qint64 objPid = 0;
        if (parsePositiveInteger(obj[QStringLiteral("pid")], objPid) && objPid == pid) {
            ++samePidClients;
            if (sameWindowTitle(objTitle, activeTitle))
                ++samePidSameTitle;
        }
    }

    if (addressMatches != 1 || (!activeStableId.isEmpty() && stableIdMatches != 1))
        return failPin(QStringLiteral("Target window could not be uniquely pinned."));

    const auto atArr = active[QStringLiteral("at")].toArray();
    const auto sizeArr = active[QStringLiteral("size")].toArray();

    out.address = address;
    out.stableId = activeStableId;
    out.pid = pid;
    out.windowClass = windowClass;
    out.initialClass = activeInitialClass;
    out.title = activeTitle;
    out.initialTitle = activeInitialTitle;
    out.executable = proc.executable;
    out.startTime = proc.startTime;
    out.winX = atArr.size() >= 2 ? atArr[0].toInt() : 0;
    out.winY = atArr.size() >= 2 ? atArr[1].toInt() : 0;
    out.winW = sizeArr.size() >= 2 ? sizeArr[0].toInt() : 0;
    out.winH = sizeArr.size() >= 2 ? sizeArr[1].toInt() : 0;
    out.samePidClientCount = samePidClients;
    out.samePidSameTitleCount = samePidSameTitle;
    out.sameClassSameTitleCount = sameClassSameTitle;
    return true;
}

bool recheckTarget(const PinnedTarget &pinned, QString *error) {
    return recheckTargetLive(pinned, nullptr, error);
}

bool focusedField(AtspiAccessible *field, const QString &toolkit) {
    const auto meta = inspectNode(field);
    return meta.focused && isSafeEditableField(meta, toolkit);
}

bool secretWebField(AtspiAccessible *field) {
    const auto meta = inspectNode(field);
    return meta.role == ATSPI_ROLE_INVALID || isSecretOrMaskedNode(meta, QStringLiteral("Chromium"));
}

bool pressKey(const QString &address, qint64 pid, const QString &mods, const QString &key, int count) {
    if (!validAddress(address))
        return false;
    const OwnInput input;
    // A layout without Latin letters has no "v" to find, so shortcuts fall back to the physical key.
    const auto physical = key == QStringLiteral("v") ? QStringLiteral("code:55")
        : key == QStringLiteral("a") ? QStringLiteral("code:38") : QString{};
    for (const auto &name : {key, physical}) {
        QByteArray out;
        QString error;
        if (name.isEmpty())
            return false;
        if (runHyprctl({QStringLiteral("eval"), QStringLiteral(
                "local w=hl.get_window('address:%1'); assert(w and w==hl.get_active_window() and w.pid==%2); "
                "for i=1,%3 do hl.dispatch(hl.dsp.send_shortcut({mods='%4', key='%5', window=w})) end")
                .arg(address).arg(pid).arg(count).arg(mods, name)}, out, error, 600))
            return out == "ok";
        if (!error.contains(QStringLiteral("key not found")))
            return false;
    }
    return false;
}

bool verifyCaptureAccessibility(const PinnedTarget &pinned, QString *error, int *firstButtonY, bool *hidden, QJsonArray *controls) {
    auto failGate = [&](const QString &msg) {
        if (error)
            *error = msg;
        return false;
    };
    QString localErr;
    if (!recheckTarget(pinned, &localErr))
        return failGate(localErr);
    AtspiWindowMatch winMatch;
    winMatch.missing = !ensureAtspi(localErr);
    if (winMatch.missing || !resolveAtspiWindow(pinned, winMatch, localErr)) {
        if (winMatch.missing && hidden) {
            *hidden = true;
            return true;
        }
        return failGate(localErr);
    }
    if (hidden)
        *hidden = hidesPage(winMatch);
    TreeScan scan;
    if (!scanWindowTree(pinned, winMatch, false, 1500, scan, localErr)
        || !rescanShowing(pinned, winMatch, 1500, scan, localErr))
        return failGate(localErr);
    if (scan.hasVisibleSecret)
        return failGate(QStringLiteral("Window contains a visible password or secret field."));
    if (scan.hasVisibleTerminal)
        return failGate(QStringLiteral("Window contains a visible terminal control."));
    if (scan.truncated)
        return failGate(QStringLiteral("This window has too much on screen to check for password fields."));
    if (firstButtonY) {
        *firstButtonY = pinned.winH;
        for (const auto &node : scan.nodes)
            if (node.includeInControls && node.meta.role == ATSPI_ROLE_PUSH_BUTTON && node.hasBounds)
                *firstButtonY = std::min(*firstButtonY, node.bounds["y"].toInt());
    }
    if (controls)
        for (const auto &node : scan.nodes)
            if (node.meta.visible && node.meta.showing && !node.meta.displayName().isEmpty()) {
                QJsonObject control;
                if (!readBounds(node.node.get(), control))
                    continue;
                control.insert("role", node.meta.roleName);
                control.insert("name", node.meta.displayName());
                controls->append(control);
            }
    if (!recheckTarget(pinned, &localErr))
        return failGate(localErr);
    return true;
}

QJsonObject content(const QJsonObject &window) {
    QString error;
    if (!isSafeWindowMetadata(window, &error) || !ensureAtspi(error))
        return fail(error);
    const auto process = verifyProcess(window[QStringLiteral("pid")].toInteger(), &error);
    if (!process.valid || process.startTime != window[QStringLiteral("start_time")].toInteger())
        return fail(QStringLiteral("The window changed."));
    PinnedTarget target;
    target.pid = process.pid;
    target.title = window[QStringLiteral("title")].toString();
    for (const auto &other : Desktop::windows()) {
        if (other[QStringLiteral("pid")] != window[QStringLiteral("pid")])
            continue;
        ++target.samePidClientCount;
        target.samePidSameTitleCount += other[QStringLiteral("title")] == window[QStringLiteral("title")];
    }
    AtspiWindowMatch match;
    TreeScan scan;
    if (!resolveAtspiWindow(target, match, error) || !scanWindowTree(target, match, false, 10000, scan, error, Scope::Whole)) {
        auto reply = fail(error);
        reply.insert("hidden", match.missing);
        return reply;
    }
    QJsonArray rows;
    bool page = false;
    for (const auto &node : scan.nodes) {
        page |= node.meta.role == ATSPI_ROLE_DOCUMENT_WEB;
        auto text = node.meta.displayName();
        if (text.isEmpty() && node.meta.hasTextIface)
            text = readTextContent(node.node.get(), 1000).remove(QChar::ObjectReplacementCharacter).trimmed();
        rows.append(QJsonObject{{"depth", node.depth}, {"role", node.meta.roleName}, {"text", text}});
    }
    // Hyprland suspends windows on hidden workspaces, and Chromium then stops updating what it reports.
    const bool web = match.toolkit == QStringLiteral("Chromium");
    const bool paused = web && !Desktop::onScreen(window);
    return {{"rows", rows}, {"complete", !scan.truncated}, {"pauses", web}, {"hidden", web && !page},
            {"loading", rows.isEmpty() || paused || (web && !page)}};
}

QJsonObject perform(const QJsonObject &window, const QString &tool, const QJsonObject &arguments, bool blind) {
    static const QSet<QString> supportedTools = {
        QStringLiteral("computer_read"),
        QStringLiteral("computer_click"),
        QStringLiteral("computer_type"),
        QStringLiteral("computer_key"),
        QStringLiteral("computer_scroll"),
        QStringLiteral("computer_menu"),
        QStringLiteral("computer_highlight"),
    };
    if (!supportedTools.contains(tool))
        return fail(QStringLiteral("Unsupported tool '%1'.").arg(tool));

    PinnedTarget pinned;
    QString error;
    if (!pinTarget(window, pinned, &error))
        return fail(error);

    AtspiWindowMatch winMatch;
    if (blind)
        return tool == QStringLiteral("computer_key") ? handleKey(pinned, winMatch, arguments, true)
                                                      : fail(QStringLiteral("Unsupported tool."));
    winMatch.missing = !ensureAtspi(error);
    if (winMatch.missing || !resolveAtspiWindow(pinned, winMatch, error) || hidesPage(winMatch)) {
        auto reply = fail(error);
        if (winMatch.missing || winMatch.window)
            reply.insert(QStringLiteral("hidden"), true);
        return reply;
    }

    if (tool == QStringLiteral("computer_read"))
        return handleRead(pinned, winMatch, arguments);
    if (tool == QStringLiteral("computer_click"))
        return handleClick(pinned, winMatch, arguments);
    if (tool == QStringLiteral("computer_type"))
        return handleType(pinned, winMatch, arguments);
    if (tool == QStringLiteral("computer_key"))
        return handleKey(pinned, winMatch, arguments, false);
    if (tool == QStringLiteral("computer_scroll"))
        return handleScroll(pinned, winMatch, arguments);
    if (tool == QStringLiteral("computer_menu"))
        return handleMenu(pinned, winMatch, arguments);
    if (tool == QStringLiteral("computer_highlight"))
        return handleHighlight(pinned, winMatch, arguments);

    return fail(QStringLiteral("Unsupported tool."));
}

} // namespace WindowDriver
