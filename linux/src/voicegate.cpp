#include "voicegate.h"

#include <QtEndian>
#include <algorithm>
#include <utility>

namespace {
constexpr qsizetype frameBytes = Speech::rate / 20 * 2;
constexpr qsizetype memory = 600;
// How far above the room's loud moments a voice has to be: about 4 dB to come back, where only the right words count,
// and 6 dB afterwards.
constexpr float marginAway = 1.6f;
constexpr float marginBack = 2;
// How close to the voice they came back with the user has to stay while the room still talks, about 1 dB.
constexpr float likeReturn = 0.9f;
constexpr float softest = 0.012f;
constexpr qsizetype onsetLoud = 3;
constexpr qsizetype onsetFrames = 5;
constexpr qsizetype preRoll = 6;
constexpr qsizetype ending = 24;
constexpr qsizetype longest = 280;
// Frames kept around the voice. The room is turned down in longer gaps, so its words don't mix into the user's.
constexpr qsizetype padding = 3;
constexpr float gapVolume = 0.05f;
// A quiet room is this soft, or as even as a fan. Soft narration is neither.
constexpr float quiet = 0.008f;
constexpr qsizetype settling = 60;

QByteArray quieter(const QByteArray &audio) {
    QByteArray result(audio.size(), Qt::Uninitialized);
    for (qsizetype i = 0; i + 1 < audio.size(); i += 2)
        qToLittleEndian(qint16(qFromLittleEndian<qint16>(audio.constData() + i) * gapVolume), result.data() + i);
    return result;
}
}

QList<QByteArray> VoiceGate::feed(const QByteArray &audio) {
    QList<QByteArray> phrases;
    m_partial += audio;
    qsizetype at = 0;
    for (; at + frameBytes <= m_partial.size(); at += frameBytes)
        if (auto phrase = process(m_partial.mid(at, frameBytes)); !phrase.isEmpty())
            phrases.append(std::move(phrase));
    m_partial.remove(0, at);
    return phrases;
}

QByteArray VoiceGate::process(const QByteArray &audio) {
    const float level = Speech::loudness(audio);
    if (m_clip.isEmpty()) {
        const float threshold = limit();
        m_before.append({audio, level, level > threshold});
        if (m_before.size() > preRoll + onsetFrames)
            m_before.removeFirst();
        const auto recent = m_before.last(std::min(onsetFrames, m_before.size()));
        if (std::count_if(recent.begin(), recent.end(), [](const Frame &frame) { return frame.loud; }) >= onsetLoud) {
            m_clip = std::exchange(m_before, {});
            m_threshold = threshold;
            m_lastLoud = m_clip.size();
            m_roomBeforeClip = m_room;
            m_heardVoice = true;
        }
        remember(level);
        return {};
    }
    if (!m_back)
        remember(level);
    const bool loud = level > m_threshold * 0.85f;
    m_clip.append({audio, level, loud});
    if (loud)
        m_lastLoud = m_clip.size();
    const bool full = m_clip.size() >= longest;
    if (!full && m_clip.size() - m_lastLoud < ending)
        return {};
    QList<float> levels;
    for (const auto &frame : std::as_const(m_clip))
        if (frame.loud)
            levels.append(frame.level);
    std::sort(levels.begin(), levels.end());
    m_phraseLevel = levels.at(levels.size() / 2);
    auto result = phrase(full ? m_clip.size() : m_lastLoud + preRoll);
    m_clip.clear();
    m_roomBeforePhrase = std::move(m_roomBeforeClip);
    return result;
}

QByteArray VoiceGate::phrase(qsizetype end) const {
    QByteArray result;
    for (qsizetype i = 0; i < std::min(end, m_clip.size()); ++i) {
        const auto first = std::max(qsizetype(0), i - padding);
        const auto near = m_clip.sliced(first, std::min(m_clip.size(), i + padding + 1) - first);
        const bool keeps = std::any_of(near.begin(), near.end(), [](const Frame &frame) { return frame.loud; });
        result += keeps ? m_clip.at(i).audio : quieter(m_clip.at(i).audio);
    }
    return result;
}

bool VoiceGate::roomIsQuiet() const {
    if (speaking() || m_room.size() < settling)
        return false;
    auto recent = m_room.last(settling);
    std::sort(recent.begin(), recent.end());
    return recent.at(settling * 9 / 10) < std::max(quiet, recent.at(settling / 10) * 1.5f);
}

bool VoiceGate::takeHeardVoice() {
    return std::exchange(m_heardVoice, speaking());
}

void VoiceGate::userReturned(bool byVoice) {
    m_back = true;
    if (!byVoice)
        return;
    if (!m_roomBeforePhrase.isEmpty())
        m_room = m_roomBeforePhrase;
    m_userLevel = m_phraseLevel;
}

float VoiceGate::limit() const {
    if (m_room.isEmpty())
        return softest;
    auto sorted = m_room;
    std::sort(sorted.begin(), sorted.end());
    const float loudRoom = sorted.at(std::min(sorted.size() - 1, sorted.size() * 9 / 10));
    return m_back ? std::max({softest, loudRoom * marginBack, m_userLevel * likeReturn}) : std::max(softest, loudRoom * marginAway);
}

void VoiceGate::remember(float level) {
    m_room.append(level);
    if (m_room.size() > memory)
        m_room.removeFirst();
}
