#pragma once

#include <QByteArray>
#include <QDir>
#include <QObject>
#include <QProcess>
#include <QTemporaryFile>

// Silences the parts of a recording where only the speakers are heard. It takes a second recording with the speakers'
// sound removed, which tells who is talking but garbles the words, so the words always come from the first one.
class SpeakerGate {
public:
    void hear(QByteArrayView cleaned);
    QByteArray pass(const QByteArray &recorded);
    QByteArray flush();

private:
    bool m_hearing = false;
    bool m_gaveUp = false;
    qint64 m_received = 0;
    qint64 m_lastVoice = -1;
    QByteArray m_partial;
    QByteArray m_waiting;
};

// Runs PipeWire's echo canceller against whatever the speakers play.
class OwnVoice : public QObject {
    Q_OBJECT

public:
    static constexpr auto nodeName = "hexpert-voice";

    ~OwnVoice() override;
    bool active() const { return m_canceller != nullptr; }
    void start(const QString &microphone);
    // The sound still held back, to go on where the gate stops.
    QByteArray stop();
    QByteArray pass(const QByteArray &recorded) { return active() ? m_gate.pass(recorded) : recorded; }

private:
    // PipeWire only reads files with this ending.
    QTemporaryFile m_config{QDir::tempPath() + "/hexpert-XXXXXX.conf"};
    QProcess *m_canceller = nullptr;
    QProcess *m_recorder = nullptr;
    SpeakerGate m_gate;
};
