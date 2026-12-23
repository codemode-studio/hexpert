#include "audiometer.h"

#include "speech.h"
#include <QtEndian>
#include <algorithm>
#include <cmath>

namespace {
constexpr float range = 24;
constexpr qsizetype sliceBytes = Speech::rate / 50 * 2;
constexpr float tau = 6.2831853f;

float share(float seconds, float time) { return 1 - std::exp(-seconds / time); }
}

void AudioMeter::ingest(QByteArrayView pcm) {
    m_partial.append(pcm);
    const qsizetype whole = m_partial.size() & ~qsizetype(1);
    for (qsizetype at = 0; at < whole; at += sliceBytes)
        slice(QByteArrayView(m_partial).sliced(at, std::min(sliceBytes, whole - at)));
    m_partial.remove(0, whole);
}

void AudioMeter::slice(QByteArrayView pcm) {
    static const float lowEnd = share(1.f / Speech::rate, 1 / (tau * 400));
    static const float highStart = share(1.f / Speech::rate, 1 / (tau * 1800));
    const auto count = pcm.size() / 2;
    std::array<float, 3> power{};
    for (qsizetype i = 0; i < count; ++i) {
        const float sample = qFromLittleEndian<qint16>(pcm.data() + i * 2) / 32768.f;
        float middle = sample, high = sample;
        for (int stage = 0; stage < 2; ++stage) {
            middle = m_middleFloor[stage].reject(middle, lowEnd);
            high = m_highFloor[stage].reject(high, highStart);
        }
        const std::array parts{m_low.pass(sample, lowEnd), m_middleCeiling.pass(middle, highStart), high};
        for (int band = 0; band < 3; ++band)
            power[band] += parts[band] * parts[band];
    }
    const float seconds = float(count) / Speech::rate;
    for (int band = 0; band < 3; ++band) {
        const float decibels = 10 * std::log10(power[band] / count + 1e-12f);
        m_loudest[band] = std::max(decibels, m_loudest[band] + (softest[band] - m_loudest[band]) * share(seconds, 6));
        const float target = std::max(0.f, 1 + (decibels - m_loudest[band]) / range);
        m_bands[band] += (target - m_bands[band]) * share(seconds, target > m_bands[band] ? 0.015f : 0.09f);
    }
}
