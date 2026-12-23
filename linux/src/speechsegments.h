#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

struct Utterance {
    QString source;
    QByteArray audio;
    qint64 start = 0;
    qint64 speechStart = 0;
    qint64 speechEnd = 0;
    QString deduplicate(const QString &raw, const QString &previous, qint64 previousEnd) const;
};

class SpeechSegments {
public:
    static bool quiet(QByteArrayView samples);
    QList<Utterance> feed(const QString &source, const QByteArray &audio, bool finish = false);
    bool echoes(const Utterance &chunk) const;
    bool speaking() const { return m_voice >= 5 && m_quiet < 5; }

private:
    QByteArray m_partial;
    QByteArray m_audio;
    qint64 m_samples = 0;
    qint64 m_start = 0;
    qint64 m_end = 0;
    int m_voice = 0;
    int m_quiet = 0;
    float m_floor = 0.0006;
    QList<float> m_levels;
};
