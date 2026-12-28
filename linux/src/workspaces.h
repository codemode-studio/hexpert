#pragma once

#include <QJsonObject>
#include <QString>

namespace Workspaces {
// Empty once the desktop has switched, otherwise what to tell the user. `screen` settles it where each screen has its own.
QString change(const QJsonObject &decision, const QString &screen);
}
