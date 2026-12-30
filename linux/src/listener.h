#pragma once

#include "audiometer.h"
#include "ownvoice.h"
#include "voicegate.h"
#include "voicesegmenter.h"
#include <QProcess>
#include <QTimer>
#include <optional>

class Microphone;

class Listener : public QObject {
    Q_OBJECT

public:
    Listener();
    ~Listener() override;
    void start(const QString &microphone, int sleepSeconds, Microphone *standby = nullptr);
    void finish();
    void stayAwake(bool awake);
    void discardPending();
    // Listens only for a voice that stands out from the room, or that the whole room goes quiet after.
    void beginStandby();
    // The gate stays until the room goes quiet, so a video still playing isn't heard as the user.
    void endStandby(bool byVoice);
    bool onStandby() const { return m_standby; }
    // Leaves out what the speakers play.
    void setOwnVoiceOnly(bool enabled);
    void cancel();
    bool active() const { return m_recorder != nullptr; }
    QVector3D voice() const { return m_meter.bands(); }
    bool speaking() const { return m_gate ? !m_standby && m_gate->speaking() : m_voice.speaking(); }
    bool heardSpeech() const { return speaking() || (!m_standby && !m_queue.isEmpty()); }
    bool drained() const { return m_ending && m_closed && m_queue.isEmpty(); }
    QByteArray takeAudio();
    // How long the pause just announced must last to end the phrase.
    void endAfter(double seconds) { m_voice.endAfter(seconds); }

signals:
    void paused(const QByteArray &phrase);
    void pauseEnded();
    void speechChanged();
    void ready();
    void failed(const QString &message);

private:
    void read(bool final);
    void ingest(const QByteArray &audio, bool final);
    QList<QByteArray> passGate(const QByteArray &audio, const QList<QByteArray> &phrases);
    bool sleeps() const { return !m_awake && !m_standby && m_recorder && !m_ending && m_idle.interval() > 0; }
    QProcess *m_recorder = nullptr;
    QTimer m_idle;
    QTimer m_watchdog;
    VoiceSegmenter m_voice;
    std::optional<VoiceGate> m_gate;
    QByteArray m_softer;
    qsizetype m_quietBytes = 0;
    bool m_standby = false;
    AudioMeter m_meter;
    OwnVoice m_ownVoice;
    QString m_microphone;
    QList<QByteArray> m_queue;
    bool m_ending = false;
    bool m_awake = false;
    bool m_closed = false;
};
