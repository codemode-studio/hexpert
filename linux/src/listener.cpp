#include "listener.h"
#include "microphone.h"
#include "speech.h"
#include <utility>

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
    m_microphone = microphone;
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
    m_idle.setInterval(sleepSeconds * 1000);
    if (sleepSeconds > 0 && !m_awake)
        m_idle.start();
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
    auto audio = m_ownVoice.pass(m_recorder->readAllStandardOutput());
    if (final)
        audio += m_ownVoice.stop();
    ingest(audio, final);
}

void Listener::setOwnVoiceOnly(bool enabled) {
    if (enabled == m_ownVoice.active() || !m_recorder || m_ending)
        return;
    if (enabled)
        m_ownVoice.start(m_microphone);
    else
        ingest(m_ownVoice.stop(), false);
}

void Listener::ingest(const QByteArray &audio, bool final) {
    m_meter.ingest(audio);
    const bool wasSpeaking = speaking(), wasPausing = m_voice.pausing();
    auto phrases = m_voice.feed(audio, final);
    if (wasPausing && !m_voice.pausing())
        emit pauseEnded();
    if (m_gate)
        phrases = passGate(audio, phrases);
    if (m_idle.isActive() && (!phrases.isEmpty() || speaking()))
        m_idle.start();
    for (const auto &phrase : phrases) {
        if (m_standby && m_queue.size() >= 3)
            m_queue.removeFirst();
        if (m_queue.size() >= 8) {
            emit failed(tr("Speech recognition fell behind. Listening stopped."));
            return;
        }
        m_queue.append(phrase);
    }
    if (final || !phrases.isEmpty())
        emit ready();
    if (!m_gate)
        if (const auto phrase = m_voice.takePause(); !phrase.isEmpty())
            emit paused(phrase);
    if (wasSpeaking != speaking())
        emit speechChanged();
}

QList<QByteArray> Listener::passGate(const QByteArray &audio, const QList<QByteArray> &phrases) {
    auto heard = m_gate->feed(audio);
    for (const auto &phrase : phrases)
        if (!m_gate->takeHeardVoice())
            m_softer = phrase;
    // A softer voice counts once nobody else talks after it. Only a return can end standby, so that needs less quiet.
    m_quietBytes = m_softer.isEmpty() || m_voice.speaking() ? 0 : m_quietBytes + audio.size();
    if (m_voice.speaking())
        m_softer.clear();
    const bool settled = !m_standby && m_gate->roomIsQuiet();
    if (!m_softer.isEmpty() && (settled || (m_standby && m_quietBytes >= VoiceSegmenter::endingBytes)))
        heard.append(std::exchange(m_softer, {}));
    if (settled)
        m_gate.reset();
    return heard;
}

void Listener::beginStandby() {
    m_idle.stop();
    discardPending();
    m_gate.emplace();
    m_standby = true;
}

void Listener::endStandby(bool byVoice) {
    if (!std::exchange(m_standby, false))
        return;
    m_gate->userReturned(byVoice);
    if (!byVoice)
        m_queue.clear();
    if (sleeps())
        m_idle.start();
}

QByteArray Listener::takeAudio() {
    return m_queue.isEmpty() ? QByteArray{} : m_queue.takeFirst();
}

void Listener::discardPending() {
    m_voice = {};
    m_softer.clear();
    m_queue.clear();
}

// Waiting for an answer is not being idle.
void Listener::stayAwake(bool awake) {
    if (std::exchange(m_awake, awake) == awake)
        return;
    if (sleeps())
        m_idle.start();
    else
        m_idle.stop();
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
    m_ownVoice.stop();
    m_standby = false;
    m_gate.reset();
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
