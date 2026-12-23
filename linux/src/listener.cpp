#include "listener.h"
#include "microphone.h"
#include "speech.h"

Listener::Listener() {
    m_idle.setSingleShot(true);
    m_watchdog.setSingleShot(true);
    connect(&m_idle, &QTimer::timeout, this, &Listener::finish);
    connect(&m_watchdog, &QTimer::timeout, this, [this] {
        emit failed(tr("Could not record audio. Check the microphone."));
    });
}

Listener::~Listener() {
    cancel();
}

void Listener::start(const QString &microphone, int sleepSeconds, Microphone *standby) {
    cancel();
    m_ending = false;
    m_closed = false;
    m_meter = {};
    auto adopted = standby ? standby->takeStandby(microphone) : Microphone::Standby{};
    auto *recorder = adopted.process ? adopted.process : new QProcess(this);
    recorder->setParent(this);
    m_recorder = recorder;
    if (!adopted.process)
        recorder->setStandardErrorFile(QProcess::nullDevice());
    connect(recorder, &QProcess::errorOccurred, this, [this, recorder](QProcess::ProcessError error) {
        if (m_recorder != recorder)
            return;
        if (error == QProcess::FailedToStart)
            emit failed(tr("Install pw-record to use the microphone."));
    });
    connect(recorder, &QProcess::readyReadStandardOutput, this, [this, recorder] {
        if (m_recorder == recorder)
            read(false);
    });
    connect(recorder, &QProcess::finished, this, [this, recorder] {
        if (m_recorder != recorder)
            return;
        m_watchdog.stop();
        if (!m_ending) {
            emit failed(tr("Could not record audio. Check the microphone."));
            return;
        }
        m_closed = true;
        read(true);
    });
    if (sleepSeconds > 0)
        m_idle.start(sleepSeconds * 1000);
    m_watchdog.start(6000);
    if (adopted.process) {
        if (!adopted.audio.isEmpty())
            ingest(adopted.audio, false);
        if (m_recorder == recorder && recorder->bytesAvailable() > 0)
            read(false);
        return;
    }
    Speech::record(*recorder, microphone, 0);
}

void Listener::read(bool final) {
    if (!final)
        m_watchdog.start(6000);
    ingest(m_recorder->readAllStandardOutput(), final);
}

void Listener::ingest(const QByteArray &audio, bool final) {
    m_meter.ingest(audio);
    const auto chunks = m_segments.feed("command", audio, final);
    const bool hearing = m_segments.speaking() || (m_heard && chunks.isEmpty());
    const bool changed = m_heard != hearing;
    m_heard = hearing;
    if (m_idle.isActive() && (!chunks.isEmpty() || m_segments.speaking()))
        m_idle.start();
    for (const auto &chunk : chunks) {
        if (m_queue.size() >= 8) {
            emit failed(tr("Speech recognition fell behind. Listening stopped."));
            return;
        }
        m_queue.append(chunk.audio);
    }
    if (final || !chunks.isEmpty())
        emit ready();
    if (changed)
        emit speechChanged();
}

QByteArray Listener::takeAudio() {
    return m_queue.isEmpty() ? QByteArray{} : m_queue.takeFirst();
}

void Listener::discardPending() {
    m_segments = {};
    m_heard = false;
    m_queue.clear();
}

void Listener::finish() {
    if (!m_recorder || m_ending)
        return;
    m_idle.stop();
    m_ending = true;
    m_recorder->terminate();
    QTimer::singleShot(2000, m_recorder, &QProcess::kill);
}

void Listener::cancel() {
    m_watchdog.stop();
    m_idle.stop();
    discardPending();
    if (m_recorder) {
        m_recorder->disconnect(this);
        if (m_recorder->state() != QProcess::NotRunning) {
            m_recorder->kill();
            m_recorder->waitForFinished(1000);
        }
        m_recorder->deleteLater();
        m_recorder = nullptr;
    }
}
