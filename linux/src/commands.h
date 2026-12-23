#pragma once

#include <QStringList>
#include <QJsonObject>

class Settings;

namespace Commands {
QJsonObject setupPlan(const Settings &settings, const QJsonObject &arguments);
int run(const QStringList &arguments);
}
