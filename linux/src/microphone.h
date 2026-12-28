#pragma once

#include "audiometer.h"
#include "speech.h"
#include "voicesegmenter.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QTimer>

class Microphone : public QObject {
    Q_OBJECT

public:
    static constexpr qsizetype preRollBytes = Speech::rate / 4 * 2; // 250 ms at 16 kHz s16 mono (matches Mac)

    struct Standby {
        QProcess *process = nullptr;
        QByteArray audio;
    };

    explicit Microphone(QObject *parent = nullptr);
    ~Microphone() override;

    void standby(const QString &device, bool enabled);
    void start(const QString &device, int limitSeconds);
    void finish();
    void cancel();
    bool active() const { return m_active; }
    QByteArray recorded() const { return m_pcm; }
    // Where the last words end in the recording, or 0 before any and while someone talks.
    qsizetype speechEnd() const { return m_speechEnd; }
    double silence() const { return m_speechEnd ? double(m_voiceAt - m_speechEnd) / (Speech::rate * 2) : 0; }
    QVector3D voice() const { return m_meter.bands(); }
    Standby takeStandby(const QString &device);

signals:
    void paused(const QByteArray &pcm);
    void quiet();
    void captured(const QByteArray &pcm);
    void failed(const QString &message);

private:
    void attach(QProcess *process);
    void drainStandby();
    void appendPreRoll(const char *data, qsizetype size);
    void readActive(bool final = false);
    void detectPause();
    void followSpeech();
    void resetSpeech();
    void handleError(QProcess *process, QProcess::ProcessError error);
    void handleFinished(QProcess *process, int code, QProcess::ExitStatus status);
    void stopProcess();
    void clearStandby();
    void resetCapture();

    QProcess *m_process = nullptr;
    QTimer m_limitTimer;
    QTimer m_killTimer;
    QString m_device;
    QString m_failedDevice;
    struct PauseState {
        qsizetype pos = 0;
        int voice = 0;
        int quiet = 0;
        float peak = 0;
        float floor = 0.0006f;
    } m_pause;
    VoiceSegmenter m_voice;
    qsizetype m_voiceAt = 0;
    qsizetype m_speechEnd = 0;
    QByteArray m_preRoll;
    QByteArray m_pcm;
    AudioMeter m_meter;
    QElapsedTimer m_started;
    qint64 m_limitBytes = 0;
    qint64 m_capturedBytes = 0;
    bool m_active = false;
    bool m_standby = false;
    bool m_warmAdopted = false;
    bool m_hasSampleLimit = false;
    bool m_stopRequested = false;
    bool m_standbyFailed = false;
};
