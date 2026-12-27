#include "othersound.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <cmath>
#include <utility>

namespace {
constexpr double share = 0.5; // 18 dB, since the volume scale is cubic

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
    m_lowered = Change{saved["speakers"].toInt(), saved["before"].toDouble(), saved["lowered"].toDouble()};
    restore();
}

void OtherSound::lower(int speakers) {
    if (m_lowered || speakers <= 0)
        return;
    const auto before = volume(speakers);
    if (!before || *before <= 0)
        return;
    const Change change{speakers, *before, std::round(*before * share * 100) / 100};
    QFile file(recordPath());
    if (!file.open(QIODevice::WriteOnly))
        return;
    file.write(QJsonDocument(QJsonObject{{"speakers", speakers}, {"before", change.before}, {"lowered", change.lowered}}).toJson());
    file.close();
    if (setVolume(speakers, change.lowered))
        m_lowered = change;
    else
        file.remove();
}

void OtherSound::restore() {
    const auto change = std::exchange(m_lowered, {});
    if (!change)
        return;
    // Someone who changed the volume meanwhile keeps their choice.
    if (const auto now = volume(change->speakers); now && std::abs(*now - change->lowered) < 0.011)
        setVolume(change->speakers, change->before);
    QFile::remove(recordPath());
}

std::optional<double> OtherSound::volume(int speakers) {
    const auto parts = wpctl({"get-volume", QString::number(speakers)}).simplified().split(' ');
    bool ok = false;
    const double value = parts.value(1).toDouble(&ok);
    return ok ? std::optional(value) : std::nullopt;
}

bool OtherSound::setVolume(int speakers, double volume) {
    QProcess process;
    process.start("wpctl", {"set-volume", QString::number(speakers), QString::number(volume, 'f', 2)});
    return process.waitForFinished(400) && process.exitCode() == 0;
}

QString OtherSound::recordPath() {
    return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + "/hexpert-volume.json";
}
