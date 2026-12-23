#include "meetingarchive.h"
#include "history.h"
#include "speech.h"
#include "storage.h"

#include <QJsonDocument>
#include <QUuid>
#include <sys/file.h>

namespace {
const auto permissions = QFileDevice::ReadOwner | QFileDevice::WriteOwner;

bool save(const QJsonObject &manifest) {
    const auto path = History::meetingDirectory(manifest["id"].toString()) + "/meeting.json";
    return Storage::write(path, QJsonDocument(manifest).toJson());
}

bool header(QFile &file) {
    const auto length = file.size() - 44;
    return length >= 0 && length <= UINT32_MAX - 36 && file.seek(0)
        && file.write(Speech::wavHeader(length)) == 44 && file.flush();
}

void end(QJsonObject &manifest, qint64 bytes, const QString &issue) {
    manifest.insert("endedAt", manifest.value("startedAt").toInteger() + std::max<qint64>(0, bytes - 44) * 500 / Speech::rate);
    if (!issue.isEmpty())
        manifest.insert("issue", issue);
}

QString interrupted() {
    return QObject::tr("Recording was interrupted. The transcript may be incomplete.");
}
}

MeetingArchive::~MeetingArchive() {
    if (m_transcript.isOpen())
        finish(interrupted());
}

bool MeetingArchive::create(const QString &title) {
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto dir = History::meetingDirectory(id);
    if (!Storage::ensureDirectory(Storage::root() + "/meetings") || !QDir().mkdir(dir, permissions | QFileDevice::ExeOwner))
        return false;
    m_manifest = {{"id", id}, {"title", title}, {"startedAt", QDateTime::currentMSecsSinceEpoch()}};
    m_transcript.setFileName(History::transcriptPath(id));
    m_microphone.setFileName(dir + "/microphone.wav");
    m_system.setFileName(dir + "/system.wav");
    if (m_transcript.open(QIODevice::WriteOnly | QIODevice::NewOnly, permissions)
        && ::flock(m_transcript.handle(), LOCK_EX | LOCK_NB) == 0
        && m_microphone.open(QIODevice::WriteOnly | QIODevice::NewOnly, permissions)
        && m_system.open(QIODevice::WriteOnly | QIODevice::NewOnly, permissions)
        && m_microphone.write(Speech::wavHeader(0)) == 44 && m_system.write(Speech::wavHeader(0)) == 44
        && save(m_manifest))
        return true;
    m_microphone.close();
    m_system.close();
    m_transcript.close();
    QDir(dir).removeRecursively();
    m_manifest = {};
    return false;
}

bool MeetingArchive::audio(const QString &source, const QByteArray &bytes) {
    auto &file = source == "microphone" ? m_microphone : m_system;
    return file.pos() + bytes.size() < UINT32_MAX && file.write(bytes) == bytes.size();
}

bool MeetingArchive::line(const QJsonObject &record) {
    auto line = QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n';
    return m_transcript.write(line) == line.size() && m_transcript.flush();
}

bool MeetingArchive::finish(const QString &issue) {
    if (!m_transcript.isOpen())
        return false;
    const auto bytes = std::max(m_microphone.size(), m_system.size());
    bool ok = true;
    for (auto *track : {&m_microphone, &m_system}) {
        if (!track->resize(bytes) || !header(*track))
            ok = false;
        track->close();
    }
    end(m_manifest, bytes, ok ? issue : interrupted());
    const bool saved = save(m_manifest);
    m_transcript.close();
    return ok && saved;
}

bool MeetingArchive::recover() {
    bool ok = true;
    const QDir root(Storage::root() + "/meetings");
    for (const auto &id : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        auto item = History::manifest(id);
        if (item.isEmpty() || item["endedAt"].isDouble())
            continue;
        QFile transcript(History::transcriptPath(id));
        if (QFileInfo(transcript).isSymLink() || !transcript.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)
            || ::flock(transcript.handle(), LOCK_EX | LOCK_NB) != 0)
            continue;
        item = History::manifest(id);
        if (item.isEmpty() || item["endedAt"].isDouble())
            continue;
        qint64 bytes = 0;
        for (const auto *source : {"microphone.wav", "system.wav"}) {
            QFile track(root.filePath(id + '/' + source));
            if (QFileInfo(track).isSymLink() || !track.open(QIODevice::ReadWrite | QIODevice::ExistingOnly))
                continue;
            if (!track.read(4).startsWith("RIFF") || !header(track)) {
                ok = false;
                continue;
            }
            bytes = std::max(bytes, track.size());
        }
        end(item, bytes, interrupted());
        if (!save(item))
            ok = false;
    }
    return ok;
}
