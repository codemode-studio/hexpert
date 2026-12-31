#include "headsetmusic.h"

#include "media.h"

#include <QHash>
#include <QJsonObject>

namespace {
constexpr int settleMs = 1400;
constexpr int longestSwitchMs = 10000;

struct Audio {
    QString speakers, microphone;
    QHash<QString, bool> playsMusic; // Whether each connected headset is in its music mode, by address
};

// The microphone, the speakers and the device spell the same address with colons or underscores.
QString address(const QString &name) {
    return name.startsWith("bluez_") ? name.section('.', 1, 1).replace(':', '_') : QString{};
}

Audio read(const QJsonArray &objects) {
    Audio audio;
    for (const QJsonValue object : objects) {
        for (const QJsonValue entry : object["metadata"].toArray()) {
            if (entry["key"] == "default.audio.sink")
                audio.speakers = entry["value"]["name"].toString();
            else if (entry["key"] == "default.audio.source")
                audio.microphone = entry["value"]["name"].toString();
        }
        const auto headset = object["type"].toString().endsWith(":Device")
            ? address(object["info"]["props"]["device.name"].toString()) : QString{};
        if (headset.isEmpty())
            continue;
        const auto mode = object["info"]["params"]["Profile"][0]["name"].toString();
        audio.playsMusic.insert(headset, !mode.isEmpty() && mode != "off" && mode != "bap-duplex" && !mode.startsWith("headset-head-unit"));
    }
    return audio;
}
}

HeadsetMusic::~HeadsetMusic() {
    if (holding())
        Media::resume(m_players);
}

void HeadsetMusic::follow(const QJsonArray &objects, const QString &microphone, bool open, bool enabled, bool inCall) {
    if (objects.isEmpty() || (!open && !holding()))
        return;
    const auto audio = read(objects);
    if (open) {
        m_closed.invalidate();
        m_back.invalidate();
        const auto headset = address(microphone.isEmpty() ? audio.microphone : microphone);
        if (!holding() && enabled && !inCall && audio.playsMusic.value(headset) && address(audio.speakers) == headset) {
            m_headset = headset;
            m_players = Media::pausePlaying();
        }
        return;
    }
    // Without the headset the music would come out of the speakers, and on a call others would hear it.
    if (inCall || !audio.playsMusic.contains(m_headset)) {
        m_players.clear();
        return;
    }
    if (!m_closed.isValid())
        m_closed.start();
    if (!audio.playsMusic.value(m_headset) && !m_closed.hasExpired(longestSwitchMs))
        m_back.invalidate();
    else if (!m_back.isValid())
        m_back.start();
    else if (m_back.hasExpired(settleMs))
        Media::resume(std::exchange(m_players, {}));
}
