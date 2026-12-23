#pragma once

#include <QJsonObject>
#include <QString>

namespace WindowCapture {

QJsonObject perform(const QJsonObject &window, const QString &tool, const QJsonObject &arguments);

}
