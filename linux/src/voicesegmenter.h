#pragma once

#include "speech.h"

#include <QByteArray>
#include <QList>

class VoiceSegmenter {
public:
    // The quiet that ends a phrase.
    static constexpr qsizetype endingBytes = Speech::rate * 2 * 3 / 4;

    QList<QByteArray> feed(const QByteArray &audio, bool finish = false);
    bool speaking() const { return m_speaking; }

private:
    bool endsPhrase(float level);
    void followRoom(float level);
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
};
