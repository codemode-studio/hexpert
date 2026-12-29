#pragma once

#include "speech.h"

#include <QByteArray>
#include <QList>

// Picks the user's voice out of a room where something else is talking, such as a video on another computer.
// A voice counts when it's clearly louder than what the room played over the last half minute.
class VoiceGate {
public:
    // Returns each phrase said over the room.
    QList<QByteArray> feed(const QByteArray &audio);
    bool speaking() const { return !m_clip.isEmpty(); }
    // Nothing has talked over the user for three seconds, so ordinary listening can take over.
    bool roomIsQuiet() const;
    // Whether a voice stood out since the last time this was asked, so the same words aren't also taken from the room.
    bool takeHeardVoice();
    // From now on the user's voice doesn't count as part of the room, nor does the last phrase if they came back with it.
    void userReturned(bool byVoice);

private:
    struct Frame {
        QByteArray audio;
        float level = 0;
        bool loud = false;
    };
    QByteArray process(const QByteArray &audio);
    QByteArray phrase(qsizetype end) const;
    float limit() const;
    void remember(float level);

    QByteArray m_partial;
    QList<float> m_room;
    QList<Frame> m_before;
    QList<Frame> m_clip;
    QList<float> m_roomBeforeClip;
    QList<float> m_roomBeforePhrase;
    float m_phraseLevel = 0;
    float m_userLevel = 0;
    float m_threshold = 0;
    qsizetype m_lastLoud = 0;
    bool m_heardVoice = false;
    bool m_back = false;
};
