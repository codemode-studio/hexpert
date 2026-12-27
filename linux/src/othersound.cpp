#include "othersound.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <cmath>

namespace {
constexpr double share = 0.5; // 18 dB, since the volume scale is cubic
constexpr int steps = 6;
const QString defaultSpeakers = "@DEFAULT_AUDIO_SINK@";

bool changes(const QStringList &args) {
    QProcess process;
    process.start("wpctl", args);
    return process.waitForFinished(400) && process.exitCode() == 0;
}

QString wpctl(const QStringList &args) {
    QProcess process;
    process.start("wpctl", args);
    if (!process.waitForFinished(400) || process.exitCode() != 0)
        return {};
    return QString::fromUtf8(process.readAllStandardOutput());
}
}

// A crash while the speakers were down would leave them that way, so the change is on file until it's undone.
OtherSound::OtherSound() {
    QFile file(recordPath());
    if (!file.open(QIODevice::ReadOnly))
        return;
    const auto saved = QJsonDocument::fromJson(file.readAll()).object();
    m_change = Change{QString::number(saved["speakers"].toInt()), saved["before"].toDouble(), saved["now"].toDouble()};
    restore();
}

void OtherSound::lower(int speakers) {
    if (!m_change) {
        const auto before = speakers > 0 ? volume(QString::number(speakers)) : std::nullopt;
        if (!before || *before <= 0)
            return;
        m_change = Change{QString::number(speakers), *before, *before};
    }
    move(m_change->before * share);
}

bool OtherSound::raise() {
    if (!m_change)
        return false;
    const double next = m_change->now + m_change->before * (1 - share) / steps;
    if (next < m_change->before - 0.005 && move(next))
        return true;
    restore();
    return false;
}

void OtherSound::restore() {
    if (m_change)
        move(m_change->before);
    m_change.reset();
    QFile::remove(recordPath());
}

bool OtherSound::move(double target) {
    target = std::round(target * 100) / 100;
    if (target == m_change->now)
        return true;
    // Someone who changed the volume meanwhile keeps their choice.
    const auto now = volume(m_change->speakers);
    if (!now || std::abs(*now - m_change->now) >= 0.011)
        return false;
    QFile file(recordPath());
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write(QJsonDocument(QJsonObject{{"speakers", m_change->speakers.toInt()}, {"before", m_change->before}, {"now", target}}).toJson());
    file.close();
    if (!setVolume(m_change->speakers, target))
        return false;
    m_change->now = target;
    return true;
}

std::optional<double> OtherSound::chosen() const {
    return m_change ? std::optional(m_change->before) : volume(defaultSpeakers);
}

bool OtherSound::choose(double volume) {
    if (!m_change)
        return setVolume(defaultSpeakers, volume);
    m_change->before = volume;
    return move(std::min(m_change->now, volume));
}

bool OtherSound::mute(bool on) {
    return changes({"set-mute", defaultSpeakers, on ? "1" : "0"});
}

std::optional<double> OtherSound::volume(const QString &speakers) {
    const auto parts = wpctl({"get-volume", speakers}).simplified().split(' ');
    bool ok = false;
    const double value = parts.value(1).toDouble(&ok);
    return ok ? std::optional(value) : std::nullopt;
}

bool OtherSound::setVolume(const QString &speakers, double volume) {
    return changes({"set-volume", speakers, QString::number(volume, 'f', 2)});
}

QString OtherSound::recordPath() {
    return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + "/hexpert-volume.json";
}
