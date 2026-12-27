#pragma once

#include "audiometer.h"
#include "ownvoice.h"
#include "voicesegmenter.h"
#include <QProcess>
#include <QTimer>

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
    // Leaves out what the speakers play.
    void setOwnVoiceOnly(bool enabled);
    void cancel();
    bool active() const { return m_recorder != nullptr; }
    QVector3D voice() const { return m_meter.bands(); }
    bool speaking() const { return m_voice.speaking(); }
    bool heardSpeech() const { return m_voice.speaking() || !m_queue.isEmpty(); }
    bool drained() const { return m_ending && m_closed && m_queue.isEmpty(); }
    QByteArray takeAudio();

signals:
    void speechChanged();
    void ready();
    void failed(const QString &message);

private:
    void read(bool final);
    void ingest(const QByteArray &audio, bool final);
    QProcess *m_recorder = nullptr;
    QTimer m_idle;
    QTimer m_watchdog;
    VoiceSegmenter m_voice;
    AudioMeter m_meter;
    OwnVoice m_ownVoice;
    QString m_microphone;
    QList<QByteArray> m_queue;
    bool m_ending = false;
    bool m_awake = false;
    bool m_closed = false;
};
