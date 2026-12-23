#include "routinglog.h"
#include "speech.h"
#include "storage.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUuid>
#include <utility>

namespace {
QString folder() { return Storage::root() + "/routing"; }
QString audio() { return folder() + "/audio"; }

QStringList files(const QString &path, const QString &pattern) {
    if (QFileInfo(folder()).isSymLink() || QFileInfo(path).isSymLink())
        return {};
    return QDir(path).entryList(QDir::Files | QDir::NoSymLinks, QDir::Name).filter(QRegularExpression(pattern));
}

QStringList logs() { return files(folder(), R"(\A\d{4}-\d{2}-\d{2}\.jsonl\z)"); }
QStringList clips() { return files(audio(), R"(\A\d{13}-[a-fA-F\d]{8}\.wav\z)"); }
}

RoutingLog::RoutingLog(Settings &settings) : m_settings(settings) {
    refresh(true);
    connect(&settings, &Settings::changed, this, [this] {
        if (!enabled())
            clear();
        else if (!m_settings.data()["routingAudio"].toBool()) {
            m_recordAudio = false;
            m_audio.clear();
        }
    });
}

bool RoutingLog::enabled() const {
    return !m_settings.privateMode() && m_settings.data()["routingLog"].toBool()
        && m_settings.data()["localRouting"].toBool(true);
}

void RoutingLog::clear() {
    m_mode.clear();
    m_audio.clear();
    m_last.clear();
    m_recordAudio = false;
}

void RoutingLog::begin(const QString &mode) {
    clear();
    if (enabled()) {
        m_mode = mode;
        m_recordAudio = mode != "typed" && m_settings.data()["routingAudio"].toBool();
    }
}

void RoutingLog::heard(const QByteArray &pcm) {
    if (m_recordAudio)
        m_audio = pcm;
}

bool RoutingLog::saveClip(const QString &file) {
    if (QFileInfo(audio()).isSymLink() || !Storage::ensureDirectory(audio())
        || !Storage::write(file, Speech::wavHeader(m_audio.size()) + m_audio))
        return false;
    const auto names = clips();
    for (qsizetype i = 0; i < names.size() - 500; ++i)
        if (!QFile::remove(audio() + '/' + names.at(i)))
            return false;
    return true;
}

bool RoutingLog::open(QFile &log, const QDateTime &now) {
    log.setFileName(folder() + '/' + now.date().toString(Qt::ISODate) + ".jsonl");
    return !QFileInfo(folder()).isSymLink() && Storage::ensureDirectory(folder()) && !QFileInfo(log).isSymLink()
        && log.open(QIODevice::WriteOnly | QIODevice::Append, QFile::ReadOwner | QFile::WriteOwner);
}

void RoutingLog::outcome(const QString &result, const QString &detail) {
    const auto id = std::exchange(m_last, {});
    if (id.isEmpty() || !enabled())
        return;
    const auto now = QDateTime::currentDateTime();
    const auto line = QJsonDocument(QJsonObject{{"id", id}, {"at", now.toUTC().toString(Qt::ISODate)}, {"outcome", result},
                                                {"detail", detail}}).toJson(QJsonDocument::Compact) + '\n';
    QFile log;
    refresh(open(log, now) && log.write(line) == line.size() && log.flush());
}

void RoutingLog::record(QJsonObject request, const QJsonObject &decision, const QString &model, const QString &language) {
    if (m_mode.isEmpty() || !enabled() || decision["action"] == "dictate") {
        clear();
        return;
    }
    const auto now = QDateTime::currentDateTime();
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_last = id;
    for (const auto *key : {"apps", "batchApps", "focusedApp", "windowTitle", "screenText", "lastRequest", "lastReply"})
        request.remove(key);
    QJsonObject entry{{"id", id}, {"at", now.toUTC().toString(Qt::ISODate)}, {"mode", m_mode},
                      {"request", request}, {"decision", decision}};
    QFile log;
    bool success = open(log, now);
    QByteArray lines;
    if (success && !m_audio.isEmpty()) {
        const auto name = "audio/" + QString::number(now.toMSecsSinceEpoch()) + '-' + id.left(8) + ".wav";
        success = saveClip(folder() + '/' + name);
        if (success) {
            QJsonObject clip{{"at", entry["at"]}, {"audio", name}, {"heard", request["text"]},
                             {"model", model}, {"language", language}};
            lines = QJsonDocument(clip).toJson(QJsonDocument::Compact) + '\n';
        }
    }
    m_audio.clear();
    lines += QJsonDocument(entry).toJson(QJsonDocument::Compact) + '\n';
    refresh(success && log.write(lines) == lines.size() && log.flush());
}

void RoutingLog::refresh(bool success) {
    const bool saved = !logs().isEmpty() || !clips().isEmpty();
    const auto problem = success ? QString{} : tr("Could not update the routing log.");
    if (saved != m_saved || problem != m_problem) {
        m_saved = saved;
        m_problem = problem;
        emit changed();
    }
}

void RoutingLog::erase() {
    clear();
    bool success = true;
    for (const auto &file : logs())
        success &= QFile::remove(folder() + '/' + file);
    for (const auto &file : clips())
        success &= QFile::remove(audio() + '/' + file);
    refresh(success);
}
