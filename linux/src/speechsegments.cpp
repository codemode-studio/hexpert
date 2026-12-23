#include "speechsegments.h"
#include "speech.h"
#include <QRegularExpression>
#include <QtEndian>
#include <cmath>

namespace {
constexpr auto frame = Speech::rate / 50;
constexpr auto bytes = frame * 2;

float level(const char *audio, qsizetype size = bytes) {
    double sum = 0;
    for (qsizetype i = 0; i < size; i += 2) {
        const double sample = qFromLittleEndian<qint16>(audio + i) / 32768.0;
        sum += sample * sample;
    }
    return std::sqrt(sum / (size / 2));
}

QString normalized(const QString &text) {
    static const QRegularExpression punctuation(R"([^\p{L}\p{N}]+)");
    return text.toCaseFolded().replace(punctuation, " ").simplified();
}
}

QString Utterance::deduplicate(const QString &raw, const QString &previous, qint64 previousEnd) const {
    if (previousEnd <= start)
        return raw.trimmed();
    const auto before = normalized(previous);
    const auto words = raw.simplified().split(' ');
    for (int count = std::min(6, int(words.size())); count > 0; --count) {
        const auto prefix = normalized(words.mid(0, count).join(' '));
        if (!prefix.isEmpty() && (before == prefix || before.endsWith(' ' + prefix)))
            return words.mid(count).join(' ');
    }
    return raw.trimmed();
}

bool SpeechSegments::quiet(QByteArrayView samples) {
    if (samples.size() % 2)
        return false;
    while (!samples.isEmpty()) {
        const auto count = qMin<qsizetype>(samples.size(), bytes);
        if (level(samples.data(), count) >= 0.004f)
            return false;
        samples = samples.sliced(count);
    }
    return true;
}

QList<Utterance> SpeechSegments::feed(const QString &source, const QByteArray &audio, bool finish) {
    QList<Utterance> chunks;
    const bool command = source == "command";
    auto flush = [&] {
        if (m_voice >= 5)
            chunks.append({source, m_audio, m_samples - m_audio.size() / 2, m_start, m_end});
        m_audio.clear();
        m_voice = 0;
        m_quiet = 0;
    };
    m_partial += audio;
    int pos = 0;
    while (pos + bytes <= m_partial.size()) {
        const auto *samples = m_partial.constData() + pos;
        const auto power = level(samples);
        m_audio.append(samples, bytes);
        m_samples += frame;
        pos += bytes;
        if (source == "system") {
            m_levels.append(power);
            if (m_levels.size() > 400)
                m_levels.removeFirst();
        }
        if (power > std::max(0.002f, m_floor * 3)) {
            if (!m_voice)
                m_start = m_samples - frame;
            ++m_voice;
            m_end = m_samples;
            m_quiet = 0;
        } else {
            ++m_quiet;
            m_floor += (std::min(power, 0.004f) - m_floor) * 0.04f;
        }
        if (!m_voice && m_audio.size() > 10 * bytes)
            m_audio.remove(0, bytes);
        else if (m_voice && m_quiet >= (command ? 38 : 18))
            flush();
        else if (m_audio.size() >= (command ? 30 : 5) * Speech::rate * 2) {
            const auto overlap = command ? QByteArray{} : m_audio.right(12 * bytes);
            flush();
            m_audio = overlap;
        }
    }
    m_partial.remove(0, pos);
    if (finish)
        flush();
    return chunks;
}

bool SpeechSegments::echoes(const Utterance &chunk) const {
    const int frames = chunk.audio.size() / bytes;
    if (chunk.source != "microphone" || frames < 15 || frames > m_levels.size())
        return false;
    const auto first = m_samples / frame - m_levels.size();
    QList<float> voice;
    double local = 0;
    for (int i = 0; i < frames; ++i) {
        auto power = level(chunk.audio.constData() + i * bytes);
        voice.append(power);
        local += power * power;
    }
    for (int lag = 0; lag <= 25; ++lag) {
        const auto offset = chunk.start / frame - first - lag;
        if ((offset < 0 && first > 0) || offset + frames > m_levels.size())
            continue;
        double remote = 0, dot = 0, sum = 0;
        for (int i = 0; i < frames; ++i) {
            const auto power = offset + i >= 0 ? m_levels.at(offset + i) : 0.0f;
            remote += power * power;
            dot += power * voice.at(i);
            sum += power;
        }
        if (remote > local && sum * sum < frames * remote * 0.93 && dot * dot > 0.94 * local * remote)
            return true;
    }
    return false;
}
