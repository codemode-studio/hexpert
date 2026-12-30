#include "voicesegmenter.h"
#include "speech.h"

#include <algorithm>
#include <utility>

namespace {
constexpr qsizetype frameSamples = Speech::rate / 20;
constexpr qsizetype frameBytes = frameSamples * 2;
constexpr qsizetype preRollBytes = 6 * frameBytes;
constexpr qsizetype shortestBytes = 5 * frameBytes;
constexpr qsizetype longestBytes = 30 * Speech::rate * 2;
constexpr int roomFrames = 60;
constexpr int settlingFrames = 4;
constexpr int onsetFrames = 3;
constexpr int endingFrames = VoiceSegmenter::endingBytes / frameBytes;
constexpr int pauseFrames = 6;
}

QList<QByteArray> VoiceSegmenter::feed(const QByteArray &audio, bool finish) {
    QList<QByteArray> phrases;
    auto end = [&] {
        if (auto phrase = takePhrase(); phrase.size() >= shortestBytes)
            phrases.append(std::move(phrase));
    };
    m_partial += audio;
    qsizetype at = 0;
    for (; at + frameBytes <= m_partial.size(); at += frameBytes) {
        const auto level = Speech::loudness(QByteArrayView(m_partial).sliced(at, frameBytes));
        m_audio.append(m_partial.constData() + at, frameBytes);
        if (endsPhrase(level))
            end();
        else if (!m_speaking && m_audio.size() > preRollBytes)
            m_audio.remove(0, m_audio.size() - preRollBytes);
    }
    m_partial.remove(0, at);
    if (finish && m_speaking) {
        m_audio += std::exchange(m_partial, {});
        end();
    }
    return phrases;
}

bool VoiceSegmenter::endsPhrase(float level) {
    followRoom(level);
    if (++m_frames <= settlingFrames && level < 0.05f)
        return false;
    const float speech = std::max({0.012f, m_room * 2.2f, m_room + 0.008f});
    if (!m_speaking) {
        const float softest = std::max({0.005f, m_room * 2.2f, m_room + 0.003f});
        m_loud = level < softest ? std::max(0, m_loud - 1) : m_loud + 1;
        if (m_loud >= onsetFrames) {
            m_speaking = true;
            m_peak = level;
        }
        return false;
    }
    m_peak = std::max(m_peak, level);
    const float fading = m_room + std::max(0.f, m_peak - m_room) * 0.22f;
    const float quiet = std::max({m_room * 1.45f, m_room + 0.004f, std::min(speech * 0.85f, fading)});
    m_resumed = level < quiet ? 0 : m_resumed + 1;
    if (level >= speech * 1.3f || m_resumed >= 2) {
        m_quiet = m_resumed = 0;
        endPause();
    } else if (++m_quiet == pauseFrames)
        m_pausedAt = m_audio.size();
    return m_quiet >= m_ending || m_audio.size() >= longestBytes;
}

void VoiceSegmenter::followRoom(float level) {
    m_levels.append(level);
    if (m_levels.size() > roomFrames)
        m_levels.removeFirst();
    auto sorted = m_levels;
    std::sort(sorted.begin(), sorted.end());
    if (const float quietest = sorted.at(sorted.size() / 6); quietest < 0.06f)
        m_room = std::max(0.0015f, quietest);
}

QByteArray VoiceSegmenter::takePause() {
    if (!m_pausedAt || std::exchange(m_pauseTaken, true))
        return {};
    return m_audio.left(m_pausedAt);
}

void VoiceSegmenter::endAfter(double seconds) {
    if (!m_pauseTaken)
        return;
    m_held = true;
    m_ending = qRound(seconds * Speech::rate / frameSamples);
}

void VoiceSegmenter::endPause() {
    m_ending = endingFrames;
    m_pausedAt = 0;
    m_pauseTaken = m_held = false;
}

QByteArray VoiceSegmenter::takePhrase() {
    if (m_held)
        m_audio.truncate(m_pausedAt);
    endPause();
    m_speaking = false;
    m_peak = 0;
    m_loud = m_quiet = m_resumed = 0;
    return std::exchange(m_audio, {});
}
