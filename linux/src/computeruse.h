#pragma once

#include <QJsonObject>

namespace ComputerUse {
bool autonomous(const QJsonObject &policy);
bool capture(const QString &name);
bool gesture(const QString &name);
bool inspection(const QString &name);
bool systemSettings(const QJsonObject &window);
QJsonObject tools(const QJsonObject &policy, bool gestures = false);
QJsonObject summary(const QJsonObject &window);
QJsonObject target(const QJsonObject &policy, const QString &id);
QJsonObject content(const QJsonObject &policy, const QJsonObject &window);
// Shows what an action did, so the assistant does not spend another step asking.
QJsonObject withPicture(const QJsonObject &policy, const QString &tool, QJsonObject result);
QJsonObject perform(const QJsonObject &policy, const QJsonObject &window, const QString &tool, const QJsonObject &args);
}
