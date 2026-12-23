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
QJsonObject perform(const QJsonObject &policy, const QJsonObject &window, const QString &tool, const QJsonObject &args);
}
