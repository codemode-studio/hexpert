#pragma once

#include <QElapsedTimer>
#include <QJsonArray>
#include <QStringList>

// A Bluetooth headset leaves its music mode while its microphone is open, and coming back pauses the player. This pauses
// the music first and plays it again once the headset is back.
class HeadsetMusic {
public:
    ~HeadsetMusic();
    // Takes what pw-dump lists. An empty microphone means the default one.
    void follow(const QJsonArray &objects, const QString &microphone, bool open, bool enabled, bool inCall);
    bool holding() const { return !m_players.isEmpty(); }
    // The players waiting to play again. Taking one out leaves it paused.
    QStringList &players() { return m_players; }

private:
    QString m_headset;
    QStringList m_players;
    QElapsedTimer m_closed;
    QElapsedTimer m_back;
};
