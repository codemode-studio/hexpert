#include "history.h"
#include "hexfollower.h"
#include "settings.h"
#include "storage.h"

#include <QDesktopServices>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QMultiMap>
#include <QRegularExpression>
#include <QTimeZone>
#include <QUrl>
#include <QUuid>
#include <cmath>
#include <sys/stat.h>
#include <unistd.h>

namespace {
QString folder() { return Storage::root() + "/history"; }

bool assistantDay(const QString &id) {
    static const QRegularExpression pattern(R"(\Aassistant-\d{4}-\d{2}-\d{2}\z)");
    return pattern.match(id).hasMatch();
}

bool uuid(const QString &id) {
    return !QUuid(id).isNull() && QUuid(id).toString(QUuid::WithoutBraces).compare(id, Qt::CaseInsensitive) == 0;
}

QString path(const QString &id) { return folder() + '/' + id + ".jsonl"; }

QDateTime parseIso(const QJsonValue &v) { return QDateTime::fromString(v.toString(), Qt::ISODate); }
QString shortTime(const QDateTime &dt) { return dt.isValid() ? QLocale().toString(dt.toLocalTime().time(), QLocale::ShortFormat) : QString{}; }
QString formatDuration(double s) {
    if (!std::isfinite(s) || s < 0) return {};
    return s < 0.001 ? History::tr("<1 ms") : s < 0.9995 ? History::tr("%1 ms").arg(qRound(s * 1000.0)) : History::tr("%1 s").arg(s, 0, 'f', 1);
}
QString formatTiming(double firstWords, double total) {
    const auto first = formatDuration(firstWords), all = formatDuration(total);
    return !first.isEmpty() && !all.isEmpty() ? (first == all ? all : History::tr("%1 first · %2 total").arg(first, all))
        : !first.isEmpty() ? History::tr("%1 first").arg(first) : all;
}
QString formatRecordingDuration(const QJsonObject &r) {
    if (!r["startedAt"].isDouble() || !r["endedAt"].isDouble()) return {};
    const qint64 t = std::max<qint64>(0, (r["endedAt"].toInteger() - r["startedAt"].toInteger()) / 1000);
    return t >= 3600 ? QStringLiteral("%1:%2:%3").arg(t / 3600).arg((t % 3600) / 60, 2, 10, QChar('0')).arg(t % 60, 2, 10, QChar('0'))
                     : QStringLiteral("%1:%2").arg(t / 60).arg(t % 60, 2, 10, QChar('0'));
}
QString requestHeading(const QString &k) {
    return k == "question" ? History::tr("They asked") : k == "suggest" ? History::tr("What should I say?")
        : k == "followUps" ? History::tr("Follow-up questions") : k == "recap" ? History::tr("Recap") : History::tr("You asked");
}
QString outcomeLabel(const QString &o) {
    return o == "answered" ? History::tr("Answered") : o == "stopped" ? History::tr("Stopped")
        : o == "failed" ? History::tr("Failed") : o == "abstained" ? History::tr("Abstained") : o;
}
bool writeForgotten(const QString &filePath) {
    return Storage::write(filePath, QJsonDocument(QJsonObject{{"type", "forgotten"},
        {"at", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}}).toJson(QJsonDocument::Compact) + '\n');
}
QHash<QString, QString> agentDisplayNames(const Settings &settings) {
    QHash<QString, QString> names{{"local", History::tr("On Device")}, {"queue", History::tr("Queued")},
        {"claude", "Claude"}, {"chatgpt", "ChatGPT"}, {"codex", "Codex"}, {"gemini", "Gemini CLI"}, {"copilot", "GitHub Copilot"},
        {"grok", "Grok Build"}, {"antigravity", "Antigravity"}, {"opencode", "OpenCode"}};
    for (const QJsonValue item : settings.data()["agents"].toArray())
        if (const auto id = item["id"].toString(), name = item["name"].toString().trimmed(); !id.isEmpty() && !name.isEmpty())
            names.insert(id, name);
    return names;
}

template<typename F>
void readLines(const QString &path, F consume) {
    QFile file(path);
    if (QFileInfo(file).isSymLink() || !file.open(QIODevice::ReadOnly))
        return;
    while (!file.atEnd()) {
        const auto bytes = file.readLine();
        if (bytes.isEmpty())
            break;
        const auto line = QJsonDocument::fromJson(bytes).object();
        if (!line.isEmpty())
            consume(line);
    }
}
}

History::History(Settings &settings) : m_settings(settings) {
    connect(&settings, &Settings::changed, this, [this] {
        if (m_settings.privateMode())
            clear();
    });
    m_player.setStandardOutputFile(QProcess::nullDevice());
    m_player.setStandardErrorFile(QProcess::nullDevice());
    connect(&m_player, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        if (!m_playing.isEmpty() && (status != QProcess::NormalExit || code))
            fail(tr("Could not play this audio track."));
        m_playing.clear();
        emit playingChanged();
    });
    connect(&m_player, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            m_playing.clear();
            fail(tr("Could not start pw-play."));
            emit playingChanged();
        }
    });
}

History::~History() {
    stopPlayback();
}

void History::setRecording(const QString &id) {
    if (!id.isEmpty())
        stopPlayback();
    m_recording = id;
}

void History::play(const QString &id, const QString &source) {
    if (m_settings.privateMode() || !m_recording.isEmpty() || (source != "microphone" && source != "system") || manifest(id).isEmpty())
        return;
    const auto path = meetingDirectory(id) + '/' + source + ".wav";
    const QFileInfo file(path);
    if (!file.isFile() || file.isSymLink()) {
        fail(tr("Could not play this audio track."));
        return;
    }
    stopPlayback();
    m_playing = source;
    m_player.start("pw-play", {path});
    emit playingChanged();
}

void History::stopPlayback() {
    if (!m_playing.isEmpty()) {
        m_playing.clear();
        m_player.kill();
        m_player.waitForFinished(1000);
        emit playingChanged();
    }
}

QString History::day() {
    return "assistant-" + QDate::currentDate().toString(Qt::ISODate);
}

QVariantList History::earlierWork() const {
    if (m_settings.privateMode() || !m_settings.data().value("rememberWork").toBool())
        return {};
    struct Exchange {
        QString id;
        QString date;
        QString question;
        QString answer;
        QDateTime at;
    };
    const auto clip = [](const QString &text, int limit) {
        const auto line = text.simplified();
        return line.size() > limit ? line.left(limit) + "…" : line;
    };
    QVariantList exchanges;
    constexpr int maxRequests = 400;
    int used = 0;
    const auto files = QDir(folder()).entryList({"assistant-*.jsonl"}, QDir::Files | QDir::NoSymLinks, QDir::Name | QDir::Reversed);
    for (const auto &name : files) {
        const auto id = QFileInfo(name).completeBaseName();
        if (!assistantDay(id))
            continue;
        QList<Exchange> today;
        bool forgotten = false;
        readLines(path(id), [&](const QJsonObject &event) {
            if (event["type"] == "forgotten") {
                forgotten = true;
                today.clear();
            } else if (event["type"] == "request" && event["kind"] == "task") {
                const auto time = QDateTime::fromString(event["at"].toString(), Qt::ISODate).toLocalTime();
                const auto question = clip(event["text"].toString(), 800);
                if (!question.isEmpty() && question != "Private request" && uuid(event["id"].toString())) {
                    today.append({event["id"].toString(), QLocale().toString(time, QLocale::ShortFormat), question, {}, time});
                    if (today.size() > maxRequests)
                        today.removeFirst();
                }
            } else if (!today.isEmpty() && event["request"] == today.last().id) {
                auto &entry = today.last();
                if (event["type"] == "withdrawn") {
                    today.removeLast();
                } else if (event["type"] == "attempt") {
                    if (event["agent"] == "local") {
                        today.removeLast();
                        return;
                    }
                    const auto reply = clip(event["text"].toString(), 800);
                    if (event["outcome"] == "failed")
                        entry.answer = tr("Failed") + " · " + clip(event["error"].toString(), 200);
                    else if (event["outcome"] == "stopped")
                        entry.answer = reply.isEmpty() ? tr("Stopped") : tr("Stopped") + " · " + reply;
                    else
                        entry.answer = reply;
                }
            }
        });
        if (m_answering.contains(id) && !today.isEmpty())
            today.removeLast();
        for (auto entry = today.crbegin(); entry != today.crend(); ++entry) {
            const bool detailed = used < 16000;
            const auto question = detailed ? entry->question : clip(entry->question, 160);
            const auto answer = !detailed ? QString{} : entry->answer.isEmpty() ? tr("No result recorded") : entry->answer;
            used += entry->date.size() + question.size() + answer.size() + 16;
            if (used > 24000 || exchanges.size() == maxRequests)
                return exchanges;
            exchanges.prepend(QVariantMap{{"day", id}, {"id", entry->id}, {"date", entry->date},
                                          {"question", question}, {"answer", answer}, {"at", entry->at}});
        }
        if (forgotten)
            break;
    }
    return exchanges;
}

bool History::eraseRequest(const QString &id, const QString &request) {
    if (m_settings.privateMode() || !assistantDay(id) || !uuid(request) || m_answering.contains(id))
        return false;
    QFile file(path(id));
    const auto error = tr("Could not delete this history.");
    if (QFileInfo(file).isSymLink() || !file.open(QIODevice::ReadOnly))
        return fail(error);
    QByteArray kept;
    bool found = false;
    while (!file.atEnd()) {
        const auto line = file.readLine();
        if (line.isEmpty())
            return fail(error);
        const auto event = QJsonDocument::fromJson(line).object();
        if (event["type"] == "request" && event["id"] == request) {
            found = true;
            continue;
        }
        if (event["request"] == request)
            continue;
        kept += line;
    }
    if (!found || file.error() != QFile::NoError || !Storage::write(path(id), kept))
        return fail(error);
    clearProblem();
    emit erased(id);
    emit updated();
    return true;
}

bool History::eraseAllAssistant() {
    if (m_settings.privateMode() || std::any_of(m_answering.cbegin(), m_answering.cend(), assistantDay))
        return false;
    const auto error = tr("Could not delete this history.");
    if (QFileInfo(Storage::root()).isSymLink() || QFileInfo(folder()).isSymLink())
        return fail(error);
    bool removedAny = false, failedEarlier = false;
    for (const auto &name : QDir(folder()).entryList({"assistant-*.jsonl"}, QDir::Files | QDir::NoSymLinks, QDir::Name)) {
        const auto id = QFileInfo(name).completeBaseName(), filePath = path(id);
        if (!assistantDay(id) || QFileInfo(filePath).isSymLink()) continue;
        bool boundary = false;
        if (failedEarlier) readLines(filePath, [&](const auto &e) { boundary |= e["type"] == "forgotten"; });
        const bool ok = boundary ? writeForgotten(filePath) : QFile::remove(filePath);
        removedAny |= ok;
        failedEarlier |= !ok;
    }
    if (removedAny) {
        if (!failedEarlier) clearProblem();
        emit erased(day());
        emit updated();
        refresh();
    }
    return failedEarlier ? fail(error) : removedAny;
}

QString History::recordingFolder(const QString &id) const {
    if (m_settings.privateMode() || !m_settings.meetingsEnabled() || !uuid(id)) return {};
    const auto root = Storage::root(), meetingsRoot = root + "/meetings";
    if (QFileInfo(root).isSymLink() || QFileInfo(meetingsRoot).isSymLink()) return {};
    const auto rootCanon = QFileInfo(meetingsRoot).canonicalFilePath();
    const QFileInfo dirInfo(meetingDirectory(id));
    if (rootCanon.isEmpty() || !dirInfo.exists() || !dirInfo.isDir() || dirInfo.isSymLink()) return {};
    const auto dirCanon = dirInfo.canonicalFilePath();
    struct stat st{};
    if (dirCanon != rootCanon + '/' + id || ::lstat(QFile::encodeName(dirCanon).constData(), &st) != 0
        || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid())
        return {};
    return manifest(id).isEmpty() ? QString{} : dirCanon;
}

bool History::openRecordingFolder(const QString &id) {
    const auto dir = recordingFolder(id);
    return !dir.isEmpty() && openFolder(dir);
}

bool History::openRecordings() {
    const auto dir = Storage::root() + "/meetings";
    return Storage::ensureDirectory(dir) && openFolder(dir);
}

bool History::openFolder(const QString &path) {
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
        return fail(tr("Could not open the recording folder."));
    clearProblem();
    return true;
}

QString History::meetingDirectory(const QString &id) {
    return uuid(id) ? Storage::root() + "/meetings/" + id : QString{};
}

QString History::transcriptPath(const QString &id) {
    return uuid(id) ? meetingDirectory(id) + "/transcript.rolling.ndjson" : QString{};
}

QJsonObject History::manifest(const QString &id) {
    const auto dir = meetingDirectory(id);
    if (dir.isEmpty() || QFileInfo(dir).isSymLink())
        return {};
    QFile file(dir + "/meeting.json");
    if (QFileInfo(file).isSymLink() || !file.open(QIODevice::ReadOnly))
        return {};
    const auto json = QJsonDocument::fromJson(file.read(65536)).object();
    return json["id"] == id ? json : QJsonObject{};
}

QString History::speaker(const QString &source) {
    return source == "microphone" ? tr("You") : tr("Them");
}

QJsonObject History::summary(const QString &id) {
    const auto data = manifest(id);
    if (data.isEmpty())
        return {};
    auto date = [&](const QString &key) -> QJsonValue {
        if (!data[key].isDouble())
            return QJsonValue::Null;
        return QDateTime::fromMSecsSinceEpoch(data[key].toInteger(), QTimeZone::UTC).toString(Qt::ISODate);
    };
    return {{"id", id}, {"title", data["title"]}, {"startedAt", date("startedAt")},
            {"endedAt", date("endedAt")}, {"issue", data.value("issue").isString() ? data["issue"] : QJsonValue::Null}};
}

QList<QJsonObject> History::recordings() {
    QList<QJsonObject> items;
    const QDir root(Storage::root() + "/meetings");
    for (const auto &id : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        auto entry = manifest(id);
        if (!entry.isEmpty())
            items.append(entry);
    }
    std::sort(items.begin(), items.end(), [](const auto &left, const auto &right) {
        return left["startedAt"].toInteger() > right["startedAt"].toInteger();
    });
    return items;
}

QStringList History::transcriptLines(const QString &id, bool timestamps, const QString &query) {
    if (manifest(id).isEmpty())
        return {};
    QMultiMap<qint64, QString> lines;
    readLines(transcriptPath(id), [&](const QJsonObject &line) {
        auto text = line["text"].toString().trimmed();
        const auto source = line["source"].toString();
        if (text.isEmpty() || !text.contains(query, Qt::CaseInsensitive) || (source != "microphone" && source != "system"))
            return;
        const auto start = line["start_ms"].toInteger();
        const auto seconds = start / 1000;
        const auto prefix = timestamps ? QString("[%1:%2] ").arg(seconds / 60, 2, 10, QChar('0'))
            .arg(seconds % 60, 2, 10, QChar('0')) : QString{};
        lines.insert(start, prefix + speaker(source) + ": " + text);
    });
    return lines.values();
}

QString History::transcript(const QString &id) {
    return transcriptLines(id, false).join('\n');
}

bool History::fail(const QString &message) {
    m_problem = message;
    emit problemChanged();
    return false;
}

void History::clearProblem() {
    if (!m_problem.isEmpty()) {
        m_problem.clear();
        emit problemChanged();
    }
}

bool History::append(const QString &id, QJsonObject event) {
    if (m_settings.privateMode() || (!uuid(id) && !assistantDay(id) && !HexFollower::validId(id)))
        return false;
    event.insert("at", QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    QFile file(path(id));
    auto line = QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n';
    if (Storage::ensureDirectory(folder()) && !QFileInfo(file).isSymLink()
        && file.open(QIODevice::ReadWrite | QIODevice::Append, QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        if (file.size() > 0 && file.seek(file.size() - 1) && file.read(1) != "\n")
            line.prepend('\n');
        if (file.write(line) == line.size() && file.flush()) {
            emit updated();
            return true;
        }
    }
    return fail(tr("Could not save history."));
}

void History::clear() {
    stopPlayback();
    m_entries.clear();
    m_problem.clear();
    emit changed();
    emit problemChanged();
}

void History::refresh() {
    if (m_settings.privateMode())
        return;
    QVariantList entries;
    QStringList ids;
    for (const auto &file : QDir(folder()).entryList({"*.jsonl"}, QDir::Files | QDir::NoSymLinks))
        ids.append(QFileInfo(file).completeBaseName());
    ids += QDir(Storage::root() + "/meetings").entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    ids.removeDuplicates();
    const auto names = agentDisplayNames(m_settings);
    for (const auto &id : ids) {
        const bool meeting = uuid(id) || HexFollower::validId(id);
        if (!meeting && !assistantDay(id))
            continue;
        const auto recording = manifest(id);
        QString title = recording["title"].toString();
        qint64 timestamp = recording["startedAt"].toInteger();
        QStringList lines;
        struct RequestRecord {
            QString id, kind, heading, text, time;
            qint64 timestamp = 0;
            bool withdrawn = false;
            QVariantList attempts;
        };
        QList<RequestRecord> requests;
        auto findRequest = [&](const QString &reqId) {
            return std::find_if(requests.rbegin(), requests.rend(),
                [&](const RequestRecord &req) { return !reqId.isEmpty() && req.id == reqId; });
        };
        readLines(path(id), [&](const QJsonObject &event) {
            const auto type = event["type"].toString();
            const auto at = parseIso(event["at"]);
            if (type == "meeting") {
                if (title.isEmpty()) title = event["title"].toString();
                if (const auto started = parseIso(event["startedAt"]); !timestamp && started.isValid())
                    timestamp = started.toMSecsSinceEpoch();
            }
            if (!timestamp && at.isValid())
                timestamp = at.toMSecsSinceEpoch();
            if (type == "request") {
                const auto kind = event["kind"].toString();
                const auto question = event["text"].toString(kind == "recap" ? tr("Recap") :
                    kind == "followUps" ? tr("Follow-ups") : tr("Suggest an answer"));
                lines.append(tr("You") + ": " + question);
                const bool builtIn = kind == "recap" || kind == "followUps" || kind == "suggest";
                requests.append({event["id"].toString(), kind, requestHeading(kind), builtIn ? QString{} : event["text"].toString(),
                    shortTime(at), at.isValid() ? at.toMSecsSinceEpoch() : 0, false, {}});
            } else if (type == "withdrawn") {
                lines.append(tr("Withdrawn"));
                if (auto it = findRequest(event["request"].toString()); it != requests.rend())
                    it->withdrawn = true;
            } else if (type == "attempt") {
                QString answer = event["text"].toString();
                if (event["outcome"] == "stopped")
                    answer += "\n" + tr("Stopped");
                if (event["error"].isString())
                    answer += "\n" + event["error"].toString();
                const auto agent = event["agent"].toString();
                lines.append(agent + ": " + answer.trimmed());
                if (auto it = findRequest(event["request"].toString()); it != requests.rend()) {
                    auto metric = [&](const char *k) { const double v = event[k].isDouble() ? event[k].toDouble() : -1.0; return std::isfinite(v) && v >= 0 ? v : -1.0; };
                    const auto outcome = event["outcome"].toString();
                    const double firstWords = metric("firstWordsSeconds"), total = metric("seconds");
                    it->attempts.append(QVariantMap{{"agent", agent}, {"name", names.value(agent, agent)}, {"outcome", outcome},
                        {"outcomeLabel", outcomeLabel(outcome)}, {"text", event["text"].toString()}, {"error", event["error"].toString()},
                        {"firstWordsSeconds", firstWords}, {"seconds", total}, {"timing", formatTiming(firstWords, total)}, {"time", shortTime(at)}});
                }
            }
        });
        if (recording.isEmpty() && lines.isEmpty() && title.isEmpty())
            continue;
        if (title.isEmpty())
            title = meeting ? tr("Meeting") : tr("Assistant");
        QVariantList structuredRequests;
        for (const auto &req : requests)
            structuredRequests.append(QVariantMap{{"id", req.id}, {"kind", req.kind}, {"heading", req.heading},
                {"text", req.text}, {"time", req.time}, {"timestamp", req.timestamp}, {"withdrawn", req.withdrawn},
                {"attempts", req.attempts}});
        const auto date = QDateTime::fromMSecsSinceEpoch(timestamp);
        entries.append(QVariantMap{{"id", id}, {"title", title}, {"timestamp", timestamp},
            {"date", QLocale().toString(date, QLocale::ShortFormat)}, {"duration", formatRecordingDuration(recording)},
            {"meeting", !recording.isEmpty()}, {"hasRecording", !recordingFolder(id).isEmpty()},
            {"external", HexFollower::validId(id)},
            {"transcript", meeting ? transcript(id) : QString{}}, {"conversation", lines.join("\n\n")},
            {"requests", structuredRequests}, {"requestCount", structuredRequests.size()},
            {"issue", recording["issue"].toString()}, {"busy", id == m_recording || m_answering.contains(id)}});
    }
    std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
        return a.toMap()["timestamp"].toLongLong() > b.toMap()["timestamp"].toLongLong();
    });
    m_entries = entries;
    emit changed();
}

bool History::erase(const QString &id) {
    if (m_settings.privateMode() || (!uuid(id) && !assistantDay(id) && !HexFollower::validId(id)) || id == m_recording || m_answering.contains(id))
        return false;
    const auto error = tr("Could not delete this history.");
    stopPlayback();
    if (uuid(id) && !manifest(id).isEmpty()) {
        QDir dir(meetingDirectory(id));
        for (const auto *name : {"microphone.wav", "system.wav", "transcript.rolling.ndjson", "meeting.json"}) {
            if (dir.exists(name) && !dir.remove(name))
                return fail(error);
        }
        QDir().rmdir(dir.path());
    }
    if (QFileInfo::exists(path(id))) {
        bool boundary = false;
        if (assistantDay(id))
            readLines(path(id), [&](const auto &event) { boundary |= event["type"] == "forgotten"; });
        if (boundary) {
            if (!writeForgotten(path(id)))
                return fail(error);
        } else if (!QFile::remove(path(id)))
            return fail(error);
    }
    clearProblem();
    emit erased(id);
    refresh();
    return true;
}
