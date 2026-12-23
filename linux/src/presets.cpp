#include "presets.h"
#include "meeting-presets.generated.h"

#include <QJsonDocument>
#include <QJsonObject>

QJsonArray Presets::all() {
    static const auto items = QJsonDocument::fromJson(meetingPresets).array();
    return items;
}

QString Presets::instructions(const QString &id) {
    for (const QJsonValue entry : all())
        if (entry["id"] == id)
            return entry["instructions"].toString();
    return {};
}
