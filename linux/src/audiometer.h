#pragma once

#include <QByteArray>
#include <QVector3D>
#include <array>

// How loud the low, middle and high parts of a voice are, each from 0 to 1 against how loud it has lately been.
class AudioMeter {
public:
    void ingest(QByteArrayView pcm);
    QVector3D bands() const { return {m_bands[0], m_bands[1], m_bands[2]}; }

private:
    struct LowPass {
        float value = 0;
        float pass(float sample, float share) { return value += (sample - value) * share; }
        float reject(float sample, float share) { return sample - pass(sample, share); }
    };
    void slice(QByteArrayView pcm);

    static constexpr std::array<float, 3> softest{-36, -42, -48};
    std::array<float, 3> m_bands{};
    std::array<float, 3> m_loudest = softest;
    LowPass m_low;
    LowPass m_middleCeiling;
    std::array<LowPass, 2> m_middleFloor;
    std::array<LowPass, 2> m_highFloor;
    QByteArray m_partial;
};
