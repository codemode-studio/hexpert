#include "meeting.h"
#include "speech.h"

#include <QJsonArray>
#include <QStandardPaths>

namespace {
QString incomplete() {
    return QObject::tr("Some speech could not be transcribed. Both audio tracks are saved locally.");
}

void terminate(QProcess *process) {
    if (!process)
        return;
    process->disconnect();
    if (process->state() != QProcess::NotRunning) {
        process->kill();
        process->waitForFinished(1000);
    }
    process->deleteLater();
}
}

Meeting::Meeting(Settings &settings, History &history)
    : m_settings(settings), m_history(history), m_agent(settings, history, Assistant::Meeting) {
    m_clock.setInterval(1000);
    connect(&m_clock, &QTimer::timeout, this, [this] {
        emit tick();
        if (!recording())
            return;
        if (m_elapsed.elapsed() - std::min(m_mic.lastRead, m_system.lastRead) > 6000) {
            warn(tr("An audio input stopped responding. Check PipeWire."));
            stop();
        }
    });
    connect(&m_transcriber, &Transcriber::finished, this, [this](const QString &text, const QString &problem) {
        transcribed(text, problem.isEmpty());
    });
    connect(&m_settings, &Settings::changed, this, [this] {
        updateFollowing();
        if (!m_settings.data().value("autoSuggest").toBool())
            m_questions.clear();
        if (!m_settings.meetingsEnabled() || m_settings.privateMode()) {
            m_title.clear();
            m_lines.clear();
            m_transcript.clear();
            emit transcriptChanged();
            allowSharing(false);
            if (recording())
                stop();
            else if (!active())
                close();
        }
    });
    connect(&m_agent, &Assistant::enabledProvidersChanged, this, [this] {
        if (m_sharing)
            allowSharing(false);
    });
    connect(&m_history, &History::erased, this, [this](const QString &id) {
        if (id == m_id)
            close();
    });
    connect(&m_follower, &HexFollower::snapshot, this, &Meeting::follow);
    connect(&m_follower, &HexFollower::failed, this, [this](const QString &message) {
        if (m_followProblem != message) {
            m_followProblem = message;
            emit changed();
        }
    });
    updateFollowing();
}

void Meeting::updateFollowing() {
    const bool enabled = !m_active && m_settings.meetingsEnabled() && !m_settings.privateMode()
        && m_settings.data().value("followHexMeetings").toBool();
    m_follower.enable(enabled);
    if (!enabled)
        follow({}, {}, {}, 0);
}

void Meeting::follow(const QJsonObject &entry, const QString &text, const QString &latest, qint64 seconds) {
    if (!m_followProblem.isEmpty()) {
        m_followProblem.clear();
        emit changed();
    }
    const auto id = entry["id"].toString();
    if (m_following && m_id != id) {
        m_following = false;
        m_history.setRecording({});
        close();
        emit m_history.updated();
    }
    if (id.isEmpty() || m_active)
        return;
    if (!m_following) {
        close();
        m_id = id;
        m_following = true;
        m_title = entry["title"].toString().simplified().left(200);
        if (m_title.isEmpty())
            m_title = tr("Meeting");
        m_history.setRecording(id);
        const auto start = entry.value("timestamp_ms").toInteger(QDateTime::currentMSecsSinceEpoch());
        m_history.append(id, {{"type", "meeting"}, {"title", m_title}, {"transcript", ""},
            {"startedAt", QDateTime::fromMSecsSinceEpoch(start).toUTC().toString(Qt::ISODate)}});
        m_agent.activateMeeting(id);
        emit changed();
    }
    if (text != m_transcript) {
        m_transcript = text;
        emit transcriptChanged();
        if (m_sharing && m_settings.data().value("autoSuggest").toBool() && !latest.isEmpty())
            suggest(latest, seconds);
    }
}

Meeting::~Meeting() {
    terminate(m_mic.process);
    terminate(m_system.process);
    stopJobs();
}

QString Meeting::duration() const {
    const int seconds = m_elapsed.isValid() ? m_elapsed.elapsed() / 1000 : 0;
    return QString("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QChar('0'));
}

void Meeting::warn(const QString &message) {
    if (m_problem != message) {
        m_problem = message;
        emit changed();
    }
}

void Meeting::allowSharing(bool enabled) {
    m_sharing = enabled && m_settings.meetingsEnabled() && !m_settings.privateMode()
        && m_agent.available() && !m_id.isEmpty() && !m_title.isEmpty();
    if (!m_sharing) {
        m_questions.clear();
        m_agent.activateMeeting({});
    } else
        m_agent.activateMeeting(m_id, m_following ? Assistant::MeetingSource::Hex : Assistant::MeetingSource::Hexpert);
    emit changed();
}

bool Meeting::ask(const QString &kind, const QString &text) {
    if (!m_sharing || m_transcript.isEmpty())
        return false;
    QString question = text.trimmed();
    if (kind == "recap")
        question = tr("Summarize this meeting in three lines. Include decisions and open questions.");
    else if (kind == "followUps")
        question = tr("Suggest two or three short follow-up questions I could ask, one per line.");
    else if (kind == "suggest")
        question = tr("Suggest a short response to the latest question in this meeting.");
    else if (kind != "question" || question.isEmpty())
        return false;
    return m_agent.ask(question, kind, m_transcript);
}

bool Meeting::open(const QString &id) {
    if (active() || !m_settings.meetingsEnabled() || m_settings.privateMode())
        return false;
    const auto manifest = History::manifest(id);
    if (manifest.isEmpty())
        return false;
    close();
    m_id = id;
    m_title = manifest["title"].toString();
    m_problem = manifest["issue"].toString();
    m_transcript = History::transcript(id);
    emit transcriptChanged();
    emit changed();
    return true;
}

void Meeting::close() {
    if (active())
        return;
    allowSharing(false);
    m_id.clear();
    m_title.clear();
    m_transcript.clear();
    m_lines.clear();
    m_problem.clear();
    emit transcriptChanged();
    emit changed();
}

bool Meeting::start(const QString &title) {
    if (active() || !m_settings.meetingsEnabled() || m_settings.privateMode())
        return false;
    close();
    if (QStandardPaths::findExecutable("pw-record").isEmpty()) {
        warn(tr("Install pw-record to use the microphone."));
        return false;
    }
    if (const auto problem = Speech::problem(); !problem.isEmpty()) {
        warn(problem);
        return false;
    }
    const auto name = title.trimmed().left(200);
    if (!m_archive.create(name.isEmpty() ? tr("Meeting") : name)) {
        warn(tr("Could not create the meeting files."));
        return false;
    }
    m_id = m_archive.id();
    m_title = m_archive.title();
    m_model = m_settings.modelInUse();
    m_language = m_settings.languageInUse();
    m_skipped = false;
    m_active = true;
    updateFollowing();
    m_elapsed.start();
    m_clock.start();
    m_history.setRecording(m_id);
    m_history.append(m_id, {{"type", "meeting"}, {"title", m_title}, {"transcript", History::transcriptPath(m_id)},
        {"startedAt", QDateTime::fromMSecsSinceEpoch(m_archive.startTime()).toUTC().toString(Qt::ISODate)}});
    m_mic = {};
    m_system = {};
    m_mic.source = "microphone";
    m_system.source = "system";
    begin(m_system);
    begin(m_mic);
    m_agent.activateMeeting(m_id);
    emit tick();
    emit changed();
    return true;
}

void Meeting::begin(Track &track) {
    auto *process = new QProcess(this);
    track.process = process;
    process->setStandardErrorFile(QProcess::nullDevice());
    connect(process, &QProcess::readyReadStandardOutput, this, [this, &track] { read(track, false); });
    connect(process, &QProcess::finished, this, [this, &track] { done(track); });
    connect(process, &QProcess::errorOccurred, this, [this, &track, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && track.process == process)
            done(track);
    }, Qt::QueuedConnection);
    Speech::record(*process, m_settings.microphone(), 0, track.source == "system");
}

void Meeting::stop() {
    if (!recording())
        return;
    m_finishing = true;
    m_clock.stop();
    for (auto *process : {m_mic.process, m_system.process}) {
        if (process) {
            process->terminate();
            QTimer::singleShot(2000, process, &QProcess::kill);
        }
    }
    emit changed();
    next();
}

void Meeting::stopJobs() {
    m_transcriber.stop();
    m_current = {};
    m_queue.clear();
}

void Meeting::skipTranscription() {
    if (!finishing())
        return;
    m_skipped = true;
    warn(incomplete());
    stopJobs();
    next();
}

void Meeting::read(Track &track, bool final) {
    const auto bytes = track.process->readAllStandardOutput();
    if (!bytes.isEmpty()) {
        if (!m_archive.audio(track.source, bytes)) {
            warn(tr("Could not save all audio. Check disk space."));
            stop();
            return;
        }
        const bool first = !track.received;
        track.received += bytes.size();
        track.lastRead = m_elapsed.elapsed();
        if (first && recording() && m_mic.received && m_system.received)
            emit capturing();
    }
    if (m_skipped)
        return;
    for (const auto &chunk : track.speech.feed(track.source, bytes, final)) {
        if (m_system.speech.echoes(chunk))
            continue;
        if (m_queue.size() >= 24)
            warn(incomplete());
        else
            m_queue.append(chunk);
    }
    next();
}

void Meeting::done(Track &track) {
    auto *process = track.process;
    read(track, true);
    process->deleteLater();
    track.process = nullptr;
    if (recording() || !track.received) {
        warn(track.source == "system" ? tr("Could not capture system audio.") : tr("Could not capture microphone audio."));
        stop();
    }
    next();
}

void Meeting::next() {
    if (!active() || !m_current.audio.isEmpty())
        return;
    if (m_queue.isEmpty()) {
        if (finishing() && !m_mic.process && !m_system.process)
            finish();
        return;
    }
    m_current = m_queue.takeFirst();
    m_transcriber.recognize(m_current.audio, m_model, m_language);
}

void Meeting::transcribed(const QString &raw, bool success) {
    auto &track = m_current.source == "system" ? m_system : m_mic;
    const auto text = m_current.deduplicate(raw, track.previous, track.previousEnd);
    if (!success)
        warn(incomplete());
    else if (!text.isEmpty()) {
        const QJsonObject line{{"source", track.source}, {"text", text},
            {"start_ms", m_current.speechStart * 1000 / Speech::rate}, {"end_ms", m_current.speechEnd * 1000 / Speech::rate}};
        if (!m_archive.line(line))
            warn(tr("Could not save the transcript."));
        track.previous = text;
        track.previousEnd = m_current.speechEnd;
        if (!m_title.isEmpty()) {
            m_lines.insert(m_current.speechStart, History::speaker(track.source) + ": " + text);
            m_transcript = m_lines.values().join('\n');
            emit transcriptChanged();
        }
        if (track.source == "system" && m_sharing && recording() && m_settings.data().value("autoSuggest").toBool())
            suggest(text, m_current.speechEnd / Speech::rate);
    }
    m_current = {};
    next();
}

void Meeting::suggest(const QString &text, qint64 seconds) {
    if (!m_agent.busy() && m_questions.accept(text, seconds, m_settings.data()["name"].toString()))
        ask("suggest");
}

void Meeting::finish() {
    m_transcriber.stop();
    if (!m_archive.finish(m_problem))
        warn(tr("Could not finish saving the meeting."));
    m_history.setRecording({});
    m_active = false;
    m_finishing = false;
    if (!m_sharing)
        m_agent.activateMeeting({});
    emit m_history.updated();
    emit changed();
    emit ended();
    if (m_title.isEmpty() || m_settings.privateMode() || !m_settings.meetingsEnabled())
        close();
    updateFollowing();
}
