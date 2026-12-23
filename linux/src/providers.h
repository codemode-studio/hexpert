#pragma once

#include "settings.h"
#include <QList>

namespace Providers {
struct Availability {
    bool installed;
    bool runnable;
    bool needsAdapter;
};
QStringList searchPaths();
QString findExecutable(const QString &command);
Availability availability(const QJsonObject &spec);
QStringList builtInIds();
QList<QJsonObject> list(const Settings &settings, bool includeHidden = false);
QString displayCommand(const QJsonObject &spec);
QStringList presetIds();
bool update(Settings &settings, const QString &id, const QJsonObject &changes, bool select = false, const QString &expectedCommand = {});
QString primer(const QJsonObject &config, bool meeting, const QStringList &documents);
QString meetingInstructions(const QJsonObject &config);
}
