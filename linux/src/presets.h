#pragma once

#include <QJsonArray>

namespace Presets {
QJsonArray all();
QString instructions(const QString &id);
}
