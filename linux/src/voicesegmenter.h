#pragma once

#include "speech.h"

#include <QByteArray>
#include <QList>

class VoiceSegmenter {
public:
    // The quiet that ends a phrase.
    static constexpr double endingSeconds = 0.75;
    static constexpr qsizetype endingBytes = Speech::rate * 2 * 3 / 4;

    QList<QByteArray> feed(const QByteArray &audio, bool finish = false);
    bool speaking() const { return m_speaking; }
    // The phrase so far, once for each pause in it.
    QByteArray takePause();
    bool pausing() const { return m_pauseTaken; }
    // How long the pause last taken must be to end the phrase, which then stops where that pause began.
    void endAfter(double seconds);

private:
    bool endsPhrase(float level);
    void followRoom(float level);
    void endPause();
    QByteArray takePhrase();

    QByteArray m_partial;
    QByteArray m_audio;
    QList<float> m_levels;
    float m_room = 0.004f;
    float m_peak = 0;
    bool m_speaking = false;
    int m_frames = 0;
    int m_loud = 0;
    int m_quiet = 0;
    int m_resumed = 0;
    int m_ending = qRound(endingSeconds * 20);
    qsizetype m_pausedAt = 0;
    bool m_pauseTaken = false;
    bool m_held = false;
};
