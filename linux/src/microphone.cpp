#include "microphone.h"

#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
constexpr int maxLimitSeconds = 600;
constexpr qsizetype pauseFrameSamples = Speech::rate / 50; // 20 ms at 16 kHz (matches SpeechSegments)
constexpr qsizetype pauseFrameBytes = pauseFrameSamples * 2;
constexpr int pauseMinVoiceFrames = 15; // 300 ms of voice
constexpr int pauseQuietFrames = 10;    // 200 ms trailing pause (matches Mac SpeechPreview)
constexpr float pauseMinPeak = 0.015f;
constexpr int briefPressMs = 1000;
}

Microphone::Microphone(QObject *parent) : QObject(parent) {
    m_limitTimer.setSingleShot(true);
    m_killTimer.setSingleShot(true);
    connect(&m_limitTimer, &QTimer::timeout, this, [this] {
        if (!m_active || !m_process)
            return;
        if (m_warmAdopted) {
            finish();
            return;
        }
        resetCapture();
        emit failed(tr("Could not record audio. Check the microphone."));
    });
    connect(&m_killTimer, &QTimer::timeout, this, [this] {
        if (m_process && m_process->state() != QProcess::NotRunning)
            m_process->kill();
    });
}

Microphone::~Microphone() {
    cancel();
}

void Microphone::standby(const QString &device, bool enabled) {
    if (!enabled) {
        m_standbyFailed = false;
        m_failedDevice.clear();
        if (!m_active)
            clearStandby();
        return;
    }
    if (m_active)
        return;
    if (m_standby && m_process && m_process->state() != QProcess::NotRunning && m_device == device)
        return;
    if (m_standbyFailed && m_failedDevice == device)
        return;
    clearStandby();
    m_standbyFailed = false;
    m_failedDevice.clear();
    auto *process = new QProcess(this);
    m_process = process;
    m_device = device;
    m_standby = true;
    attach(process);
    Speech::record(*process, device, 0);
}

Microphone::Standby Microphone::takeStandby(const QString &device) {
    if (m_active)
        return {};
    if (!m_standby || !m_process || m_process->state() == QProcess::NotRunning) {
        clearStandby();
        return {};
    }
    if (m_device != device) {
        clearStandby();
        return {};
    }
    drainStandby();
    QProcess *process = std::exchange(m_process, nullptr);
    process->disconnect(this);
    process->setParent(nullptr);
    QByteArray audio = std::exchange(m_preRoll, {});
    m_standby = false;
    m_device.clear();
    m_standbyFailed = false;
    m_failedDevice.clear();
    return {process, std::move(audio)};
}

void Microphone::start(const QString &device, int limitSeconds) {
    m_standbyFailed = false;
    m_failedDevice.clear();
    m_meter = {};
    m_started.start();
    const int clampedSeconds = limitSeconds > 0 ? std::min(limitSeconds, maxLimitSeconds) : 0;
    const qint64 limitBytes = qint64(clampedSeconds > 0 ? clampedSeconds : Speech::dictationSeconds) * Speech::rate * 2;
    if (!m_active && m_standby && m_process && m_process->state() != QProcess::NotRunning && m_device == device) {
        drainStandby();
        m_standby = false;
        m_active = true;
        m_warmAdopted = true;
        m_hasSampleLimit = false;
        m_stopRequested = false;
        m_limitBytes = limitBytes;
        m_capturedBytes = 0;
        m_pcm = std::exchange(m_preRoll, {});
        resetSpeech();
        if (clampedSeconds > 0)
            m_limitTimer.start(clampedSeconds * 1000);
        return;
    }
    cancel();
    auto *process = new QProcess(this);
    m_process = process;
    m_device = device;
    m_active = true;
    m_warmAdopted = false;
    m_hasSampleLimit = clampedSeconds > 0;
    m_stopRequested = false;
    m_limitBytes = limitBytes;
    m_capturedBytes = 0;
    m_pcm = {};
    resetSpeech();
    attach(process);
    if (clampedSeconds > 0)
        m_limitTimer.start((clampedSeconds + 2) * 1000);
    Speech::record(*process, device, clampedSeconds);
}

void Microphone::finish() {
    if (!m_active || !m_process || m_stopRequested)
        return;
    m_stopRequested = true;
    m_limitTimer.stop();
    if (m_process->state() != QProcess::NotRunning) {
        m_process->terminate();
        m_killTimer.start(2000);
    }
}

void Microphone::cancel() {
    m_limitTimer.stop();
    m_killTimer.stop();
    m_active = false;
    m_standby = false;
    m_warmAdopted = false;
    m_hasSampleLimit = false;
    m_stopRequested = false;
    m_standbyFailed = false;
    m_limitBytes = 0;
    m_capturedBytes = 0;
    m_device.clear();
    m_failedDevice.clear();
    m_preRoll = {};
    m_pcm = {};
    resetSpeech();
    stopProcess();
}

void Microphone::attach(QProcess *process) {
    process->setStandardErrorFile(QProcess::nullDevice());
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        handleError(process, error);
    });
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] {
        if (m_process != process)
            return;
        if (m_standby)
            drainStandby();
        else if (m_active)
            readActive(false);
    });
    connect(process, &QProcess::finished, this, [this, process](int code, QProcess::ExitStatus status) {
        handleFinished(process, code, status);
    });
}

void Microphone::drainStandby() {
    if (!m_process)
        return;
    qint64 remaining = m_process->bytesAvailable();
    char buf[8192];
    while (remaining > 0) {
        const qint64 n = m_process->read(buf, std::min<qint64>(sizeof(buf), remaining));
        if (n <= 0)
            break;
        remaining -= n;
        appendPreRoll(buf, static_cast<qsizetype>(n));
    }
}

void Microphone::appendPreRoll(const char *data, qsizetype size) {
    if (size <= 0)
        return;
    // Drop an even number of bytes so byte 0 stays aligned to a 16-bit PCM sample boundary.
    if (size >= preRollBytes) {
        const qsizetype total = m_preRoll.size() + size;
        const qsizetype excess = total - preRollBytes;
        const qsizetype drop = (excess + 1) & ~qsizetype(1);
        const qsizetype skip = drop - m_preRoll.size();
        m_preRoll = QByteArray(data + skip, size - skip);
        return;
    }
    m_preRoll.append(data, size);
    if (m_preRoll.size() > preRollBytes) {
        const qsizetype excess = m_preRoll.size() - preRollBytes;
        const qsizetype drop = (excess + 1) & ~qsizetype(1);
        m_preRoll.remove(0, drop);
    }
}

void Microphone::readActive(bool final) {
    if (!m_process)
        return;
    qint64 available = m_process->bytesAvailable();
    char buf[8192];
    bool hitLimit = false;
    while (available > 0) {
        const qint64 n = m_process->read(buf, std::min<qint64>(sizeof(buf), available));
        if (n <= 0)
            break;
        available -= n;
        m_meter.ingest(QByteArrayView(buf, n));
        if (m_limitBytes <= 0)
            continue;
        const qint64 room = m_limitBytes - m_capturedBytes;
        if (room > 0) {
            const qint64 take = std::min(n, room);
            m_pcm.append(buf, static_cast<qsizetype>(take));
            m_capturedBytes += take;
            if (take < n)
                hitLimit = true;
        } else {
            hitLimit = true;
        }
    }
    if (!final && m_active && !m_stopRequested && m_limitBytes > 0
        && ((m_warmAdopted && m_capturedBytes >= m_limitBytes) || hitLimit))
        finish();
    if (!final && m_active && !m_stopRequested) {
        detectPause();
        followSpeech();
    }
}

void Microphone::followSpeech() {
    constexpr qsizetype step = Speech::rate / 20 * 2;
    for (; m_voiceAt + step <= m_pcm.size(); m_voiceAt += step) {
        const bool wasSpeaking = m_voice.speaking();
        m_voice.feed(m_pcm.sliced(m_voiceAt, step));
        if (m_voice.speaking())
            m_speechEnd = 0;
        else if (wasSpeaking)
            m_speechEnd = m_voiceAt + step - VoiceSegmenter::endingBytes;
    }
    if (m_speechEnd)
        emit quiet();
}

void Microphone::resetSpeech() {
    m_pause = {};
    m_voice = {};
    m_voiceAt = 0;
    m_speechEnd = 0;
}

void Microphone::detectPause() {
    bool emitPause = false;
    while (m_pause.pos + pauseFrameBytes <= m_pcm.size()) {
        const char *samples = m_pcm.constData() + m_pause.pos;
        m_pause.pos += pauseFrameBytes;
        double sum = 0;
        float peak = 0;
        for (qsizetype i = 0; i < pauseFrameBytes; i += 2) {
            const float sample = qFromLittleEndian<qint16>(samples + i) / 32768.0f;
            sum += double(sample) * sample;
            peak = std::max(peak, std::fabs(sample));
        }
        const float rms = static_cast<float>(std::sqrt(sum / pauseFrameSamples));
        const float quiet = std::min(0.012f, std::max({0.004f, m_pause.floor * 3.0f, m_pause.peak * 0.12f}));
        if (rms <= quiet) {
            ++m_pause.quiet;
            m_pause.floor += (std::min(rms, 0.004f) - m_pause.floor) * 0.04f;
            if (m_pause.quiet == pauseQuietFrames) {
                if (m_pause.voice >= pauseMinVoiceFrames && m_pause.peak > pauseMinPeak)
                    emitPause = true;
                m_pause.voice = 0;
                m_pause.peak = 0;
            }
        } else if (peak > pauseMinPeak) {
            ++m_pause.voice;
            m_pause.peak = std::max(m_pause.peak, peak);
            m_pause.quiet = 0;
            emitPause = false;
        } else {
            m_pause.quiet = 0;
        }
    }
    if (!emitPause)
        return;
    const qsizetype aligned = m_pcm.size() & ~qsizetype(1);
    emit paused(aligned == m_pcm.size() ? m_pcm : m_pcm.left(aligned));
}

void Microphone::handleError(QProcess *process, QProcess::ProcessError error) {
    if (m_process != process || error != QProcess::FailedToStart)
        return;
    if (m_standby) {
        const QString failedDevice = m_device;
        clearStandby();
        m_standbyFailed = true;
        m_failedDevice = failedDevice;
        return;
    }
    if (m_active) {
        resetCapture();
        emit failed(tr("Install pw-record to use the microphone."));
    }
}

void Microphone::handleFinished(QProcess *process, int code, QProcess::ExitStatus status) {
    if (m_process != process)
        return;
    if (m_standby) {
        const QString failedDevice = m_device;
        clearStandby();
        m_standbyFailed = true;
        m_failedDevice = failedDevice;
        return;
    }
    if (!m_active)
        return;
    readActive(true);
    const bool warmAdopted = m_warmAdopted;
    const bool hasSampleLimit = m_hasSampleLimit;
    const bool stopRequested = m_stopRequested;
    const qint64 limitBytes = m_limitBytes;
    const QByteArray pcm = std::exchange(m_pcm, {});
    resetCapture();
    const bool normalExit = status == QProcess::NormalExit;
    bool ok = false;
    if (stopRequested) {
        ok = ((normalExit && (code == 0 || code == 1)) || status == QProcess::CrashExit) && !pcm.isEmpty();
    } else if (!warmAdopted) {
        // pw-record also returns 1 when it reaches --sample-count.
        const bool reachedLimit = hasSampleLimit && code == 1 && pcm.size() == limitBytes;
        ok = normalExit && (code == 0 || reachedLimit) && !pcm.isEmpty();
    }
    if (ok)
        emit captured(pcm);
    else if (stopRequested && pcm.isEmpty() && m_started.elapsed() < briefPressMs)
        emit failed(tr("No speech detected."));
    else
        emit failed(tr("Could not record audio. Check the microphone."));
}

void Microphone::stopProcess() {
    if (!m_process)
        return;
    m_process->disconnect(this);
    if (m_process->state() != QProcess::NotRunning) {
        m_process->kill();
        m_process->waitForFinished(1000);
    }
    m_process->deleteLater();
    m_process = nullptr;
}

void Microphone::clearStandby() {
    m_standby = false;
    m_device.clear();
    m_preRoll = {};
    stopProcess();
}

void Microphone::resetCapture() {
    m_limitTimer.stop();
    m_killTimer.stop();
    m_active = false;
    m_warmAdopted = false;
    m_hasSampleLimit = false;
    m_stopRequested = false;
    m_limitBytes = 0;
    m_capturedBytes = 0;
    m_device.clear();
    m_pcm = {};
    resetSpeech();
    stopProcess();
}
