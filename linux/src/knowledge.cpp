#include "knowledge.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonObject>
#include <QProcess>
#include <QtConcurrent/QtConcurrentRun>
#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
const QString pdfTool = "/usr/bin/pdftotext";

QFileInfo resolve(const QString &path) {
    return QFileInfo(path.startsWith("~/") ? QDir::home().filePath(path.mid(2)) : path);
}

bool supported(const QFileInfo &file) {
    static const QStringList suffixes{"md", "markdown", "txt", "text", "org", "csv", "json", "yaml", "yml", "pdf"};
    return file.isFile() && file.isReadable() && !file.isSymLink() && suffixes.contains(file.suffix().toLower());
}

QByteArray readPdf(int fd, int limit, QDeadlineTimer deadline) {
    QProcess process;
    process.setStandardInputFile(QString("/proc/self/fd/%1").arg(fd));
    process.setStandardErrorFile(QProcess::nullDevice());
    process.start(pdfTool, {"-q", "-enc", "UTF-8", "-nopgbrk", "-l", "50", "-", "-"}, QIODevice::ReadOnly);
    QByteArray data;
    while (process.state() != QProcess::NotRunning && !deadline.hasExpired()) {
        process.waitForReadyRead(static_cast<int>(deadline.remainingTime()));
        data += process.read(limit - data.size());
        if (data.size() >= limit)
            break;
    }
    if (process.state() != QProcess::NotRunning) {
        process.kill();
        process.waitForFinished();
    } else if (process.exitStatus() != QProcess::NormalExit || process.exitCode()) {
        return {};
    }
    return data;
}

QByteArray readDocument(const QString &path, int limit, const QDeadlineTimer &deadline) {
    open_how how{};
    how.flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK;
    how.resolve = RESOLVE_NO_SYMLINKS;
    const int fd = ::syscall(SYS_openat2, AT_FDCWD, QFile::encodeName(path).constData(), &how, sizeof(how));
    if (fd < 0)
        return {};
    QFile file;
    if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return {};
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
        return {};
    if (path.endsWith(".pdf", Qt::CaseInsensitive)) {
        if (st.st_size > 64 * 1024 * 1024 || !QFileInfo(pdfTool).isExecutable())
            return {};
        return readPdf(fd, limit, std::min(deadline, QDeadlineTimer(3000)));
    }
    return file.read(limit);
}

QVariantMap describe(const QJsonValue &source) {
    const auto path = source["path"].toString();
    const auto info = resolve(path);
    return {{"id", source["id"].toString(path)}, {"path", path}, {"name", info.fileName()},
            {"isFolder", info.isDir()}, {"enabled", source["enabled"].toBool()}};
}
}

QStringList Knowledge::files(const QString &path) {
    const auto root = resolve(path);
    if (path.contains(QChar::Null) || !root.isAbsolute() || root.isHidden() || root.isRoot()
        || root.absoluteFilePath() == QDir::homePath() || root.canonicalFilePath() != root.absoluteFilePath())
        return {};
    if (supported(root))
        return {root.absoluteFilePath()};
    if (!root.isDir())
        return {};
    QStringList found;
    QDirIterator it(root.absoluteFilePath(), QDir::Files | QDir::Readable | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (found.size() < 200 && it.hasNext()) {
        it.next();
        if (supported(it.fileInfo()))
            found.append(it.filePath());
    }
    found.sort();
    return found;
}

Knowledge::Snapshot Knowledge::read(const QJsonArray &sources, QPromise<Snapshot> &operation) {
    Snapshot result;
    QDeadlineTimer deadline(6000);
    for (const QJsonValue entry : sources) {
        if (operation.isCanceled())
            return {};
        auto source = describe(entry);
        int count = 0;
        int tokens = 0;
        bool clipped = false;
        bool missingPdfTool = false;
        if (entry["enabled"].toBool()) {
            const auto root = resolve(entry["path"].toString());
            const auto base = root.isDir() ? QDir(root.absoluteFilePath()) : root.absoluteDir();
            for (const auto &path : files(entry["path"].toString())) {
                if (operation.isCanceled())
                    return {};
                const int remaining = budget() - result.bytes;
                if (!remaining || deadline.hasExpired()) {
                    clipped = true;
                    break;
                }
                if (path.endsWith(".pdf", Qt::CaseInsensitive) && !QFileInfo(pdfTool).isExecutable()) {
                    missingPdfTool = true;
                    continue;
                }
                auto data = readDocument(path, remaining + 1, deadline);
                if (data.contains('\0') || data.trimmed().isEmpty())
                    continue;
                if (data.size() > remaining) {
                    clipped = true;
                    int end = remaining;
                    while (end > 0 && (data[end] & 0xc0) == 0x80)
                        --end;
                    data.truncate(end);
                }
                const auto text = QString::fromUtf8(data).trimmed();
                if (!text.isEmpty() && data.isValidUtf8()) {
                    result.documents << "Document " + base.relativeFilePath(path) + ":\n" + text;
                    result.bytes += data.size();
                    tokens += (text.size() + 3) / 4;
                    ++count;
                }
                if (clipped)
                    break;
            }
        }
        source.insert("files", count);
        source.insert("tokens", tokens);
        source.insert("truncated", clipped);
        source.insert("missingPdfTool", missingPdfTool);
        result.sources.append(source);
        result.tokens += tokens;
        result.truncated |= clipped;
    }
    return result;
}

QJsonArray Knowledge::summary(const QJsonArray &sources) {
    QPromise<Snapshot> job;
    const auto scan = read(sources, job);
    QJsonArray result;
    for (int i = 0; i < scan.sources.size(); ++i) {
        auto source = sources[i].toObject();
        const auto metadata = scan.sources[i].toMap();
        source.insert("files", metadata["files"].toInt());
        source.insert("tokens", metadata["tokens"].toInt());
        result.append(source);
    }
    return result;
}

Knowledge::Knowledge(QObject *parent) : QObject(parent) {
    connect(&m_scan, &QFutureWatcher<Snapshot>::finished, this, [this] {
        if (m_scan.isCanceled() || !m_scan.isFinished())
            return;
        m_result = m_scan.result();
        m_loading = false;
        emit changed();
        emit loaded();
    });
}

Knowledge::~Knowledge() {
    m_scan.cancel();
}

void Knowledge::refresh(const QJsonArray &sources) {
    if (m_sources == sources)
        return;
    m_sources = sources;
    reload();
}

void Knowledge::reload() {
    ++m_revision;
    m_scan.cancel();
    m_result = {};
    for (const QJsonValue entry : std::as_const(m_sources))
        m_result.sources.append(describe(entry));
    m_loading = !m_sources.isEmpty();
    if (m_loading) {
        m_scan.setFuture(QtConcurrent::run([](QPromise<Snapshot> &job, const QJsonArray &entries) {
            job.addResult(read(entries, job));
        }, m_sources));
    }
    emit changed();
}
