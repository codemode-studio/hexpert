#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>
#include "appfocus.h"
#include "apps.h"

#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QSet>
#include <QUrl>
#include <memory>
#include <sys/stat.h>

namespace {

constexpr int kMaxAppChars = 255;
constexpr int kMaxUrlBytes = 4096;
constexpr qint64 kMaxDesktopFileBytes = 256 * 1024;

struct ParsedArgs {
    bool hasApp = false;
    bool hasUrl = false;
    QString app;
    QString url;
    QString scheme;
};

QJsonObject fail(const QString &error) {
    return {{QStringLiteral("error"), error}};
}

bool parsePolicy(const QJsonObject &policy, bool &autonomous, QSet<QString> &allowedApps, QString &error) {
    autonomous = false;
    allowedApps.clear();
    if (!policy.value(QStringLiteral("enabled")).toBool()
        || !policy.value(QStringLiteral("allowInteraction")).toBool()) {
        error = QStringLiteral("Computer Use interaction is unavailable.");
        return false;
    }
    const auto autonomy = policy.value(QStringLiteral("autonomy")).toString();
    if (autonomy == QStringLiteral("autonomous")) {
        autonomous = true;
        return true;
    }
    if (autonomy != QStringLiteral("supervised")) {
        error = QStringLiteral("Computer Use policy is invalid.");
        return false;
    }
    const auto rawAllowed = policy.value(QStringLiteral("allowedApps"));
    if (!rawAllowed.isArray()) {
        error = QStringLiteral("No allowed applications are configured.");
        return false;
    }
    for (const auto &entry : rawAllowed.toArray()) {
        if (!entry.isString())
            continue;
        const auto id = entry.toString();
        if (Apps::validDesktopId(id))
            allowedApps.insert(id);
    }
    if (allowedApps.isEmpty()) {
        error = QStringLiteral("No allowed applications are configured.");
        return false;
    }
    return true;
}

bool parseUrl(const QString &raw, QString &normalized, QString &scheme, QString &error) {
    const auto invalid = [&] {
        error = QStringLiteral("Use a complete HTTP or HTTPS address without credentials.");
        return false;
    };
    const auto utf8 = raw.toUtf8();
    if (raw.isEmpty() || utf8.size() > kMaxUrlBytes)
        return invalid();
    static constexpr QLatin1String forbidden("<>\"{}|\\^`");
    for (const QChar ch : raw) {
        const auto code = ch.unicode();
        if (code < 0x21 || code > 0x7e || forbidden.contains(ch))
            return invalid();
    }
    if (raw.contains(QStringLiteral("%00"), Qt::CaseInsensitive))
        return invalid();

    const QUrl url(raw, QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return invalid();

    scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return invalid();

    const auto prefix = scheme + QStringLiteral("://");
    if (!raw.startsWith(prefix, Qt::CaseInsensitive))
        return invalid();

    const qsizetype authStart = prefix.size();
    qsizetype authEnd = raw.size();
    for (qsizetype i = authStart; i < raw.size(); ++i) {
        const auto ch = raw.at(i);
        if (ch == QLatin1Char('/') || ch == QLatin1Char('?') || ch == QLatin1Char('#')) {
            authEnd = i;
            break;
        }
    }
    const auto authority = raw.mid(authStart, authEnd - authStart);
    if (authority.isEmpty() || authority.contains(QLatin1Char('@')))
        return invalid();
    if (!url.userInfo().isEmpty() || !url.userName().isEmpty() || !url.password().isEmpty())
        return invalid();
    if (url.host(QUrl::FullyEncoded).isEmpty() || url.port() == 0)
        return invalid();

    normalized = url.toString(QUrl::FullyEncoded);
    if (normalized.isEmpty() || normalized.toUtf8().size() > kMaxUrlBytes
        || !normalized.startsWith(prefix)) {
        return invalid();
    }
    return true;
}

bool parseArgs(const QJsonObject &args, ParsedArgs &out, QString &error) {
    out = {};
    for (auto it = args.cbegin(); it != args.cend(); ++it) {
        if (it.key() != QStringLiteral("app") && it.key() != QStringLiteral("url")) {
            error = QStringLiteral("Unexpected argument for computer_focus.");
            return false;
        }
    }
    if (args.contains(QStringLiteral("app"))) {
        const auto val = args.value(QStringLiteral("app"));
        if (!val.isString()) {
            error = QStringLiteral("App must be a non-empty string.");
            return false;
        }
        const auto raw = val.toString();
        if (raw.size() > kMaxAppChars) {
            error = QStringLiteral("App name is too long.");
            return false;
        }
        for (const QChar ch : raw) {
            if (ch.unicode() < 0x20 || ch.unicode() == 0x7f) {
                error = QStringLiteral("App name contains invalid characters.");
                return false;
            }
        }
        out.app = raw.trimmed();
        if (out.app.isEmpty()) {
            error = QStringLiteral("App must be a non-empty string.");
            return false;
        }
        out.hasApp = true;
    }
    if (args.contains(QStringLiteral("url"))) {
        const auto val = args.value(QStringLiteral("url"));
        if (!val.isString()) {
            error = QStringLiteral("Use a complete HTTP or HTTPS address without credentials.");
            return false;
        }
        if (!parseUrl(val.toString(), out.url, out.scheme, error))
            return false;
        out.hasUrl = true;
    }
    if (!out.hasApp && !out.hasUrl) {
        error = QStringLiteral("Specify an app or a URL.");
        return false;
    }
    return true;
}

bool readDesktopFile(const QString &canonicalPath, QByteArray &bytes, QString &sha256) {
    bytes.clear();
    sha256.clear();
    if (canonicalPath.isEmpty() || !canonicalPath.startsWith(QLatin1Char('/')))
        return false;
    QFile file(canonicalPath);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    struct stat st {};
    if (::fstat(file.handle(), &st) != 0 || !S_ISREG(st.st_mode)
        || st.st_size <= 0 || st.st_size > kMaxDesktopFileBytes) {
        return false;
    }
    bytes = file.read(kMaxDesktopFileBytes + 1);
    if (bytes.isEmpty() || bytes.size() > kMaxDesktopFileBytes)
        return false;
    sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    return true;
}

bool executableStatIdentity(const QString &canonicalPath, QString &identity) {
    identity.clear();
    if (canonicalPath.isEmpty() || !canonicalPath.startsWith(QLatin1Char('/')))
        return false;
    struct stat st {};
    if (::stat(QFile::encodeName(canonicalPath).constData(), &st) != 0
        || !S_ISREG(st.st_mode) || (st.st_mode & 0111) == 0) {
        return false;
    }
    identity = QStringLiteral("%1:%2:%3:%4.%5:%6.%7")
        .arg(static_cast<qulonglong>(st.st_dev))
        .arg(static_cast<qulonglong>(st.st_ino))
        .arg(static_cast<qint64>(st.st_size))
        .arg(static_cast<qint64>(st.st_mtim.tv_sec))
        .arg(static_cast<qint64>(st.st_mtim.tv_nsec))
        .arg(static_cast<qint64>(st.st_ctim.tv_sec))
        .arg(static_cast<qint64>(st.st_ctim.tv_nsec));
    return true;
}

bool loadKeyfileDesktopApp(const QByteArray &bytes, std::unique_ptr<GDesktopAppInfo, decltype(&g_object_unref)> &out) {
    out.reset();
    std::unique_ptr<GKeyFile, decltype(&g_key_file_unref)> keyFile(g_key_file_new(), g_key_file_unref);
    if (!g_key_file_load_from_data(keyFile.get(), bytes.constData(), static_cast<gsize>(bytes.size()),
                                   G_KEY_FILE_NONE, nullptr)) {
        return false;
    }
    out.reset(g_desktop_app_info_new_from_keyfile(keyFile.get()));
    return bool(out);
}

bool isValidApprovedRecord(const QJsonObject &approved) {
    if (approved.isEmpty() || approved.contains(QStringLiteral("error"))
        || approved.contains(QStringLiteral("window_id"))) {
        return false;
    }
    static const QSet<QString> requiredKeys = {
        QStringLiteral("app"), QStringLiteral("desktopId"), QStringLiteral("desktopFile"),
        QStringLiteral("desktopSha256"), QStringLiteral("executable"),
        QStringLiteral("executableStat"), QStringLiteral("exec"),
    };
    for (auto it = approved.cbegin(); it != approved.cend(); ++it) {
        const bool isUrl = it.key() == QStringLiteral("url");
        if (!requiredKeys.contains(it.key()) && !isUrl)
            return false;
        if (!it.value().isString() || it.value().toString().isEmpty())
            return false;
    }
    for (const auto &key : requiredKeys) {
        if (!approved.contains(key))
            return false;
    }
    return true;
}

QJsonObject resolveInternal(const QJsonObject &policy, const QJsonObject &args, QByteArray *desktopBytesOut = nullptr) {
    bool autonomous = false;
    QSet<QString> allowedApps;
    QString error;
    if (!parsePolicy(policy, autonomous, allowedApps, error))
        return fail(error);

    ParsedArgs parsed;
    if (!parseArgs(args, parsed, error))
        return fail(error);

    const Apps apps;
    QString desktopId;
    if (parsed.hasApp) {
        if (Apps::validDesktopId(parsed.app)) {
            desktopId = parsed.app;
        } else {
            bool ambiguous = false;
            desktopId = apps.uniqueAppIdForName(parsed.app, &ambiguous);
            if (ambiguous)
                return fail(QStringLiteral("Multiple installed applications match that name. Use the exact app ID."));
            if (desktopId.isEmpty())
                return fail(QStringLiteral("No matching installed application was found."));
        }
    } else {
        std::unique_ptr<GAppInfo, decltype(&g_object_unref)> def(
            g_app_info_get_default_for_uri_scheme(parsed.scheme.toUtf8().constData()), g_object_unref);
        if (!def)
            return fail(QStringLiteral("No default web browser is configured."));
        desktopId = QString::fromUtf8(g_app_info_get_id(def.get()));
        if (!Apps::validDesktopId(desktopId))
            return fail(QStringLiteral("The default web browser is not supported."));
    }

    Apps::ControllableApp entry;
    if (!apps.controllableApp(desktopId, entry)) {
        return fail(parsed.hasUrl && !parsed.hasApp
                        ? QStringLiteral("The default web browser cannot be launched by Hexpert.")
                        : QStringLiteral("This application cannot be controlled by Hexpert."));
    }

    if (!autonomous && !allowedApps.contains(entry.id)) {
        return fail(parsed.hasUrl && !parsed.hasApp
                        ? QStringLiteral("The default web browser is not in Allowed Apps.")
                        : QStringLiteral("This application is not in Allowed Apps."));
    }

    if (parsed.hasUrl && !entry.webBrowser)
        return fail(QStringLiteral("Choose a supported web browser that can open HTTP and HTTPS links."));

    if (!parsed.hasUrl) {
        QList<QJsonObject> matches;
        for (const auto &target : apps.targets(policy)) {
            if (target.value(QStringLiteral("desktopId")).toString() == entry.id)
                matches.append(target);
        }
        if (matches.size() == 1)
            return matches.first();
        if (matches.size() > 1) {
            return fail(QStringLiteral("Multiple windows for %1 are open. Choose a window_id from computer_windows.")
                            .arg(entry.name));
        }
    }

    QByteArray desktopBytes;
    QString desktopSha256;
    if (!readDesktopFile(entry.desktopFile, desktopBytes, desktopSha256))
        return fail(QStringLiteral("Could not verify the application launcher."));

    std::unique_ptr<GDesktopAppInfo, decltype(&g_object_unref)> keyfileApp(nullptr, g_object_unref);
    if (!loadKeyfileDesktopApp(desktopBytes, keyfileApp))
        return fail(QStringLiteral("Could not verify the application launcher."));

    Apps::ControllableApp verified;
    if (!Apps::inspectDesktopEntry(keyfileApp.get(), entry.id, verified)
        || verified.id != entry.id || verified.name != entry.name
        || verified.executable != entry.executable || verified.exec != entry.exec
        || (parsed.hasUrl && !verified.webBrowser)) {
        return fail(QStringLiteral("The application launcher could not be verified."));
    }

    QString execStat;
    if (!executableStatIdentity(verified.executable, execStat))
        return fail(QStringLiteral("Could not verify the application executable."));

    QJsonObject pinned{
        {QStringLiteral("app"), verified.name},
        {QStringLiteral("desktopId"), verified.id},
        {QStringLiteral("desktopFile"), entry.desktopFile},
        {QStringLiteral("desktopSha256"), desktopSha256},
        {QStringLiteral("executable"), verified.executable},
        {QStringLiteral("executableStat"), execStat},
        {QStringLiteral("exec"), verified.exec},
    };
    if (parsed.hasUrl)
        pinned.insert(QStringLiteral("url"), parsed.url);
    if (desktopBytesOut)
        *desktopBytesOut = std::move(desktopBytes);
    return pinned;
}

} // namespace

QJsonObject AppFocus::resolve(const QJsonObject &policy, const QJsonObject &args) {
    return resolveInternal(policy, args);
}

QJsonObject AppFocus::launch(const QJsonObject &policy, const QJsonObject &approved, const QJsonObject &args) {
    if (!isValidApprovedRecord(approved))
        return fail(QStringLiteral("Invalid launch approval."));

    QByteArray desktopBytes;
    const auto current = resolveInternal(policy, args, &desktopBytes);
    if (current.contains(QStringLiteral("error")))
        return current;
    if (current.contains(QStringLiteral("window_id")))
        return fail(QStringLiteral("A matching window is already open. Check computer_windows and try again."));
    if (current != approved)
        return fail(QStringLiteral("The application changed before launch. Try again."));

    std::unique_ptr<GDesktopAppInfo, decltype(&g_object_unref)> dapp(nullptr, g_object_unref);
    if (!loadKeyfileDesktopApp(desktopBytes, dapp))
        return fail(QStringLiteral("Could not prepare the application launcher."));

    const auto desktopId = approved.value(QStringLiteral("desktopId")).toString();
    const bool hasUrl = approved.contains(QStringLiteral("url"));
    Apps::ControllableApp verified;
    QString currentStat;
    if (!Apps::inspectDesktopEntry(dapp.get(), desktopId, verified)
        || verified.id != desktopId
        || verified.name != approved.value(QStringLiteral("app")).toString()
        || verified.executable != approved.value(QStringLiteral("executable")).toString()
        || verified.exec != approved.value(QStringLiteral("exec")).toString()
        || (hasUrl && !verified.webBrowser)
        || !executableStatIdentity(verified.executable, currentStat)
        || currentStat != approved.value(QStringLiteral("executableStat")).toString()) {
        return fail(QStringLiteral("The application changed before launch. Try again."));
    }

    GList uriNode{};
    GList *uris = nullptr;
    QByteArray urlUtf8;
    if (hasUrl) {
        urlUtf8 = approved.value(QStringLiteral("url")).toString().toUtf8();
        uriNode.data = const_cast<char *>(urlUtf8.constData());
        uriNode.next = nullptr;
        uriNode.prev = nullptr;
        uris = &uriNode;
    }

    GError *gerr = nullptr;
    // Direct spawn via verified Exec= avoids D-Bus activation bypasses and prevents stdout/stderr from corrupting worker replies.
    const auto flags = static_cast<GSpawnFlags>(
        G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL);
    const gboolean ok = g_desktop_app_info_launch_uris_as_manager(
        dapp.get(), uris, nullptr, flags, nullptr, nullptr, nullptr, nullptr, &gerr);
    if (gerr)
        g_error_free(gerr);
    if (!ok) {
        return fail(hasUrl ? QStringLiteral("Could not open the URL in the browser.")
                           : QStringLiteral("Could not launch the application."));
    }

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("status"), QStringLiteral("launched")},
        {QStringLiteral("app_id"), desktopId},
    };
}
