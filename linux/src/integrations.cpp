#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>

#include "integrations.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QUrl>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <memory>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>

namespace {
constexpr int kMaxPathLen = 4096;
constexpr int kMaxPathDepth = 32;
constexpr int kMaxPathsArg = 100;
constexpr int kMaxRecipientsArg = 20;
constexpr int kMaxAttachmentsArg = 10;
constexpr int kMaxSearchDepth = 12;
constexpr int kMaxSearchEntries = 10000;
constexpr int kMaxSearchMatches = 500;
constexpr qint64 kMaxSearchMs = 2000;
constexpr qint64 kMaxSearchFileBytes = 512 * 1024;
constexpr qint64 kMaxSearchTotalBytes = 8 * 1024 * 1024;
constexpr int kMaxTreeEntries = 500;
constexpr int kMaxTreeDepth = 16;
constexpr qint64 kMaxTreeBytes = 100LL * 1024 * 1024;
constexpr int kMaxListEntries = 100;
constexpr int kMaxVcfFiles = 100;
constexpr qint64 kMaxVcfFileBytes = 1024 * 1024;
constexpr qint64 kMaxVcfTotalBytes = 4 * 1024 * 1024;
constexpr int kMaxVcfCards = 2000;
constexpr int kMaxContactsReturn = 10;
constexpr int kMaxShortcutFiles = 100;
constexpr qint64 kMaxShortcutBytes = 64 * 1024;
constexpr int kMaxSubjectLen = 500;
constexpr int kMaxEmailBodyLen = 16000;
constexpr int kMaxMessageLen = 2000;
constexpr int kMaxUriLen = 32768;
constexpr int kMaxUrlLen = 2048;

struct GObjectDeleter { void operator()(gpointer p) const { if (p) g_object_unref(p); } };
struct GErrorDeleter { void operator()(GError *e) const { if (e) g_error_free(e); } };
struct GFreeDeleter { void operator()(gpointer p) const { if (p) g_free(p); } };
struct GKeyFileDeleter { void operator()(GKeyFile *k) const { if (k) g_key_file_unref(k); } };
struct GStrvDeleter { void operator()(char **v) const { if (v) g_strfreev(v); } };
struct GVariantDeleter { void operator()(GVariant *v) const { if (v) g_variant_unref(v); } };

using AppPtr = std::unique_ptr<GAppInfo, GObjectDeleter>;
using DesktopAppPtr = std::unique_ptr<GDesktopAppInfo, GObjectDeleter>;
using FilePtr = std::unique_ptr<GFile, GObjectDeleter>;
using BusPtr = std::unique_ptr<GDBusConnection, GObjectDeleter>;
using ErrorPtr = std::unique_ptr<GError, GErrorDeleter>;
using StrPtr = std::unique_ptr<char, GFreeDeleter>;
using KeyFilePtr = std::unique_ptr<GKeyFile, GKeyFileDeleter>;
using StrvPtr = std::unique_ptr<char *, GStrvDeleter>;
using VariantPtr = std::unique_ptr<GVariant, GVariantDeleter>;

QJsonObject fail(const QString &error, const QString &code = {}) {
    QJsonObject out{{"error", error}};
    if (!code.isEmpty())
        out.insert("code", code);
    return out;
}

bool hasControlChars(const QString &value, bool allowNewlines = false) {
    for (const QChar ch : value) {
        const ushort code = ch.unicode();
        if (code == 0 || code == 0x7f || (code >= 0x80 && code <= 0x9f))
            return true;
        if ((code >= 0x202a && code <= 0x202e) || (code >= 0x2066 && code <= 0x2069))
            return true;
        if (code < 0x20 && !(allowNewlines && (code == '\n' || code == '\r' || code == '\t')))
            return true;
    }
    return false;
}

QString foldText(const QString &input) {
    const auto decomposed = input.normalized(QString::NormalizationForm_D);
    QString out;
    out.reserve(decomposed.size());
    for (const QChar ch : decomposed) {
        if (ch.category() != QChar::Mark_NonSpacing)
            out.append(ch.toLower());
    }
    return out;
}

bool isValidEmail(const QString &value) {
    static const QRegularExpression pattern(
        R"(\A[A-Za-z0-9._%+-]{1,64}@[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?(?:\.[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?)+\z)");
    return value.size() <= 254 && pattern.match(value).hasMatch();
}

bool isValidSha256Hex(const QString &value) {
    static const QRegularExpression pattern(R"(\A[0-9a-f]{64}\z)");
    return pattern.match(value).hasMatch();
}

QString normalizePhone(const QString &value) {
    static const QRegularExpression pattern(R"(\A\+?[0-9 ().\-]{7,25}\z)");
    if (!pattern.match(value).hasMatch())
        return {};
    QString digits;
    if (value.startsWith('+'))
        digits.append('+');
    int count = 0;
    for (const QChar ch : value) {
        if (ch.isDigit()) {
            digits.append(ch);
            ++count;
        }
    }
    return (count >= 7 && count <= 15) ? digits : QString{};
}

QString homeCanonical() {
    const auto raw = QDir::homePath();
    const auto canonical = QFileInfo(raw).canonicalFilePath();
    return canonical.isEmpty() ? QDir::cleanPath(raw) : canonical;
}

bool homeReady() {
    const auto home = homeCanonical();
    if (home.isEmpty())
        return false;
    const auto encoded = QFile::encodeName(home);
    struct stat st{};
    if (::lstat(encoded.constData(), &st) != 0 || !S_ISDIR(st.st_mode))
        return false;
    if (::access(encoded.constData(), R_OK | X_OK) != 0)
        return false;
    DIR *dir = ::opendir(encoded.constData());
    if (!dir)
        return false;
    ::closedir(dir);
    return true;
}

QString canonicalOrClean(const QString &path) {
    if (path.isEmpty())
        return {};
    const auto canonical = QFileInfo(path).canonicalFilePath();
    return canonical.isEmpty() ? QDir::cleanPath(path) : canonical;
}

bool isPathWithin(const QString &path, const QString &root) {
    return !path.isEmpty() && !root.isEmpty() && (path == root || path.startsWith(root + '/'));
}

bool isBlockedPath(const QString &path, const QStringList &blocked) {
    return std::any_of(blocked.cbegin(), blocked.cend(), [&](const QString &root) {
        return isPathWithin(path, root);
    });
}

bool containsBlockedPath(const QString &path, const QStringList &blocked) {
    return std::any_of(blocked.cbegin(), blocked.cend(), [&](const QString &root) {
        return isPathWithin(root, path);
    });
}

struct FileEntry {
    QString path;
    struct stat st;
};

bool newerFirst(const FileEntry &a, const FileEntry &b) {
    if (a.st.st_mtim.tv_sec != b.st.st_mtim.tv_sec)
        return a.st.st_mtim.tv_sec > b.st.st_mtim.tv_sec;
    if (a.st.st_mtim.tv_nsec != b.st.st_mtim.tv_nsec)
        return a.st.st_mtim.tv_nsec > b.st.st_mtim.tv_nsec;
    return a.path < b.path;
}

QStringList blockedRoots(const QString &home) {
    QStringList roots;
    const QStringList xdgDirs{
        canonicalOrClean(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)),
        canonicalOrClean(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)),
        canonicalOrClean(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)),
        canonicalOrClean(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)),
        canonicalOrClean(qEnvironmentVariable("XDG_STATE_HOME"))
    };
    for (const auto &dir : xdgDirs) {
        if (dir.isEmpty())
            continue;
        if (dir != home && isPathWithin(dir, home))
            roots.append(dir);
        for (const auto *sub : {"hexpert", "hypr", "omarchy", "systemd", "autostart", "keyrings", "Trash", "applications", "mime"})
            roots.append(canonicalOrClean(dir + '/' + QLatin1String(sub)));
    }
    roots.removeDuplicates();
    return roots;
}

bool isSensitiveSegment(const QString &segment) {
    if (segment.isEmpty() || segment == "." || segment == ".." || segment.startsWith('.'))
        return true;
    const auto lower = segment.toLower();
    static const QSet<QString> blockedDirs{
        "keyrings", "kwalletd", "gnupg", "password-store", "keepass", "keepassxc",
        "bitwarden", "1password", "enpass", "dashlane", "protonpass", "seahorse", "polkit-1"
    };
    if (blockedDirs.contains(lower))
        return true;
    static const QSet<QString> blockedNames{
        "id_rsa", "id_ed25519", "id_ed25519_sk", "id_ecdsa", "id_ecdsa_sk", "id_dsa", "id_xmss",
        "authorized_keys", "known_hosts", "netrc", "shadow", "passwd", "kubeconfig", "npmrc",
        "pypirc", "pgpass", "auth.json", "service-account.json", "application_default_credentials.json",
        "credentials", "credentials.json", "credentials.toml", "credentials.yaml", "credentials.yml",
        "secrets.json", "secrets.yaml", "secrets.yml", "secrets.toml", "secrets.env", "token.json",
        "tokens.json", "cookies.sqlite", "logins.json", "key4.db", "cert9.db", "login data",
        "web data", "local state", "master.key", "private.key"
    };
    if (blockedNames.contains(lower) || lower.contains(".env."))
        return true;
    static const QStringList blockedSuffixes{
        ".pem", ".key", ".p12", ".pfx", ".ppk", ".age", ".kdbx", ".kdb", ".jks", ".keystore",
        ".ovpn", ".gpg", ".pgp", ".asc", ".env"
    };
    for (const auto &suffix : blockedSuffixes)
        if (lower.endsWith(suffix))
            return true;
    return false;
}

bool isExecutableScriptOrLauncher(const QString &path) {
    const auto lower = QFileInfo(path).fileName().toLower();
    static const QStringList blocked{
        ".desktop", ".sh", ".bash", ".zsh", ".fish", ".ksh", ".csh", ".tcsh",
        ".command", ".appimage", ".run", ".bin", ".elf"
    };
    for (const auto &suffix : blocked)
        if (lower.endsWith(suffix))
            return true;
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return true;
    struct stat st{};
    const bool statOk = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
    const bool execBit = statOk && (st.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) != 0;
    QByteArray header;
    if (statOk && !execBit) {
        char buf[512];
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n > 0)
            header = QByteArray(buf, static_cast<int>(n));
    }
    ::close(fd);
    if (!statOk || execBit)
        return true;
    if (header.startsWith("#!") || header.startsWith("\x7f""ELF"))
        return true;
    if (header.startsWith("\xEF\xBB\xBF"))
        header.remove(0, 3);
    return header.trimmed().startsWith("[Desktop Entry]");
}

bool isBlockedMimeType(const QString &mime) {
    const auto lower = mime.toLower();
    static const QSet<QString> blocked{
        "application/x-executable", "application/x-pie-executable", "application/x-sharedlib",
        "application/x-desktop", "application/x-shellscript", "application/x-csh",
        "application/x-ms-dos-executable", "application/x-msi", "application/x-bat",
        "application/vnd.appimage"
    };
    return blocked.contains(lower);
}

struct SafePath {
    QString path;
    bool exists = false;
    bool isDir = false;
    bool isFile = false;
    QString error;
};

SafePath validatePath(const QString &raw, bool mustExist, bool allowHomeRoot) {
    if (raw.isEmpty() || raw.size() > kMaxPathLen || hasControlChars(raw))
        return {{}, false, false, false, "Pass a valid absolute path inside your home folder."};
    const auto home = homeCanonical();
    const auto homeRaw = QDir::cleanPath(QDir::homePath());
    if (home.isEmpty())
        return {{}, false, false, false, "Home folder is unavailable."};

    QString relative;
    if (raw == "~" || raw == "~/") {
        relative = {};
    } else if (raw.startsWith("~/")) {
        relative = raw.mid(2);
    } else if (raw.startsWith('/')) {
        if (raw == home || raw == home + '/')
            relative = {};
        else if (raw.startsWith(home + '/'))
            relative = raw.mid(home.size() + 1);
        else if (raw == homeRaw || raw == homeRaw + '/')
            relative = {};
        else if (raw.startsWith(homeRaw + '/'))
            relative = raw.mid(homeRaw.size() + 1);
        else
            return {{}, false, false, false, "Path must stay inside your home folder."};
    } else {
        return {{}, false, false, false, "Pass an absolute path or a path starting with ~/."};
    }

    const auto rawSegments = relative.split('/', Qt::SkipEmptyParts);
    if (rawSegments.size() > kMaxPathDepth)
        return {{}, false, false, false, "Path is nested too deeply."};
    if (rawSegments.isEmpty()) {
        if (!allowHomeRoot)
            return {{}, false, false, false, "Cannot perform this operation on the home folder itself."};
        struct stat st{};
        if (::lstat(QFile::encodeName(home).constData(), &st) != 0 || !S_ISDIR(st.st_mode))
            return {{}, false, false, false, "Home folder is unavailable."};
        return {home, true, true, false, {}};
    }

    const auto blocked = blockedRoots(home);
    QString current = home;
    bool missingSeen = false;
    struct stat lastStat{};

    for (int i = 0; i < rawSegments.size(); ++i) {
        const auto &seg = rawSegments[i];
        const bool isLeaf = (i == rawSegments.size() - 1);
        if (isSensitiveSegment(seg))
            return {{}, false, false, false, "Access to hidden or protected paths is not allowed."};
        current += '/' + seg;
        if (isBlockedPath(current, blocked))
            return {{}, false, false, false, "Access to protected application or system paths is not allowed."};
        if (missingSeen)
            continue;
        struct stat st{};
        if (::lstat(QFile::encodeName(current).constData(), &st) == 0) {
            if (S_ISLNK(st.st_mode))
                return {{}, false, false, false, "Symbolic links are not allowed."};
            if (!isLeaf && !S_ISDIR(st.st_mode))
                return {{}, false, false, false, "A parent path component is not a folder."};
            if (isLeaf && !S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))
                return {{}, false, false, false, "Special files are not supported."};
            lastStat = st;
        } else if (errno == ENOENT) {
            if (mustExist)
                return {{}, false, false, false, "Nothing at " + current + "."};
            missingSeen = true;
        } else {
            return {{}, false, false, false, "Could not inspect " + current + "."};
        }
    }

    if (!missingSeen) {
        if (!isPathWithin(QFileInfo(current).canonicalFilePath(), home))
            return {{}, false, false, false, "Path escapes the home folder."};
        return {current, true, S_ISDIR(lastStat.st_mode), S_ISREG(lastStat.st_mode), {}};
    }
    return {current, false, false, false, {}};
}

bool createDirsSafe(const QString &path, QString &error) {
    const auto checked = validatePath(path, false, true);
    if (!checked.error.isEmpty()) {
        error = checked.error;
        return false;
    }
    if (checked.exists) {
        if (!checked.isDir) {
            error = checked.path + " already exists and is not a folder.";
            return false;
        }
        return true;
    }
    const auto home = homeCanonical();
    const auto segments = checked.path.mid(home.size() + 1).split('/', Qt::SkipEmptyParts);
    QString current = home;
    for (const auto &seg : segments) {
        current += '/' + seg;
        struct stat st{};
        const auto encoded = QFile::encodeName(current);
        if (::lstat(encoded.constData(), &st) == 0) {
            if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
                error = current + " is not a valid folder.";
                return false;
            }
            continue;
        }
        if (::mkdir(encoded.constData(), 0755) != 0 && errno != EEXIST) {
            error = "Could not create folder " + current + ".";
            return false;
        }
        if (::lstat(encoded.constData(), &st) != 0 || S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
            error = current + " is not a valid folder.";
            return false;
        }
    }
    return true;
}

bool renameNoReplace(const QString &src, const QString &dst, QString &error) {
    const auto srcEnc = QFile::encodeName(src);
    const auto dstEnc = QFile::encodeName(dst);
    // Use kernel RENAME_NOREPLACE so a concurrent write can never be overwritten.
    if (::syscall(SYS_renameat2, AT_FDCWD, srcEnc.constData(), AT_FDCWD, dstEnc.constData(), RENAME_NOREPLACE) == 0)
        return true;
    if (errno == EEXIST) {
        error = "Already there, so nothing was changed: " + dst + ".";
        return false;
    }
    if (errno == EXDEV) {
        error = "Cannot move items across different filesystems.";
        return false;
    }
    if (errno == ENOSYS || errno == EINVAL) {
        struct stat st{};
        if (::lstat(dstEnc.constData(), &st) == 0) {
            error = "Already there, so nothing was changed: " + dst + ".";
            return false;
        }
        if (::rename(srcEnc.constData(), dstEnc.constData()) == 0)
            return true;
    }
    error = "Could not move " + QFileInfo(src).fileName() + ".";
    return false;
}

bool readAllFd(int fd, qint64 maxBytes, QByteArray &out) {
    out.clear();
    char buf[16384];
    while (out.size() < maxBytes) {
        const size_t chunk = static_cast<size_t>(std::min<qint64>(sizeof(buf), maxBytes - out.size()));
        const ssize_t n = ::read(fd, buf, chunk);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            out.clear();
            return false;
        }
        if (n == 0)
            return true;
        out.append(buf, static_cast<int>(n));
    }
    return true;
}

bool readOwnedRegularFile(const QString &path, qint64 maxBytes, QByteArray &out, bool allowTruncate = false) {
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st{};
    const bool valid = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)
        && st.st_uid == ::getuid() && (st.st_mode & S_IWOTH) == 0
        && st.st_size > 0 && (allowTruncate || st.st_size <= maxBytes);
    bool ok = false;
    if (valid) {
        const qint64 toRead = allowTruncate ? std::min<qint64>(st.st_size, maxBytes) : st.st_size;
        ok = readAllFd(fd, toRead, out) && !out.isEmpty();
    }
    ::close(fd);
    return ok;
}

bool copyRegularFileExcl(const QString &src, const QString &dst, qint64 maxBytes, qint64 *copiedOut, QString &error) {
    const auto srcEnc = QFile::encodeName(src);
    const auto dstEnc = QFile::encodeName(dst);
    const int inFd = ::open(srcEnc.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (inFd < 0) {
        error = "Could not open " + src + ".";
        return false;
    }
    struct stat st{};
    if (::fstat(inFd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(inFd);
        error = "Only regular files can be copied.";
        return false;
    }
    const mode_t mode = (st.st_mode & 0666) | 0600;
    const int outFd = ::open(dstEnc.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
    if (outFd < 0) {
        ::close(inFd);
        error = errno == EEXIST ? ("Already there: " + dst + ".") : ("Could not create " + dst + ".");
        return false;
    }
    char buf[65536];
    qint64 copied = 0;
    bool ok = true;
    for (;;) {
        const ssize_t n = ::read(inFd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            ok = false;
            break;
        }
        if (n == 0)
            break;
        copied += n;
        if (copied > maxBytes) {
            ok = false;
            break;
        }
        ssize_t written = 0;
        while (written < n) {
            const ssize_t w = ::write(outFd, buf + written, static_cast<size_t>(n - written));
            if (w < 0) {
                if (errno == EINTR)
                    continue;
                ok = false;
                break;
            }
            written += w;
        }
        if (!ok)
            break;
    }
    const int closeOut = ::close(outFd);
    ::close(inFd);
    if (!ok || closeOut != 0) {
        ::unlink(dstEnc.constData());
        error = "Could not copy " + QFileInfo(src).fileName() + ".";
        return false;
    }
    if (copiedOut)
        *copiedOut += copied;
    return true;
}

struct TreeBudget {
    int entries = 0;
    qint64 bytes = 0;
};

bool scanSafeTree(const QString &path, int depth, TreeBudget &budget, const QStringList &blocked, QString &error) {
    if (depth > kMaxTreeDepth) {
        error = "Folder nesting exceeds the safety limit.";
        return false;
    }
    struct stat st{};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0) {
        error = "Could not inspect " + path + ".";
        return false;
    }
    if (S_ISLNK(st.st_mode)) {
        error = "Symbolic links inside folders cannot be copied or zipped.";
        return false;
    }
    if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)) {
        error = "Special files cannot be copied or zipped.";
        return false;
    }
    if (++budget.entries > kMaxTreeEntries) {
        error = "Too many items (limit is 500).";
        return false;
    }
    if (S_ISREG(st.st_mode)) {
        budget.bytes += st.st_size;
        if (budget.bytes > kMaxTreeBytes) {
            error = "Total size exceeds the 100 MB limit.";
            return false;
        }
        return true;
    }
    QDir dir(path);
    const auto names = dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDir::Name);
    for (const auto &name : names) {
        const auto child = path + '/' + name;
        struct stat cst{};
        if (::lstat(QFile::encodeName(child).constData(), &cst) != 0) {
            error = "Could not inspect " + child + ".";
            return false;
        }
        if (S_ISLNK(cst.st_mode)) {
            error = "Symbolic links inside folders cannot be copied or zipped.";
            return false;
        }
        if (isSensitiveSegment(name)) {
            error = "Hidden or protected files inside folders cannot be copied or zipped.";
            return false;
        }
        if (isBlockedPath(child, blocked) || containsBlockedPath(child, blocked)) {
            error = "Protected paths cannot be copied or zipped.";
            return false;
        }
        if (!scanSafeTree(child, depth + 1, budget, blocked, error))
            return false;
    }
    return true;
}

bool copyTreeExcl(const QString &src, const QString &dst, int depth, TreeBudget &budget,
                  const QStringList &blocked, QString &error) {
    if (depth > kMaxTreeDepth) {
        error = "Folder nesting exceeds the safety limit.";
        return false;
    }
    struct stat st{};
    if (::lstat(QFile::encodeName(src).constData(), &st) != 0 || S_ISLNK(st.st_mode)) {
        error = "Could not read " + src + ".";
        return false;
    }
    if (++budget.entries > kMaxTreeEntries) {
        error = "Too many items (limit is 500).";
        return false;
    }
    if (S_ISREG(st.st_mode))
        return copyRegularFileExcl(src, dst, kMaxTreeBytes - budget.bytes, &budget.bytes, error);
    if (!S_ISDIR(st.st_mode)) {
        error = "Special files are not supported.";
        return false;
    }
    if (::mkdir(QFile::encodeName(dst).constData(), 0755) != 0) {
        error = errno == EEXIST ? ("Already there: " + dst + ".") : ("Could not create " + dst + ".");
        return false;
    }
    QDir dir(src);
    const auto names = dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDir::Name);
    for (const auto &name : names) {
        if (isSensitiveSegment(name)) {
            error = "Hidden or protected files inside folders cannot be copied or zipped.";
            return false;
        }
        const auto child = src + '/' + name;
        if (isBlockedPath(child, blocked) || containsBlockedPath(child, blocked)) {
            error = "Protected paths cannot be copied or zipped.";
            return false;
        }
        if (!copyTreeExcl(child, dst + '/' + name, depth + 1, budget, blocked, error))
            return false;
    }
    return true;
}

QJsonObject fileInfoJson(const QString &path, const struct stat &st) {
    const auto modified = QDateTime::fromSecsSinceEpoch(st.st_mtime, QTimeZone::UTC).toString(Qt::ISODate);
    return {
        {"path", path},
        {"modified", modified},
        {"bytes", S_ISDIR(st.st_mode) ? 0 : static_cast<qint64>(st.st_size)},
        {"folder", S_ISDIR(st.st_mode)}
    };
}

bool isProtectedAppText(const QString &text) {
    const auto lower = text.toLower();
    for (const auto *blocked : {
             "password", "passwort", "passphrase", "passkey", "bitwarden", "keepass",
             "keychain", "keyring", "proton pass", "protonpass", "polkit", "pinentry",
             "sudo", "authentication", "seahorse", "enpass", "dashlane", "1password",
             "hexpert", "kwallet", "gcr-prompter", "pkexec", "doas"}) {
        if (lower.contains(QLatin1String(blocked)))
            return true;
    }
    return false;
}

bool isBlockedExecutable(const QString &exe) {
    const auto base = QFileInfo(exe).fileName().toLower();
    static const QSet<QString> blocked{
        "sh", "bash", "zsh", "fish", "dash", "ash", "ksh", "csh", "tcsh", "eval",
        "env", "sudo", "pkexec", "doas", "su", "nohup", "setsid", "timeout", "stdbuf",
        "nice", "ionice", "chrt", "taskset", "script", "xargs", "strace", "ltrace",
        "systemd-run", "flatpak-spawn", "dbus-send", "gdbus", "busctl",
        "xdg-open", "gio", "gtk-launch", "kioclient", "kioclient5", "kioclient6",
        "exo-open", "mimeopen", "hyprctl", "swaymsg",
        "python", "python3", "perl", "ruby", "node", "php", "lua", "awk", "gawk", "mawk"
    };
    return base.isEmpty() || blocked.contains(base);
}

bool isTerminalExecutable(const QString &exe) {
    const auto base = QFileInfo(exe).fileName().toLower();
    static const QSet<QString> terminals{
        "alacritty", "kitty", "ghostty", "foot", "footclient", "wezterm", "wezterm-gui",
        "gnome-terminal", "konsole", "xfce4-terminal", "xterm", "urxvt", "rxvt", "st",
        "tilix", "terminator", "rio", "contour", "sakura", "lxterminal", "mate-terminal",
        "qterminal", "ptyxis"
    };
    return terminals.contains(base);
}

bool isBrowserExecutable(const QString &exe) {
    const auto base = QFileInfo(exe).fileName().toLower();
    static const QSet<QString> browsers{
        "firefox", "firefox-esr", "firefox-developer-edition",
        "chromium", "chromium-browser", "ungoogled-chromium",
        "google-chrome", "google-chrome-stable", "google-chrome-beta", "google-chrome-unstable",
        "brave", "brave-browser", "vivaldi", "vivaldi-stable",
        "microsoft-edge", "microsoft-edge-stable", "epiphany",
        "librewolf", "zen", "zen-browser", "opera", "falkon",
        "qutebrowser", "waterfox", "floorp", "midori", "helium", "thorium-browser",
        "omarchy-launch-webapp", "webapp-manager"
    };
    return browsers.contains(base);
}

bool isSafeCommandLine(const QString &cmdline, bool forbidTerminal) {
    if (cmdline.isEmpty() || hasControlChars(cmdline))
        return false;
    gint argc = 0;
    char **rawArgv = nullptr;
    if (!g_shell_parse_argv(cmdline.toUtf8().constData(), &argc, &rawArgv, nullptr) || argc < 1)
        return false;
    StrvPtr argv(rawArgv);
    const auto first = QString::fromUtf8(argv.get()[0]);
    if (isBlockedExecutable(first))
        return false;
    if (forbidTerminal && isTerminalExecutable(first))
        return false;
    if (isProtectedAppText(QFileInfo(first).fileName()))
        return false;
    for (int i = 1; i < argc; ++i) {
        const auto arg = QString::fromUtf8(argv.get()[i]);
        if (isProtectedAppText(arg.startsWith('/') ? QFileInfo(arg).fileName() : arg))
            return false;
    }

    if (QFileInfo(first).fileName().toLower() == "flatpak") {
        bool sawRun = false;
        for (int i = 1; i < argc; ++i) {
            const auto arg = QString::fromUtf8(argv.get()[i]);
            if (arg == "run") {
                sawRun = true;
                continue;
            }
            if (!sawRun) {
                if (!arg.startsWith('-'))
                    return false;
                continue;
            }
            if (arg.startsWith("--command=")) {
                const auto cmd = arg.mid(10);
                if (isBlockedExecutable(cmd) || (forbidTerminal && isTerminalExecutable(cmd)))
                    return false;
            } else if (arg == "--command" && i + 1 < argc) {
                const auto cmd = QString::fromUtf8(argv.get()[++i]);
                if (isBlockedExecutable(cmd) || (forbidTerminal && isTerminalExecutable(cmd)))
                    return false;
            }
        }
        if (!sawRun)
            return false;
    }
    return true;
}

bool isSafeDesktopApp(GAppInfo *app, bool requireVisible, bool forbidTerminal, const QString &idHint = {}) {
    if (!app)
        return false;
    const auto id = QString::fromUtf8(g_app_info_get_id(app));
    const auto name = QString::fromUtf8(g_app_info_get_name(app));
    const auto display = QString::fromUtf8(g_app_info_get_display_name(app));
    const auto exe = QString::fromUtf8(g_app_info_get_executable(app));
    const auto cmdline = QString::fromUtf8(g_app_info_get_commandline(app));
    QString wmClass;
    if (G_IS_DESKTOP_APP_INFO(app)) {
        auto *dinfo = G_DESKTOP_APP_INFO(app);
        if (g_desktop_app_info_get_is_hidden(dinfo))
            return false;
        if (requireVisible && g_desktop_app_info_get_nodisplay(dinfo))
            return false;
        if (forbidTerminal && (g_desktop_app_info_get_boolean(dinfo, "Terminal")
                               || g_desktop_app_info_get_boolean(dinfo, "DBusActivatable")))
            return false;
        if (const char *cls = g_desktop_app_info_get_startup_wm_class(dinfo))
            wmClass = QString::fromUtf8(cls);
    }
    if (name.trimmed().isEmpty() || hasControlChars(name))
        return false;
    const auto exeName = QFileInfo(exe).fileName();
    const auto combined = id + ' ' + idHint + ' ' + name + ' ' + display + ' ' + exeName + ' ' + wmClass;
    if (isProtectedAppText(combined))
        return false;
    if (isBlockedExecutable(exe) || (forbidTerminal && isTerminalExecutable(exe)))
        return false;
    if (!isSafeCommandLine(cmdline, forbidTerminal))
        return false;
    if (exe.startsWith('/')) {
        const QFileInfo fi(exe);
        if (!fi.isFile() || !fi.isExecutable())
            return false;
    } else if (QStandardPaths::findExecutable(exe).isEmpty()) {
        return false;
    }
    return true;
}

bool supportsEmailAttachments(GAppInfo *app) {
    if (!app || !g_app_info_supports_uris(app))
        return false;
    const auto exe = QString::fromUtf8(g_app_info_get_executable(app));
    const auto cmdline = QString::fromUtf8(g_app_info_get_commandline(app));
    if (isTerminalExecutable(exe) || isBrowserExecutable(exe) || !isSafeCommandLine(cmdline, true))
        return false;
    if (cmdline.contains("http://", Qt::CaseInsensitive) || cmdline.contains("https://", Qt::CaseInsensitive))
        return false;
    if (G_IS_DESKTOP_APP_INFO(app)) {
        auto *dinfo = G_DESKTOP_APP_INFO(app);
        if (g_desktop_app_info_get_boolean(dinfo, "Terminal"))
            return false;
        if (const char *cats = g_desktop_app_info_get_categories(dinfo)) {
            const auto list = QString::fromUtf8(cats).split(';', Qt::SkipEmptyParts);
            for (const auto &cat : list)
                if (cat.compare("WebBrowser", Qt::CaseInsensitive) == 0)
                    return false;
        }
    }
    if (const char *const *types = g_app_info_get_supported_types(app)) {
        for (int i = 0; types[i]; ++i) {
            if (std::strcmp(types[i], "x-scheme-handler/http") == 0
                || std::strcmp(types[i], "x-scheme-handler/https") == 0)
                return false;
        }
    }
    return true;
}

enum class HandlerState { None, Blocked, Ready };

struct ResolvedHandler {
    HandlerState state = HandlerState::None;
    AppPtr app;
    QString name;
};

ResolvedHandler resolveUriHandler(const char *scheme) {
    AppPtr app(g_app_info_get_default_for_uri_scheme(scheme));
    if (!app)
        return {HandlerState::None, nullptr, {}};
    if (!isSafeDesktopApp(app.get(), false, false))
        return {HandlerState::Blocked, nullptr, {}};
    const auto name = QString::fromUtf8(g_app_info_get_name(app.get())).trimmed();
    return {HandlerState::Ready, std::move(app), name};
}

ResolvedHandler resolveMimeHandler(const QString &mime) {
    AppPtr app(g_app_info_get_default_for_type(mime.toUtf8().constData(), FALSE));
    if (!app)
        return {HandlerState::None, nullptr, {}};
    if (!isSafeDesktopApp(app.get(), false, false))
        return {HandlerState::Blocked, nullptr, {}};
    const auto name = QString::fromUtf8(g_app_info_get_name(app.get())).trimmed();
    return {HandlerState::Ready, std::move(app), name};
}

AppPtr findNamedApp(const QString &query, QString &error) {
    const auto wanted = query.trimmed().toLower();
    if (wanted.isEmpty() || wanted.size() > 128 || hasControlChars(wanted)) {
        error = "Pass a valid app name.";
        return nullptr;
    }
    GList *all = g_app_info_get_all();
    AppPtr match;
    int matches = 0;
    for (auto *item = all; item; item = item->next) {
        AppPtr app(G_APP_INFO(item->data));
        if (!g_app_info_should_show(app.get()) || !isSafeDesktopApp(app.get(), true, false))
            continue;
        const auto id = QString::fromUtf8(g_app_info_get_id(app.get())).toLower();
        const auto stem = id.endsWith(".desktop") ? id.chopped(8) : id;
        const auto name = QString::fromUtf8(g_app_info_get_name(app.get())).toLower();
        QString wmClass;
        if (G_IS_DESKTOP_APP_INFO(app.get())) {
            if (const char *cls = g_desktop_app_info_get_startup_wm_class(G_DESKTOP_APP_INFO(app.get())))
                wmClass = QString::fromUtf8(cls).toLower();
        }
        if (wanted == id || wanted == stem || wanted == name || (!wmClass.isEmpty() && wanted == wmClass)) {
            if (++matches == 1)
                match = std::move(app);
        }
    }
    g_list_free(all);
    if (matches == 0) {
        error = "Could not find installed app “" + query.trimmed() + "”.";
        return nullptr;
    }
    if (matches > 1) {
        error = "Multiple apps match “" + query.trimmed() + "”. Use the exact desktop ID.";
        return nullptr;
    }
    return match;
}

QString archiverProgram() {
    if (const auto bsdtar = QStandardPaths::findExecutable("bsdtar"); !bsdtar.isEmpty())
        return bsdtar;
    return QStandardPaths::findExecutable("zip");
}

QString dataBaseDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
}

QString configBaseDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
}

QString contactsDirectory() {
    return dataBaseDirectory() + "/hexpert/contacts";
}

QString shortcutsDirectory() {
    return configBaseDirectory() + "/hexpert/shortcuts";
}

enum class DirState { Missing, Unsafe, Ready };

DirState inspectPrivateDir(const QString &baseDir, const QString &dirPath) {
    struct stat dst{};
    if (::lstat(QFile::encodeName(dirPath).constData(), &dst) != 0)
        return errno == ENOENT ? DirState::Missing : DirState::Unsafe;
    auto checkNoFollow = [](const QString &p) {
        struct stat st{};
        return ::lstat(QFile::encodeName(p).constData(), &st) == 0
            && S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode)
            && st.st_uid == ::getuid() && (st.st_mode & S_IWOTH) == 0;
    };
    struct stat bst{};
    const bool baseOk = !baseDir.isEmpty()
        && ::stat(QFile::encodeName(baseDir).constData(), &bst) == 0
        && S_ISDIR(bst.st_mode) && bst.st_uid == ::getuid() && (bst.st_mode & S_IWOTH) == 0;
    if (!baseOk || !checkNoFollow(QFileInfo(dirPath).absolutePath()) || !checkNoFollow(dirPath))
        return DirState::Unsafe;
    return DirState::Ready;
}

QStringList vcfFiles(int maxCount = kMaxVcfFiles) {
    const auto dirPath = contactsDirectory();
    if (inspectPrivateDir(dataBaseDirectory(), dirPath) != DirState::Ready)
        return {};
    QDir dir(dirPath);
    QStringList files;
    const auto entries = dir.entryList({"*.vcf", "*.VCF"}, QDir::Files | QDir::Readable, QDir::Name);
    for (const auto &name : entries) {
        if (name.startsWith('.'))
            continue;
        const auto full = dirPath + '/' + name;
        struct stat st{};
        if (::lstat(QFile::encodeName(full).constData(), &st) != 0 || !S_ISREG(st.st_mode)
            || st.st_uid != ::getuid() || (st.st_mode & S_IWOTH) != 0 || st.st_size <= 0
            || st.st_size > kMaxVcfFileBytes)
            continue;
        files.append(full);
        if (files.size() >= maxCount)
            break;
    }
    return files;
}

QString decodeQuotedPrintable(const QByteArray &input) {
    QByteArray out;
    out.reserve(input.size());
    for (int i = 0; i < input.size(); ++i) {
        if (input[i] == '=' && i + 2 < input.size()) {
            bool ok = false;
            const int val = input.mid(i + 1, 2).toInt(&ok, 16);
            if (ok) {
                out.append(static_cast<char>(val));
                i += 2;
                continue;
            }
        }
        out.append(input[i]);
    }
    return QString::fromUtf8(out);
}

QString unescapeVcard(const QString &value) {
    QString out;
    out.reserve(value.size());
    for (int i = 0; i < value.size(); ++i) {
        if (value[i] == '\\' && i + 1 < value.size()) {
            const QChar next = value[++i];
            out.append((next == 'n' || next == 'N') ? QChar(' ') : next);
        } else {
            out.append(value[i]);
        }
    }
    return out.trimmed();
}

struct ContactEntry {
    QString name;
    QString organization;
    QStringList emails;
    QStringList phones;
};

void parseVcfBytes(const QByteArray &raw, QList<ContactEntry> &out, int maxCards = kMaxVcfCards) {
    QByteArray normalized = raw;
    if (normalized.startsWith("\xEF\xBB\xBF"))
        normalized.remove(0, 3);
    normalized.replace("\r\n", "\n");
    normalized.replace('\r', '\n');
    const auto rawLines = normalized.split('\n');
    QList<QByteArray> lines;
    lines.reserve(rawLines.size());
    for (const auto &line : rawLines) {
        if (!lines.isEmpty() && (line.startsWith(' ') || line.startsWith('\t'))) {
            lines.last().append(line.mid(1));
        } else if (!lines.isEmpty() && lines.last().endsWith('=') && lines.last().toUpper().contains("QUOTED-PRINTABLE")) {
            lines.last().chop(1);
            lines.last().append(line);
        } else {
            lines.append(line);
        }
    }

    bool inCard = false;
    ContactEntry current;
    QString structuredName;

    auto flush = [&] {
        if (current.name.isEmpty())
            current.name = structuredName;
        if (!current.name.isEmpty() || !current.organization.isEmpty())
            out.append(current);
        current = {};
        structuredName.clear();
    };

    for (const auto &rawLine : lines) {
        if (out.size() >= maxCards)
            break;
        const auto trimmed = rawLine.trimmed();
        if (trimmed.isEmpty())
            continue;
        if (trimmed.compare("BEGIN:VCARD", Qt::CaseInsensitive) == 0) {
            inCard = true;
            current = {};
            structuredName.clear();
            continue;
        }
        if (trimmed.compare("END:VCARD", Qt::CaseInsensitive) == 0) {
            if (inCard)
                flush();
            inCard = false;
            continue;
        }
        if (!inCard)
            continue;
        const int colon = rawLine.indexOf(':');
        if (colon <= 0)
            continue;
        const auto header = QString::fromUtf8(rawLine.left(colon)).toUpper();
        const auto valueBytes = rawLine.mid(colon + 1);
        const bool qp = header.contains("QUOTED-PRINTABLE");
        auto propName = header.section(';', 0, 0);
        if (const int dot = propName.lastIndexOf('.'); dot >= 0)
            propName = propName.mid(dot + 1);

        auto decodeVal = [&] {
            return unescapeVcard(qp ? decodeQuotedPrintable(valueBytes) : QString::fromUtf8(valueBytes));
        };

        if (propName == "FN") {
            const auto val = decodeVal();
            if (!val.isEmpty() && current.name.isEmpty())
                current.name = val;
        } else if (propName == "N") {
            const auto rawVal = qp ? decodeQuotedPrintable(valueBytes) : QString::fromUtf8(valueBytes);
            const auto parts = rawVal.split(';');
            QStringList ordered;
            for (int idx : {1, 2, 0}) {
                if (idx < parts.size()) {
                    const auto piece = unescapeVcard(parts[idx]);
                    if (!piece.isEmpty())
                        ordered.append(piece);
                }
            }
            if (!ordered.isEmpty() && structuredName.isEmpty())
                structuredName = ordered.join(' ');
        } else if (propName == "ORG") {
            const auto rawVal = qp ? decodeQuotedPrintable(valueBytes) : QString::fromUtf8(valueBytes);
            QStringList parts;
            for (const auto &part : rawVal.split(';')) {
                const auto cleaned = unescapeVcard(part);
                if (!cleaned.isEmpty())
                    parts.append(cleaned);
            }
            if (!parts.isEmpty() && current.organization.isEmpty())
                current.organization = parts.join(' ');
        } else if (propName == "EMAIL") {
            auto email = decodeVal();
            if (email.startsWith("mailto:", Qt::CaseInsensitive))
                email = email.mid(7).trimmed();
            if (isValidEmail(email) && !current.emails.contains(email, Qt::CaseInsensitive))
                current.emails.append(email);
        } else if (propName == "TEL") {
            auto phone = decodeVal();
            if (phone.startsWith("tel:", Qt::CaseInsensitive))
                phone = phone.mid(4).trimmed();
            if (!normalizePhone(phone).isEmpty() && !current.phones.contains(phone))
                current.phones.append(phone);
        }
    }
}

struct ShortcutEntry {
    QString name;
    QString fileName;
    QString executable;
    QString command;
    QString digest;
    DesktopAppPtr app;
};

struct ShortcutScan {
    DirState dirState = DirState::Missing;
    int totalFiles = 0;
    int skippedFiles = 0;
    std::vector<ShortcutEntry> entries;
};

bool loadShortcutFile(const QString &filePath, const QString &fileName, ShortcutEntry &out) {
    QByteArray raw;
    if (!readOwnedRegularFile(filePath, kMaxShortcutBytes, raw))
        return false;
    KeyFilePtr kf(g_key_file_new());
    if (!g_key_file_load_from_data(kf.get(), raw.constData(), static_cast<gsize>(raw.size()), G_KEY_FILE_NONE, nullptr))
        return false;
    StrPtr type(g_key_file_get_string(kf.get(), G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_TYPE, nullptr));
    if (!type || std::strcmp(type.get(), G_KEY_FILE_DESKTOP_TYPE_APPLICATION) != 0)
        return false;
    if (g_key_file_get_boolean(kf.get(), G_KEY_FILE_DESKTOP_GROUP, "DBusActivatable", nullptr))
        return false;
    if (StrPtr workDir(g_key_file_get_string(kf.get(), G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_PATH, nullptr)); workDir) {
        const auto dirStr = QString::fromUtf8(workDir.get()).trimmed();
        if (!dirStr.isEmpty()) {
            const auto checked = validatePath(dirStr, true, true);
            if (!checked.error.isEmpty() || !checked.isDir)
                return false;
        }
    }
    DesktopAppPtr dinfo(g_desktop_app_info_new_from_keyfile(kf.get()));
    if (!dinfo || !isSafeDesktopApp(G_APP_INFO(dinfo.get()), true, true, fileName))
        return false;
    const auto name = QString::fromUtf8(g_app_info_get_name(G_APP_INFO(dinfo.get()))).trimmed();
    if (name.isEmpty() || hasControlChars(name))
        return false;
    out.name = name;
    out.fileName = fileName;
    out.executable = QString::fromUtf8(g_app_info_get_executable(G_APP_INFO(dinfo.get())));
    out.command = QString::fromUtf8(g_app_info_get_commandline(G_APP_INFO(dinfo.get()))).trimmed();
    out.digest = QString::fromLatin1(QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex());
    out.app = std::move(dinfo);
    return true;
}

ShortcutScan scanShortcuts(int maxValid = kMaxShortcutFiles) {
    ShortcutScan scan;
    const auto dirPath = shortcutsDirectory();
    scan.dirState = inspectPrivateDir(configBaseDirectory(), dirPath);
    if (scan.dirState != DirState::Ready)
        return scan;

    QDir dir(dirPath);
    const auto entries = dir.entryList({"*.desktop"}, QDir::Files | QDir::Readable, QDir::Name);
    for (const auto &fileName : entries) {
        if (fileName.startsWith('.'))
            continue;
        if (scan.totalFiles >= kMaxShortcutFiles)
            break;
        ++scan.totalFiles;
        ShortcutEntry entry;
        if (loadShortcutFile(dirPath + '/' + fileName, fileName, entry)) {
            scan.entries.push_back(std::move(entry));
            if (static_cast<int>(scan.entries.size()) >= maxValid)
                break;
        } else {
            ++scan.skippedFiles;
        }
    }
    std::sort(scan.entries.begin(), scan.entries.end(), [](const ShortcutEntry &a, const ShortcutEntry &b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    return scan;
}

bool launchAppWithFiles(GAppInfo *app, const QStringList &paths, QString &error) {
    GList *files = nullptr;
    for (const auto &path : paths)
        files = g_list_append(files, g_file_new_for_path(QFile::encodeName(path).constData()));
    GError *gerr = nullptr;
    const bool ok = g_app_info_launch(app, files, nullptr, &gerr);
    g_list_free_full(files, g_object_unref);
    ErrorPtr err(gerr);
    if (!ok) {
        error = err && err->message ? QString::fromUtf8(err->message) : "Could not launch application.";
        return false;
    }
    return true;
}

bool launchAppWithUri(GAppInfo *app, const QString &uri, QString &error) {
    GList *uris = g_list_append(nullptr, g_strdup(uri.toUtf8().constData()));
    GError *gerr = nullptr;
    const bool ok = g_app_info_launch_uris(app, uris, nullptr, &gerr);
    g_list_free_full(uris, g_free);
    ErrorPtr err(gerr);
    if (!ok) {
        error = err && err->message ? QString::fromUtf8(err->message) : "Could not launch application.";
        return false;
    }
    return true;
}

bool revealViaDbus(const QString &path) {
    if (qEnvironmentVariableIsEmpty("DBUS_SESSION_BUS_ADDRESS"))
        return false;
    GError *gerr = nullptr;
    BusPtr bus(g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &gerr));
    ErrorPtr err(gerr);
    if (!bus)
        return false;
    const auto uri = QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded).toUtf8();
    const char *uris[] = {uri.constData(), nullptr};
    gerr = nullptr;
    VariantPtr reply(g_dbus_connection_call_sync(
        bus.get(),
        "org.freedesktop.FileManager1",
        "/org/freedesktop/FileManager1",
        "org.freedesktop.FileManager1",
        "ShowItems",
        g_variant_new("(^ass)", uris, ""),
        nullptr,
        G_DBUS_CALL_FLAGS_NONE,
        2000,
        nullptr,
        &gerr));
    ErrorPtr callErr(gerr);
    return reply != nullptr;
}

QByteArray encodeQueryValue(const QString &value) {
    return QUrl::toPercentEncoding(value, "", " ");
}

QString encodeUriAddress(const QString &addr) {
    return QString::fromLatin1(QUrl::toPercentEncoding(addr, "@.+_-"));
}

QJsonObject schemaFor(const QString &tool) {
    auto make = [](const QString &name, const QString &description, const QJsonObject &props = {}, const QJsonArray &required = {}) {
        const QJsonObject schema{{"type", "object"}, {"properties", props}, {"required", required}, {"additionalProperties", false}};
        return QJsonObject{{"name", name}, {"description", description}, {"inputSchema", schema}};
    };
    auto text = [](const QString &description) {
        return QJsonObject{{"type", "string"}, {"description", description}};
    };
    const QJsonObject path = text("An absolute path inside the home folder. A leading ~ means the home folder.");
    const QJsonObject paths{{"type", "array"}, {"items", path}, {"minItems", 1}, {"maxItems", kMaxPathsArg}};

    if (tool == "find_files")
        return make(tool, "Search files inside the home folder by name and text content, newest first.",
            {{"query", text("Words to look for in names and contents.")},
             {"folder", path},
             {"names_only", QJsonObject{{"type", "boolean"}, {"description", "Match file names only."}}},
             {"limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 100}}}},
            {"query"});
    if (tool == "list_folder")
        return make(tool, "List a folder's files and subfolders, newest first.", {{"path", path}}, {"path"});
    if (tool == "open")
        return make(tool, "Open a file, folder or http/https URL in its default app or a named one, or reveal a file in the file manager.",
            {{"target", text("A path inside the home folder or an http/https URL.")},
             {"app", text("An installed app name or desktop ID.")},
             {"reveal", QJsonObject{{"type", "boolean"}, {"description", "Highlight the item in the file manager instead of opening it."}}}},
            {"target"});
    if (tool == "create_folder")
        return make(tool, "Create a folder inside the home folder, with any missing parent folders.", {{"path", path}}, {"path"});
    if (tool == "move_files")
        return make(tool, "Move files or folders into a folder, creating it if needed. Never replaces an existing item.",
            {{"paths", paths}, {"destination", path}}, {"paths", "destination"});
    if (tool == "copy_files")
        return make(tool, "Copy files or folders into a folder, creating it if needed. Never replaces an existing item.",
            {{"paths", paths}, {"destination", path}}, {"paths", "destination"});
    if (tool == "zip_files")
        return make(tool, "Compress files or folders into a new .zip file.",
            {{"paths", paths}, {"destination", text("The new .zip file's absolute path inside the home folder.")}},
            {"paths", "destination"});
    if (tool == "trash_files")
        return make(tool, "Move files or folders to the Trash, after the user approves.", {{"paths", paths}}, {"paths"});
    if (tool == "find_contact")
        return make(tool, "Look up people in local opt-in contacts (.vcf) by name, with their email addresses and phone numbers.",
            {{"name", text("A name or part of one.")}}, {"name"});
    if (tool == "draft_email")
        return make(tool, "Open a new email draft in the default mail app with recipients, subject, body and optional attachments, for the user to review and send.",
            {{"to", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}, {"minItems", 1}, {"maxItems", kMaxRecipientsArg}, {"description", "Email addresses."}}},
             {"subject", text("The subject.")},
             {"body", text("The message, in plain text.")},
             {"attachments", QJsonObject{{"type", "array"}, {"items", path}, {"maxItems", kMaxAttachmentsArg}, {"description", "Existing local files inside the home folder to attach."}}}},
            {"to", "subject", "body"});
    if (tool == "draft_message")
        return make(tool, "Open an unsent draft message in an installed messaging app for the user to review and send. Never sends the message. The recipient is a phone number or messaging address; use find_contact first for a name.",
            {{"to", text("A phone number or messaging address.")},
             {"text", text("The unsent draft message text.")}},
            {"to", "text"});
    if (tool == "list_shortcuts")
        return make(tool, "List the user's configured desktop shortcuts.");
    if (tool == "run_shortcut")
        return make(tool, "Launch one of the user's configured desktop shortcuts, after the user approves.",
            {{"name", text("The shortcut's name.")}}, {"name"});
    return {};
}

QString validateArguments(const QJsonObject &schema, const QJsonObject &args) {
    const auto props = schema["properties"].toObject();
    for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
        if (!props.contains(it.key()))
            return "Unexpected argument: " + it.key();
    }
    for (const QJsonValue req : schema["required"].toArray()) {
        const auto key = req.toString();
        if (!args.contains(key))
            return "Missing argument: " + key;
    }
    for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
        const auto prop = props[it.key()].toObject();
        const auto type = prop["type"].toString();
        const auto &val = it.value();
        if (type == "string" && !val.isString())
            return "Argument " + it.key() + " must be a string.";
        if (type == "boolean" && !val.isBool())
            return "Argument " + it.key() + " must be a boolean.";
        if (type == "integer") {
            if (!val.isDouble() || std::floor(val.toDouble()) != val.toDouble())
                return "Argument " + it.key() + " must be an integer.";
            const qint64 n = static_cast<qint64>(val.toDouble());
            if ((prop.contains("minimum") && n < prop["minimum"].toInteger())
                || (prop.contains("maximum") && n > prop["maximum"].toInteger()))
                return "Argument " + it.key() + " is out of range.";
        }
        if (type == "array") {
            if (!val.isArray())
                return "Argument " + it.key() + " must be an array.";
            const auto arr = val.toArray();
            if (prop.contains("minItems") && arr.size() < prop["minItems"].toInt())
                return "Argument " + it.key() + " must not be empty.";
            if (prop.contains("maxItems") && arr.size() > prop["maxItems"].toInt())
                return "Argument " + it.key() + " has too many items.";
            for (const QJsonValue item : arr)
                if (!item.isString())
                    return "Argument " + it.key() + " must contain only strings.";
        }
    }
    return {};
}

bool matchesTokens(const QString &haystackFolded, const QStringList &tokens) {
    for (const auto &token : tokens) {
        if (!haystackFolded.contains(token))
            return false;
    }
    return true;
}

bool fileContentMatches(const QString &path, const QStringList &tokens, qint64 &budgetBytes) {
    if (budgetBytes <= 0)
        return false;
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > kMaxSearchFileBytes) {
        ::close(fd);
        return false;
    }
    QByteArray data;
    const bool ok = readAllFd(fd, std::min<qint64>(st.st_size, budgetBytes), data);
    ::close(fd);
    if (!ok || data.isEmpty())
        return false;
    budgetBytes -= data.size();
    if (data.contains('\0'))
        return false;
    return matchesTokens(foldText(QString::fromUtf8(data)), tokens);
}

QJsonObject performFindFiles(const QJsonObject &args) {
    const auto query = args["query"].toString().trimmed();
    if (query.isEmpty() || query.size() > 200 || hasControlChars(query))
        return fail("Pass a non-empty search query.");
    const auto folderArg = args.contains("folder") ? args["folder"].toString() : QStringLiteral("~");
    const auto root = validatePath(folderArg, true, true);
    if (!root.error.isEmpty())
        return fail(root.error);
    if (!root.isDir)
        return fail("Search folder must be a directory.");

    const bool namesOnly = args["names_only"].toBool(false);
    const int limit = args.contains("limit") ? args["limit"].toInt(20) : 20;
    const auto tokens = foldText(query).split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
    if (tokens.isEmpty())
        return fail("Pass a non-empty search query.");

    const auto blocked = blockedRoots(homeCanonical());
    QList<FileEntry> matches;
    struct StackItem { QString path; int depth; };
    QList<StackItem> stack{{root.path, 0}};
    QElapsedTimer timer;
    timer.start();
    int visited = 0;
    qint64 contentBudget = kMaxSearchTotalBytes;
    bool truncated = false;

    while (!stack.isEmpty()) {
        if (visited >= kMaxSearchEntries || matches.size() >= kMaxSearchMatches || timer.elapsed() >= kMaxSearchMs) {
            truncated = true;
            break;
        }
        const auto current = stack.takeLast();
        QDir dir(current.path);
        const auto names = dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDir::Name);
        for (const auto &name : names) {
            if (visited >= kMaxSearchEntries || matches.size() >= kMaxSearchMatches || timer.elapsed() >= kMaxSearchMs) {
                truncated = true;
                break;
            }
            const auto child = current.path + '/' + name;
            struct stat st{};
            if (::lstat(QFile::encodeName(child).constData(), &st) != 0 || S_ISLNK(st.st_mode))
                continue;
            const bool isDir = S_ISDIR(st.st_mode);
            const bool isReg = S_ISREG(st.st_mode);
            if ((!isDir && !isReg) || isSensitiveSegment(name) || isBlockedPath(child, blocked))
                continue;
            ++visited;
            const bool nameMatch = matchesTokens(foldText(name), tokens);
            const bool matched = nameMatch || (!namesOnly && isReg && fileContentMatches(child, tokens, contentBudget));
            if (matched)
                matches.append({child, st});
            if (isDir && current.depth < kMaxSearchDepth)
                stack.append({child, current.depth + 1});
        }
    }

    std::sort(matches.begin(), matches.end(), newerFirst);

    QJsonArray files;
    QStringList lines;
    const int count = std::min<int>(limit, matches.size());
    for (int i = 0; i < count; ++i) {
        files.append(fileInfoJson(matches[i].path, matches[i].st));
        lines.append(matches[i].path);
    }
    const auto text = lines.isEmpty() ? ("No files found for “" + query + "”.") : lines.join('\n');
    return {{"files", files}, {"truncated", truncated || matches.size() > limit}, {"text", text}};
}

QJsonObject performListFolder(const QJsonObject &args) {
    const auto checked = validatePath(args["path"].toString(), true, true);
    if (!checked.error.isEmpty())
        return fail(checked.error);
    if (!checked.isDir)
        return fail("Path is not a folder.");

    const auto blocked = blockedRoots(homeCanonical());
    QList<FileEntry> items;
    QDir dir(checked.path);
    const auto names = dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDir::Name);
    int scanned = 0;
    bool scanTruncated = false;
    for (const auto &name : names) {
        if (++scanned > kMaxSearchEntries) {
            scanTruncated = true;
            break;
        }
        const auto child = checked.path + '/' + name;
        struct stat st{};
        if (::lstat(QFile::encodeName(child).constData(), &st) != 0 || S_ISLNK(st.st_mode))
            continue;
        if ((!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) || isSensitiveSegment(name) || isBlockedPath(child, blocked))
            continue;
        items.append({child, st});
    }

    std::sort(items.begin(), items.end(), newerFirst);

    QJsonArray entries;
    QStringList lines;
    const int count = std::min<int>(kMaxListEntries, items.size());
    for (int i = 0; i < count; ++i) {
        entries.append(fileInfoJson(items[i].path, items[i].st));
        lines.append(items[i].path);
    }
    return {{"entries", entries}, {"truncated", scanTruncated || items.size() > kMaxListEntries},
            {"text", lines.isEmpty() ? "The folder is empty." : lines.join('\n')}};
}

QString guessMimeType(const QString &path, bool isDir) {
    if (isDir)
        return QStringLiteral("inode/directory");
    QByteArray sample;
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        char buf[4096];
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n > 0)
            sample = QByteArray(buf, static_cast<int>(n));
        ::close(fd);
    }
    gboolean uncertain = FALSE;
    StrPtr ct(g_content_type_guess(
        QFile::encodeName(QFileInfo(path).fileName()).constData(),
        sample.isEmpty() ? nullptr : reinterpret_cast<const guchar *>(sample.constData()),
        static_cast<gsize>(sample.size()),
        &uncertain));
    if (!ct)
        return {};
    StrPtr mime(g_content_type_get_mime_type(ct.get()));
    return mime ? QString::fromUtf8(mime.get()) : QString::fromUtf8(ct.get());
}

QJsonObject performOpen(const QJsonObject &args) {
    const auto target = args["target"].toString().trimmed();
    const bool reveal = args["reveal"].toBool(false);
    const auto appName = args.contains("app") ? args["app"].toString().trimmed() : QString{};
    if (target.isEmpty() || hasControlChars(target))
        return fail("Pass a valid path or http/https URL.");

    static const QRegularExpression uriScheme(R"(\A[A-Za-z][A-Za-z0-9+.-]*:)");
    if (!target.startsWith('/') && !target.startsWith('~') && uriScheme.match(target).hasMatch()) {
        if (reveal)
            return fail("Cannot reveal a URL.");
        if (target.size() > kMaxUrlLen)
            return fail("URL is too long.");
        const QUrl url(target, QUrl::StrictMode);
        const auto scheme = url.scheme().toLower();
        if (!url.isValid() || (scheme != "http" && scheme != "https") || url.host().isEmpty())
            return fail("Only http and https URLs can be opened.");
        if (!url.userInfo().isEmpty())
            return fail("URLs with embedded credentials cannot be opened.");
        QString err;
        AppPtr app = appName.isEmpty() ? resolveUriHandler(scheme.toLatin1().constData()).app : findNamedApp(appName, err);
        if (!app)
            return fail(err.isEmpty() ? "No browser is available to open that URL." : err);
        if (!launchAppWithUri(app.get(), url.toString(QUrl::FullyEncoded), err))
            return fail(err);
        return {{"ok", true}, {"text", "Opened " + target + "."}};
    }

    const auto checked = validatePath(target, true, !reveal);
    if (!checked.error.isEmpty())
        return fail(checked.error);
    if (reveal) {
        if (!appName.isEmpty())
            return fail("Do not pass app when reveal is true.");
        if (revealViaDbus(checked.path))
            return {{"ok", true}, {"text", "Revealed " + checked.path + "."}};
        auto fm = resolveMimeHandler("inode/directory");
        if (!fm.app)
            return fail("No file manager is available to reveal that item.");
        const auto parent = QFileInfo(checked.path).absolutePath();
        QString err;
        if (!launchAppWithFiles(fm.app.get(), {parent}, err))
            return fail(err);
        return {{"ok", true}, {"text", "Revealed " + checked.path + "."}};
    }

    if (checked.isFile && isExecutableScriptOrLauncher(checked.path))
        return fail("Executable files and scripts cannot be launched with open.");

    const auto mime = guessMimeType(checked.path, checked.isDir);
    if (checked.isFile && isBlockedMimeType(mime))
        return fail("Executable files and scripts cannot be launched with open.");

    QString err;
    AppPtr app = !appName.isEmpty() ? findNamedApp(appName, err)
                                    : (!mime.isEmpty() ? resolveMimeHandler(mime).app : nullptr);
    if (!app)
        return fail(err.isEmpty() ? "No application is available to open that item." : err);
    if (!launchAppWithFiles(app.get(), {checked.path}, err))
        return fail(err);
    return {{"ok", true}, {"text", "Opened " + checked.path + "."}};
}

QJsonObject performCreateFolder(const QJsonObject &args) {
    const auto checked = validatePath(args["path"].toString(), false, false);
    if (!checked.error.isEmpty())
        return fail(checked.error);
    QString err;
    if (!createDirsSafe(checked.path, err))
        return fail(err);
    return {{"ok", true}, {"path", checked.path}, {"text", "Created " + checked.path + "."}};
}

bool collectBatchSources(const QJsonArray &rawPaths, const QString &destPath, bool requireUniqueBase,
                         const QStringList &blocked, QStringList &sources, QString &error) {
    QSet<QString> seenNames;
    QSet<QString> seenSources;
    for (const QJsonValue item : rawPaths) {
        const auto src = validatePath(item.toString(), true, false);
        if (!src.error.isEmpty()) {
            error = src.error;
            return false;
        }
        if (containsBlockedPath(src.path, blocked)) {
            error = "Cannot modify a folder containing protected application or system paths.";
            return false;
        }
        if (seenSources.contains(src.path)) {
            error = "Duplicate source path: " + src.path + ".";
            return false;
        }
        seenSources.insert(src.path);
        if (!destPath.isEmpty() && src.isDir && isPathWithin(destPath, src.path)) {
            error = "Cannot place a folder inside itself.";
            return false;
        }
        if (requireUniqueBase) {
            const auto base = QFileInfo(src.path).fileName();
            if (seenNames.contains(base)) {
                error = "Two items have the same name, so nothing was changed.";
                return false;
            }
            seenNames.insert(base);
        }
        sources.append(src.path);
    }
    return true;
}

QJsonObject performMoveOrCopy(const QJsonObject &args, bool move) {
    const auto dest = validatePath(args["destination"].toString(), false, true);
    if (!dest.error.isEmpty())
        return fail(dest.error);
    if (dest.exists && !dest.isDir)
        return fail("Destination exists and is not a folder.");

    const auto blocked = blockedRoots(homeCanonical());
    QStringList sources;
    QString err;
    if (!collectBatchSources(args["paths"].toArray(), dest.path, true, blocked, sources, err))
        return fail(err);

    QStringList targets;
    targets.reserve(sources.size());
    for (const auto &src : sources) {
        const auto target = dest.path + '/' + QFileInfo(src).fileName();
        struct stat st{};
        if (::lstat(QFile::encodeName(target).constData(), &st) == 0)
            return fail("Already there, so nothing was changed: " + target + ".");
        targets.append(target);
    }

    if (!move) {
        TreeBudget budget;
        for (const auto &src : sources) {
            if (!scanSafeTree(src, 0, budget, blocked, err))
                return fail(err);
        }
    }
    if (!createDirsSafe(dest.path, err))
        return fail(err);

    QJsonArray done;
    TreeBudget copyBudget;
    for (int i = 0; i < sources.size(); ++i) {
        const bool ok = move ? renameNoReplace(sources[i], targets[i], err)
                             : copyTreeExcl(sources[i], targets[i], 0, copyBudget, blocked, err);
        if (!ok)
            return fail(err);
        done.append(targets[i]);
    }
    const auto verb = move ? "Moved " : "Copied ";
    const auto key = move ? "moved" : "copied";
    return {{"ok", true}, {key, done},
            {"text", QString("%1%2 item%3 to %4.").arg(verb).arg(sources.size()).arg(sources.size() == 1 ? "" : "s", dest.path)}};
}

QJsonObject performZipFiles(const QJsonObject &args) {
    const auto archiver = archiverProgram();
    if (archiver.isEmpty())
        return fail("No zip archiver (bsdtar or zip) is installed.");
    const auto dest = validatePath(args["destination"].toString(), false, false);
    if (!dest.error.isEmpty())
        return fail(dest.error);
    if (!dest.path.endsWith(".zip", Qt::CaseInsensitive))
        return fail("The destination must end in .zip.");
    if (dest.exists)
        return fail(dest.path + " already exists.");
    const auto parentPath = QFileInfo(dest.path).absolutePath();
    const auto parentChecked = validatePath(parentPath, false, true);
    if (!parentChecked.error.isEmpty())
        return fail(parentChecked.error);
    if (parentChecked.exists && !parentChecked.isDir)
        return fail("Destination parent is not a folder.");

    const auto blocked = blockedRoots(homeCanonical());
    QStringList sources;
    QString err;
    if (!collectBatchSources(args["paths"].toArray(), dest.path, true, blocked, sources, err))
        return fail(err);

    TreeBudget scanBudget;
    for (const auto &src : sources) {
        if (!scanSafeTree(src, 0, scanBudget, blocked, err))
            return fail(err);
    }

    QTemporaryDir staging;
    if (!staging.isValid())
        return fail("Could not create temporary staging folder.");
    const auto stageRoot = staging.filePath("stage");
    if (!QDir().mkdir(stageRoot))
        return fail("Could not prepare staging folder.");

    TreeBudget stageBudget;
    QString entryName;
    if (sources.size() == 1) {
        entryName = QFileInfo(sources.first()).fileName();
        if (!copyTreeExcl(sources.first(), stageRoot + '/' + entryName, 0, stageBudget, blocked, err))
            return fail(err);
    } else {
        entryName = QFileInfo(dest.path).completeBaseName();
        if (entryName.isEmpty() || entryName.startsWith('.'))
            entryName = "archive";
        const auto bundleDir = stageRoot + '/' + entryName;
        if (!QDir().mkdir(bundleDir))
            return fail("Could not prepare archive folder.");
        for (const auto &src : sources) {
            if (!copyTreeExcl(src, bundleDir + '/' + QFileInfo(src).fileName(), 0, stageBudget, blocked, err))
                return fail(err);
        }
    }

    const auto tempZip = staging.filePath("output.zip");
    QProcess proc;
    proc.setWorkingDirectory(stageRoot);
    proc.setStandardInputFile(QProcess::nullDevice());
    const bool useBsdtar = QFileInfo(archiver).fileName() == "bsdtar";
    if (useBsdtar)
        // Prefix with "./" so bsdtar never interprets leading '@' as archive inclusion or '-' as flags.
        proc.start(archiver, {"-c", "-f", tempZip, "--format", "zip", "-s", ",^\\./,,", "--", "./" + entryName});
    else
        proc.start(archiver, {"-r", "-q", tempZip, "--", entryName});
    if (!proc.waitForStarted(5000))
        return fail("Could not start zip archiver.");
    if (!proc.waitForFinished(30000)) {
        proc.kill();
        proc.waitForFinished(1000);
        return fail("Zip compression timed out.");
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0 || !QFileInfo(tempZip).isFile()) {
        const auto msg = QString::fromUtf8(proc.readAllStandardError().left(500)).trimmed();
        return fail(msg.isEmpty() ? "Could not create zip archive." : msg);
    }

    if (!createDirsSafe(parentPath, err))
        return fail(err);
    const auto tempEnc = QFile::encodeName(tempZip);
    const auto destEnc = QFile::encodeName(dest.path);
    if (::syscall(SYS_renameat2, AT_FDCWD, tempEnc.constData(), AT_FDCWD, destEnc.constData(), RENAME_NOREPLACE) != 0) {
        if (errno == EEXIST)
            return fail(dest.path + " already exists.");
        // Cross-filesystem move from TMPDIR to HOME: copy with O_EXCL so overwrite is impossible.
        if ((errno != EXDEV && errno != ENOSYS && errno != EINVAL)
            || !copyRegularFileExcl(tempZip, dest.path, kMaxTreeBytes, nullptr, err))
            return fail(err.isEmpty() ? ("Could not create " + dest.path + ".") : err);
    }
    return {{"ok", true}, {"path", dest.path}, {"text", "Created " + dest.path + "."}};
}

QJsonObject performTrashFiles(const QJsonObject &args) {
    const auto blocked = blockedRoots(homeCanonical());
    QStringList paths;
    QSet<QString> seen;
    for (const QJsonValue item : args["paths"].toArray()) {
        const auto checked = validatePath(item.toString(), true, false);
        if (!checked.error.isEmpty())
            return fail(checked.error);
        if (containsBlockedPath(checked.path, blocked))
            return fail("Cannot move a folder containing protected application or system paths to the Trash.");
        if (seen.contains(checked.path))
            continue;
        seen.insert(checked.path);
        paths.append(checked.path);
    }
    QJsonArray trashed;
    for (const auto &path : paths) {
        FilePtr file(g_file_new_for_path(QFile::encodeName(path).constData()));
        GError *gerr = nullptr;
        const bool ok = g_file_trash(file.get(), nullptr, &gerr);
        ErrorPtr err(gerr);
        if (!ok) {
            const auto msg = err && err->message ? QString::fromUtf8(err->message) : "Could not move item to Trash.";
            return fail(msg);
        }
        trashed.append(path);
    }
    return {{"ok", true}, {"trashed", trashed},
            {"text", QString("Moved %1 item%2 to the Trash.").arg(paths.size()).arg(paths.size() == 1 ? "" : "s")}};
}

QList<ContactEntry> loadContacts(const QStringList &files, int maxCards = kMaxVcfCards) {
    QList<ContactEntry> all;
    qint64 totalBytes = 0;
    for (const auto &filePath : files) {
        const qint64 remaining = kMaxVcfTotalBytes - totalBytes;
        if (remaining <= 0 || all.size() >= maxCards)
            break;
        QByteArray bytes;
        if (!readOwnedRegularFile(filePath, std::min<qint64>(kMaxVcfFileBytes, remaining), bytes, true))
            continue;
        totalBytes += bytes.size();
        parseVcfBytes(bytes, all, maxCards);
    }
    return all;
}

QJsonObject performFindContact(const QJsonObject &args) {
    const auto query = args["name"].toString().trimmed();
    if (query.isEmpty() || query.size() > 120 || hasControlChars(query))
        return fail("Pass a contact name to search for.");
    const auto files = vcfFiles();
    if (files.isEmpty())
        return fail("No local contacts (.vcf) found in ~/.local/share/hexpert/contacts.");

    const auto all = loadContacts(files);
    const auto tokens = foldText(query).split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
    const auto queryFolded = foldText(query);
    struct Scored { ContactEntry contact; bool exact; };
    QList<Scored> matched;
    for (const auto &c : all) {
        const auto haystack = foldText(c.name + ' ' + c.organization);
        if (!matchesTokens(haystack, tokens))
            continue;
        matched.append({c, foldText(c.name) == queryFolded});
    }
    std::sort(matched.begin(), matched.end(), [](const Scored &a, const Scored &b) {
        if (a.exact != b.exact)
            return a.exact > b.exact;
        return a.contact.name.compare(b.contact.name, Qt::CaseInsensitive) < 0;
    });

    QJsonArray contacts;
    QStringList lines;
    const int count = std::min<int>(kMaxContactsReturn, matched.size());
    for (int i = 0; i < count; ++i) {
        const auto &c = matched[i].contact;
        contacts.append(QJsonObject{
            {"name", c.name},
            {"organization", c.organization},
            {"emails", QJsonArray::fromStringList(c.emails)},
            {"phones", QJsonArray::fromStringList(c.phones)}
        });
        QStringList fields;
        if (!c.name.isEmpty())
            fields.append(c.name);
        if (!c.organization.isEmpty())
            fields.append(c.organization);
        fields.append(c.phones);
        fields.append(c.emails);
        lines.append(fields.join(" · "));
    }
    const auto text = lines.isEmpty() ? ("No contacts found for “" + query + "”.") : lines.join('\n');
    return {{"contacts", contacts}, {"text", text}};
}

QJsonObject performDraftEmail(const QJsonObject &args) {
    auto handler = resolveUriHandler("mailto");
    if (!handler.app)
        return fail("No mail application is configured for mailto links.");

    QStringList recipients;
    for (const QJsonValue item : args["to"].toArray()) {
        const auto addr = item.toString().trimmed();
        if (!isValidEmail(addr))
            return fail("Invalid email address: " + addr);
        const auto encoded = encodeUriAddress(addr);
        if (!recipients.contains(encoded, Qt::CaseInsensitive))
            recipients.append(encoded);
    }
    const auto subject = args["subject"].toString();
    const auto body = args["body"].toString();
    if (subject.size() > kMaxSubjectLen || hasControlChars(subject))
        return fail("Pass a valid email subject without control characters.");
    if (body.size() > kMaxEmailBodyLen || hasControlChars(body, true))
        return fail("Pass valid plain-text email body content.");

    QStringList params;
    if (!subject.isEmpty())
        params.append("subject=" + QString::fromLatin1(encodeQueryValue(subject)));
    if (!body.isEmpty())
        params.append("body=" + QString::fromLatin1(encodeQueryValue(body)));
    const QString uri = "mailto:" + recipients.join(',') + (params.isEmpty() ? QString{} : ('?' + params.join('&')));
    if (uri.toUtf8().size() > kMaxUriLen)
        return fail("Email draft is too large for a mailto URI.");

    const auto rawAttachments = args["attachments"].toArray();
    if (rawAttachments.isEmpty()) {
        QString err;
        if (!launchAppWithUri(handler.app.get(), uri, err))
            return fail(err);
        return {{"ok", true}, {"app", handler.name},
                {"text", "Opened an email draft in " + handler.name + " for the user to review and send."}};
    }

    if (!supportsEmailAttachments(handler.app.get()))
        return fail("The default mail application (" + handler.name + ") does not support local file attachments.");
    const auto xdgEmail = QStandardPaths::findExecutable("xdg-email");
    if (xdgEmail.isEmpty())
        return fail("Email attachments require xdg-email, which is not installed.");

    QStringList attachments;
    qint64 totalBytes = 0;
    qint64 projectedUriBytes = uri.toUtf8().size();
    for (const QJsonValue item : rawAttachments) {
        const auto checked = validatePath(item.toString(), true, false);
        if (!checked.error.isEmpty())
            return fail(checked.error);
        if (!checked.isFile)
            return fail("Only regular files can be attached.");
        if (checked.path.contains('\'') || checked.path.contains('"')
            || checked.path.contains(',') || checked.path.contains('\\'))
            return fail("Attachment paths cannot contain quotes, commas, or backslashes.");
        if (attachments.contains(checked.path))
            continue;
        const int fd = ::open(QFile::encodeName(checked.path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0)
            return fail("Could not read attachment: " + checked.path + ".");
        struct stat st{};
        const bool ok = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
        ::close(fd);
        if (!ok)
            return fail("Only regular files can be attached.");
        if (st.st_size < 0 || st.st_size > kMaxTreeBytes - totalBytes)
            return fail("Total attachment size exceeds the 100 MB limit.");
        totalBytes += st.st_size;
        projectedUriBytes += 8 + encodeQueryValue(checked.path).size();
        if (projectedUriBytes > kMaxUriLen)
            return fail("Email draft with attachments is too large.");
        attachments.append(checked.path);
    }

    QStringList argv{"--utf8"};
    for (const auto &path : attachments) {
        argv.append("--attach");
        argv.append(path);
    }
    argv.append(uri);

    QProcess proc;
    proc.setProgram(xdgEmail);
    proc.setArguments(argv);
    proc.setStandardInputFile(QProcess::nullDevice());
    proc.setStandardOutputFile(QProcess::nullDevice());
    proc.setStandardErrorFile(QProcess::nullDevice());
    auto env = QProcessEnvironment::systemEnvironment();
    env.remove("MAILER");
    env.remove("XDG_UTILS_DEBUG_LEVEL");
    proc.setProcessEnvironment(env);
    if (!proc.startDetached())
        return fail("Could not start xdg-email.");

    return {{"ok", true},
            {"app", handler.name},
            {"attachments", QJsonArray::fromStringList(attachments)},
            {"attachmentsVerified", false},
            {"text", QString("Opened an email draft in %1 via xdg-email with %2 attachment%3 requested. "
                             "Some mail apps ignore attachments from xdg-email; verify they are attached before sending.")
                         .arg(handler.name)
                         .arg(attachments.size())
                         .arg(attachments.size() == 1 ? "" : "s")}};
}

QJsonObject performDraftMessage(const QJsonObject &args) {
    const auto to = args["to"].toString().trimmed();
    const auto text = args["text"].toString();
    if (to.isEmpty() || to.size() > 254 || hasControlChars(to))
        return fail("Pass a valid phone number or messaging address.");
    if (text.trimmed().isEmpty() || text.size() > kMaxMessageLen || hasControlChars(text, true))
        return fail("Pass a non-empty message up to 2000 characters.");

    ResolvedHandler handler;
    QString uri;
    if (const auto phone = normalizePhone(to); !phone.isEmpty()) {
        handler = resolveUriHandler("sms");
        if (!handler.app)
            return fail("No messaging application is configured for SMS links.");
        uri = "sms:" + phone + "?body=" + QString::fromLatin1(encodeQueryValue(text));
    } else if (isValidEmail(to)) {
        handler = resolveUriHandler("xmpp");
        if (!handler.app)
            return fail("No messaging application is configured for XMPP addresses.");
        uri = "xmpp:" + encodeUriAddress(to) + "?message;body=" + QString::fromLatin1(encodeQueryValue(text));
    } else {
        return fail("Pass a valid phone number or messaging address.");
    }

    QString err;
    if (!launchAppWithUri(handler.app.get(), uri, err))
        return fail(err);
    return {{"ok", true}, {"app", handler.name}, {"text", "Opened an unsent draft in " + handler.name + "."}};
}

QJsonObject performListShortcuts() {
    const auto scan = scanShortcuts();
    QJsonArray names;
    QStringList lines;
    for (const auto &entry : scan.entries) {
        names.append(entry.name);
        lines.append(entry.name);
    }
    return {{"shortcuts", names}, {"text", lines.isEmpty() ? "No shortcuts found." : lines.join('\n')}};
}

bool resolveShortcutByName(const QString &rawName, ShortcutEntry &matched, QJsonObject &errorReply) {
    const auto name = rawName.trimmed();
    if (name.isEmpty() || name.size() > 120 || hasControlChars(name)) {
        errorReply = fail("Pass a valid shortcut name.", "invalid_name");
        return false;
    }
    auto scan = scanShortcuts();
    if (scan.entries.empty()) {
        errorReply = fail("No configured shortcuts found in ~/.config/hexpert/shortcuts.", "shortcuts_unavailable");
        return false;
    }
    int foundIndex = -1;
    int matches = 0;
    for (int i = 0; i < static_cast<int>(scan.entries.size()); ++i) {
        if (scan.entries[i].name.compare(name, Qt::CaseInsensitive) == 0) {
            if (++matches == 1)
                foundIndex = i;
        }
    }
    if (matches == 0) {
        errorReply = fail("Shortcut not found: “" + name + "”.", "shortcut_not_found");
        return false;
    }
    if (matches > 1) {
        errorReply = fail("Multiple shortcuts match “" + name + "”.", "shortcut_ambiguous");
        return false;
    }
    matched = std::move(scan.entries[foundIndex]);
    return true;
}

QJsonObject launchResolvedShortcut(ShortcutEntry &entry) {
    QString err;
    if (!launchAppWithFiles(G_APP_INFO(entry.app.get()), {}, err))
        return fail(err, "launch_failed");
    QJsonObject result{
        {"ok", true},
        {"name", entry.name},
        {"text", "Launched shortcut “" + entry.name + "”."}
    };
    result.insert("digest", entry.digest);
    return result;
}

struct ContactsProbe {
    bool available = false;
    QString code = "ready";
    QString error;
    QStringList files;
    QJsonArray missing;
};

ContactsProbe probeContacts() {
    ContactsProbe p;
    const auto dirState = inspectPrivateDir(dataBaseDirectory(), contactsDirectory());
    if (dirState == DirState::Missing) {
        p.code = "contacts_dir_missing";
        p.error = "Add .vcf files to ~/.local/share/hexpert/contacts.";
        p.missing.append("contacts_dir");
    } else if (dirState == DirState::Unsafe) {
        p.code = "contacts_dir_unsafe";
        p.error = "Contacts folder has unsafe ownership or permissions.";
        p.missing.append("contacts_dir");
    } else {
        p.files = vcfFiles();
        p.available = !p.files.isEmpty();
        if (!p.available) {
            p.code = "contacts_no_files";
            p.error = "No readable .vcf files found in ~/.local/share/hexpert/contacts.";
            p.missing.append("vcf_files");
        }
    }
    return p;
}

struct ShortcutsProbe {
    bool available = false;
    QString code = "ready";
    QString error;
    int count = 0;
    int skipped = 0;
    QJsonArray missing;
};

ShortcutsProbe probeShortcuts() {
    ShortcutsProbe p;
    const auto scan = scanShortcuts();
    p.count = static_cast<int>(scan.entries.size());
    p.skipped = scan.skippedFiles;
    p.available = p.count > 0;
    if (scan.dirState == DirState::Missing) {
        p.code = "shortcuts_dir_missing";
        p.error = "Add .desktop launchers to ~/.config/hexpert/shortcuts.";
        p.missing.append("shortcuts_dir");
    } else if (scan.dirState == DirState::Unsafe) {
        p.code = "shortcuts_dir_unsafe";
        p.error = "Shortcuts folder has unsafe ownership or permissions.";
        p.missing.append("shortcuts_dir");
    } else if (scan.totalFiles == 0) {
        p.code = "shortcuts_no_files";
        p.error = "No .desktop files found in ~/.config/hexpert/shortcuts.";
        p.missing.append("shortcuts");
    } else if (!p.available) {
        p.code = "shortcuts_none_valid";
        p.error = "No valid safe shortcuts found in ~/.config/hexpert/shortcuts.";
        p.missing.append("shortcuts");
    }
    return p;
}
}

namespace Integrations {

QJsonObject status() {
    const bool homeOk = homeReady();
    const bool hasArchiver = !archiverProgram().isEmpty();
    const auto fileManager = resolveMimeHandler("inode/directory");
    const bool hasFileManager = fileManager.state == HandlerState::Ready;
    const bool fileManagerBlocked = fileManager.state == HandlerState::Blocked;

    QJsonArray finderMissing;
    if (!homeOk)
        finderMissing.append("home");
    if (!hasFileManager)
        finderMissing.append("file_manager");
    if (!hasArchiver)
        finderMissing.append("archiver");
    QJsonObject finder{
        {"available", homeOk},
        {"code", !homeOk ? "home_unavailable" : (finderMissing.isEmpty() ? "ready" : "missing_optional")},
        {"fileManager", hasFileManager},
        {"archiver", hasArchiver},
        {"missing", finderMissing}
    };
    if (hasFileManager && !fileManager.name.isEmpty())
        finder.insert("handler", fileManager.name);
    if (fileManagerBlocked)
        finder.insert("fileManagerBlocked", true);

    const QJsonObject spotlight{
        {"available", homeOk},
        {"code", homeOk ? "ready" : "home_unavailable"},
        {"missing", homeOk ? QJsonArray{} : QJsonArray{"home"}}
    };

    const auto c = probeContacts();
    const QJsonObject contacts{
        {"available", c.available},
        {"code", c.code},
        {"count", c.files.size()},
        {"missing", c.missing}
    };

    const auto mailHandler = resolveUriHandler("mailto");
    QJsonObject mail{
        {"available", mailHandler.state == HandlerState::Ready},
        {"code", mailHandler.state == HandlerState::Ready ? "ready"
            : (mailHandler.state == HandlerState::Blocked ? "mail_handler_blocked" : "mail_no_handler")},
        {"missing", mailHandler.state == HandlerState::Ready ? QJsonArray{} : QJsonArray{"mailto_handler"}}
    };
    if (!mailHandler.name.isEmpty())
        mail.insert("handler", mailHandler.name);

    const auto sms = resolveUriHandler("sms");
    const auto xmpp = resolveUriHandler("xmpp");
    const bool hasSms = sms.state == HandlerState::Ready;
    const bool hasXmpp = xmpp.state == HandlerState::Ready;
    const bool smsBlocked = sms.state == HandlerState::Blocked;
    const bool xmppBlocked = xmpp.state == HandlerState::Blocked;
    const bool msgOk = hasSms || hasXmpp;
    const bool msgBlocked = !msgOk && (smsBlocked || xmppBlocked);
    QJsonArray msgMissing;
    if (!hasSms)
        msgMissing.append("sms_handler");
    if (!hasXmpp)
        msgMissing.append("xmpp_handler");
    QJsonObject messages{
        {"available", msgOk},
        {"code", msgOk ? "ready" : (msgBlocked ? "messages_handler_blocked" : "messages_no_handler")},
        {"sms", hasSms},
        {"xmpp", hasXmpp},
        {"missing", msgMissing}
    };
    if (hasSms && !sms.name.isEmpty())
        messages.insert("smsHandler", sms.name);
    if (hasXmpp && !xmpp.name.isEmpty())
        messages.insert("xmppHandler", xmpp.name);
    if (smsBlocked)
        messages.insert("smsBlocked", true);
    if (xmppBlocked)
        messages.insert("xmppBlocked", true);

    const auto s = probeShortcuts();
    const QJsonObject shortcuts{
        {"available", s.available},
        {"code", s.code},
        {"count", s.count},
        {"skipped", s.skipped},
        {"missing", s.missing}
    };

    return {
        {"finder", finder},
        {"spotlight", spotlight},
        {"contacts", contacts},
        {"mail", mail},
        {"messages", messages},
        {"shortcuts", shortcuts}
    };
}

QJsonObject test(const QString &key) {
    if (key == "finder") {
        if (!homeReady())
            return fail("Home folder is not readable.", "home_unavailable");
        const bool hasArchiver = !archiverProgram().isEmpty();
        const auto fileManager = resolveMimeHandler("inode/directory");
        const bool hasFileManager = fileManager.state == HandlerState::Ready;
        QJsonArray missing;
        if (!hasFileManager)
            missing.append("file_manager");
        if (!hasArchiver)
            missing.append("archiver");
        QJsonObject out{
            {"ok", true},
            {"code", missing.isEmpty() ? "ready" : "missing_optional"},
            {"fileManager", hasFileManager},
            {"archiver", hasArchiver},
            {"missing", missing}
        };
        if (hasFileManager && !fileManager.name.isEmpty())
            out.insert("handler", fileManager.name);
        if (fileManager.state == HandlerState::Blocked)
            out.insert("fileManagerBlocked", true);
        return out;
    }
    if (key == "spotlight") {
        if (!homeReady())
            return fail("Home folder is not readable.", "home_unavailable");
        return {{"ok", true}, {"code", "ready"}};
    }
    if (key == "contacts") {
        const auto c = probeContacts();
        if (!c.available)
            return fail(c.error, c.code);
        if (loadContacts(c.files, 1).isEmpty())
            return fail("No valid vCard entries found in ~/.local/share/hexpert/contacts.", "contacts_invalid");
        return {{"ok", true}, {"code", "ready"}, {"files", c.files.size()}, {"count", c.files.size()}};
    }
    if (key == "mail") {
        const auto handler = resolveUriHandler("mailto");
        if (handler.state == HandlerState::None)
            return fail("No default mailto application is configured.", "mail_no_handler");
        if (handler.state == HandlerState::Blocked)
            return fail("The default mailto application is not allowed or its executable is missing.", "mail_handler_blocked");
        return {{"ok", true}, {"code", "ready"}, {"handler", handler.name}};
    }
    if (key == "messages") {
        const auto sms = resolveUriHandler("sms");
        const auto xmpp = resolveUriHandler("xmpp");
        const bool hasSms = sms.state == HandlerState::Ready;
        const bool hasXmpp = xmpp.state == HandlerState::Ready;
        const bool smsBlocked = sms.state == HandlerState::Blocked;
        const bool xmppBlocked = xmpp.state == HandlerState::Blocked;
        if (hasSms || hasXmpp) {
            QJsonObject out{{"ok", true}, {"code", "ready"}, {"sms", hasSms}, {"xmpp", hasXmpp}};
            if (hasSms && !sms.name.isEmpty())
                out.insert("smsHandler", sms.name);
            if (hasXmpp && !xmpp.name.isEmpty())
                out.insert("xmppHandler", xmpp.name);
            if (smsBlocked)
                out.insert("smsBlocked", true);
            if (xmppBlocked)
                out.insert("xmppBlocked", true);
            return out;
        }
        if (smsBlocked || xmppBlocked) {
            auto out = fail("The default messaging application is not allowed or its executable is missing.", "messages_handler_blocked");
            if (smsBlocked)
                out.insert("smsBlocked", true);
            if (xmppBlocked)
                out.insert("xmppBlocked", true);
            return out;
        }
        return fail("No default sms or xmpp application is configured.", "messages_no_handler");
    }
    if (key == "shortcuts") {
        const auto s = probeShortcuts();
        if (!s.available) {
            auto out = fail(s.error, s.code);
            if (s.skipped > 0)
                out.insert("skipped", s.skipped);
            return out;
        }
        return {{"ok", true}, {"code", "ready"}, {"count", s.count}, {"skipped", s.skipped}};
    }
    return fail("Unknown integration.", "unknown_integration");
}

QString integration(const QString &tool) {
    if (tool == "find_files")
        return "spotlight";
    if (tool == "list_folder" || tool == "open" || tool == "create_folder"
        || tool == "move_files" || tool == "copy_files" || tool == "zip_files" || tool == "trash_files")
        return "finder";
    if (tool == "find_contact")
        return "contacts";
    if (tool == "draft_email")
        return "mail";
    if (tool == "draft_message" || tool == "send_message")
        return "messages";
    if (tool == "list_shortcuts" || tool == "run_shortcut")
        return "shortcuts";
    return {};
}

QJsonObject tools(const QJsonObject &enabled) {
    QJsonObject result;
    auto add = [&](const QString &name) {
        result.insert(name, schemaFor(name));
    };

    const bool checkHome = enabled.value("spotlight").toBool(false) || enabled.value("finder").toBool(false);
    const bool homeOk = checkHome && homeReady();

    if (enabled.value("spotlight").toBool(false) && homeOk)
        add("find_files");

    if (enabled.value("finder").toBool(false) && homeOk) {
        for (const auto &name : {"list_folder", "open", "create_folder", "move_files", "copy_files", "trash_files"})
            add(name);
        if (!archiverProgram().isEmpty())
            add("zip_files");
    }

    if (enabled.value("contacts").toBool(false) && !vcfFiles(1).isEmpty())
        add("find_contact");

    if (enabled.value("mail").toBool(false) && resolveUriHandler("mailto").state == HandlerState::Ready)
        add("draft_email");

    if (enabled.value("messages").toBool(false)
        && (resolveUriHandler("sms").state == HandlerState::Ready
            || resolveUriHandler("xmpp").state == HandlerState::Ready))
        add("draft_message");

    if (enabled.value("shortcuts").toBool(false) && !scanShortcuts(1).entries.empty()) {
        add("list_shortcuts");
        add("run_shortcut");
    }

    return result;
}

QJsonObject inspectShortcut(const QString &name) {
    ShortcutEntry entry;
    QJsonObject errReply;
    if (!resolveShortcutByName(name, entry, errReply))
        return errReply;
    return {
        {"ok", true},
        {"name", entry.name},
        {"id", entry.fileName},
        {"executable", entry.executable},
        {"command", entry.command},
        {"digest", entry.digest}
    };
}

QJsonObject runShortcut(const QString &name, const QString &expectedDigest) {
    if (!isValidSha256Hex(expectedDigest))
        return fail("Shortcut approval is missing a valid digest.", "invalid_digest");
    ShortcutEntry entry;
    QJsonObject errReply;
    if (!resolveShortcutByName(name, entry, errReply))
        return errReply;
    if (entry.digest != expectedDigest)
        return fail("Shortcut changed since approval.", "shortcut_changed");
    return launchResolvedShortcut(entry);
}

QJsonObject perform(const QString &tool, const QJsonObject &arguments) {
    if (tool == "send_message")
        return fail("Sending messages directly is not supported on Linux. Use draft_message instead.");
    const auto def = schemaFor(tool);
    if (def.isEmpty())
        return fail("Unknown tool: " + tool);
    if (const auto err = validateArguments(def["inputSchema"].toObject(), arguments); !err.isEmpty())
        return fail(err);

    if (tool == "find_files")
        return performFindFiles(arguments);
    if (tool == "list_folder")
        return performListFolder(arguments);
    if (tool == "open")
        return performOpen(arguments);
    if (tool == "create_folder")
        return performCreateFolder(arguments);
    if (tool == "move_files")
        return performMoveOrCopy(arguments, true);
    if (tool == "copy_files")
        return performMoveOrCopy(arguments, false);
    if (tool == "zip_files")
        return performZipFiles(arguments);
    if (tool == "trash_files")
        return performTrashFiles(arguments);
    if (tool == "find_contact")
        return performFindContact(arguments);
    if (tool == "draft_email")
        return performDraftEmail(arguments);
    if (tool == "draft_message")
        return performDraftMessage(arguments);
    if (tool == "list_shortcuts")
        return performListShortcuts();
    if (tool == "run_shortcut")
        return fail("This shortcut needs approval.", "approval_required");
    return fail("Unknown tool: " + tool);
}

bool isAddress(const QString &value) {
    const auto trimmed = value.trimmed();
    return isValidEmail(trimmed) || !normalizePhone(trimmed).isEmpty();
}

QJsonObject resolveRecipient(const QString &name, const QJsonArray &contacts) {
    const auto query = name.trimmed();
    if (query.isEmpty())
        return fail("Pass a recipient name.");
    if (contacts.isEmpty())
        return fail("No contact found for “" + query + "”.");
    const auto first = contacts.first().toObject();
    const auto fullName = first["name"].toString();
    QStringList names{fullName, first["organization"].toString()};
    names.append(fullName.split(' ', Qt::SkipEmptyParts));
    const auto foldedQuery = foldText(query);
    bool exact = false;
    for (const auto &candidate : names) {
        if (!candidate.isEmpty() && foldText(candidate) == foldedQuery) {
            exact = true;
            break;
        }
    }
    if (contacts.size() != 1 || !exact)
        return fail("I couldn’t identify one contact for “" + query + "”. Use a full name or phone number.");
    const auto phones = first["phones"].toArray();
    const auto addresses = phones.isEmpty() ? first["emails"].toArray() : phones;
    if (addresses.size() != 1 || !isAddress(addresses.first().toString()))
        return fail("Which number or email should I use for " + query + "?");
    return {{"address", addresses.first().toString()}};
}

}
