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
// Enabled providers in the order they answer, a pinned one first.
QStringList order(const Settings &settings);
bool reorder(Settings &settings, const QStringList &ids);
bool update(Settings &settings, const QString &id, const QJsonObject &changes, bool select = false, const QString &expectedCommand = {});
// The whole reply when a provider has nothing to say.
inline constexpr auto abstain = "...";
QString primer(const QJsonObject &config, bool meeting, const QStringList &tools = {}, const QStringList &documents = {},
               const QString &earlierWork = {});
QString meetingInstructions(const QJsonObject &config);
}
